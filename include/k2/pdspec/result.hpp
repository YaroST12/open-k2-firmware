// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, the result: the checks with their spec limits and weights, the judging rule, the per-check aggregate, the per-item
// records and the byte blob the remote reads (pure, host-tested in tests/test_pdspec_result.cpp and through the engine tests).
//
// A check is judged per measurement and aggregated: n measured, fails, the worst value with the limit it was judged against and the
// item it came from. Verdict: Skip when nothing was measured (with the reason), Fail when any measurement failed, else Pass; a check
// whose limit is inferred (no figure in the specification) is Unverified once measured: reported, never judged, no penalty.
// Score = sum over the failing checks of weight x 1, 5 or 10 by the share of fails (penalty below): 0 = ideal. The weights are
// provisional (docs/features/PD_SPEC_CHECK.md "Score").
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/pdspec/toggle.hpp"
#include "k2/core/build_config.h"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd_spec_timing.hpp"

namespace k2::pdspec {

enum class Check : std::uint8_t {
    AcceptTime,     // Request -> Accept, tSenderResponse (+ the wire)
    PsRdyTime,      // Accept -> PS_RDY, tSrcTransReq
    SrcStart,       // Accept -> VBUS starts to move, not before tSrcTransition (min)
    PsRdyEarly,     // a down-step's PS_RDY with VBUS still above the new level's vSrcNew
    PsRdyLow,       // an up-step's PS_RDY with VBUS still below the new level's vSrcNew
    RiseTime,       // up-step: Accept -> VBUS inside vSrcNew, tSrcTransition + tSrcSettle
    FallTime,       // down-step: the same limit (an unloaded source must discharge by itself)
    Overshoot,      // VBUS beyond vSrcNew + vSrcValid during or after the step
    Accuracy,       // the settled fixed level inside vSrcNew
    PpsMonotonic,   // each 20 mV PPS step moves VBUS the right way (or not at all)
    PpsAccuracy,    // each PPS level inside vPpsNew
    PpsSettle,      // a 20 mV PPS step settled on its final level within tPpsSrcTransSmall (the meter's floor: unverified)
    PpsKeepAlive,   // silence in a PPS contract: the source Hard Resets after tPPSTimeout
    EprKeepAlive,   // silence in EPR mode: the source Hard Resets after tSourceEPRKeepAlive
    HrSafe0V,       // K2 Hard Reset: VBUS under vSafe0V within tPSHardReset + tSafe0V
    HrRecover,      // VBUS kept off for tSrcRecover
    HrTurnOn,       // back at vSafe5V within tSrcTurnOn
    HrCaps,         // the first Source_Capabilities within tFirstSourceCap of vSafe5V
    DetachSafe0V,   // Rd removed: VBUS under vSafe0V within tVBUSOFF (+ the source's debounce)
    Reattach,       // Rd back: a 5 V contract again
    SourceReset,    // a Hard Reset from the source where none was due
    // Appended in PSC2 (the blob keeps the order above for PSC1 readers).
    PpsBand,        // a 100 / 500 mV step or a slam: VBUS inside vPpsNew within tPpsSrcTransSmall / Large of the Accept
    PpsPsRdy,       // ... and PS_RDY within the same window
    PpsOvershoot,   // VBUS beyond vPpsNew + vPpsValid after the Accept
    PpsTransient,   // after the first entry, VBUS outside vPpsNew no longer than tPpsTransient
    PpsStatus,      // Get_PPS_Status answered with a valid PPS_Status (fault bits kPs* below; 0 = clean)
    PpsStatusTime,  // Get_PPS_Status -> PPS_Status within tReceiverResponse (+ the wire)
    AvsMonotonic,   // the AVS counterparts (SPR AVS APDO)
    AvsAccuracy,
    AvsBand,
    AvsPsRdy,
    AvsOvershoot,
    AvsTransient,
    ReattachCaps,   // Rd back: the first Source_Capabilities within tFirstSourceCap of vSafe5V
    PpsTrack,       // an upward step where VBUS falls behind the request (a fold, or a break): pd::track_behind <= track_limit
    AvsTrack,       // ... and the AVS counterpart
    PdoOrder,       // the Source_Capabilities PDO order (kOrd* bits below; USB PD R3.2 6.4.1.1, 6.5.18), judged once at the start
    // The caps power rules of USB PD R3.2 / R3.3, judged once at the start beside the order (kCapsWords below; plan.hpp caps_rules()).
    PdpFixed,       // the fixed set per Port PDP (3.2.4 Tables 3.1 / 3.2, 3.2.5.1)
    PdpAvs,         // the SPR AVS APDO against the 15 V / 20 V fixed PDOs (Table 3.1, 6.4.1.3.10)
    PdpPps,         // the PPS APDOs per Port PDP (3.2.5.2 Table 3.4)
    PdpEpr,         // EPR mode caps (3.2.5.3 items 4 and 6, Table 3.6 EPR AVS PDP)
    // Appended in PSC3: the EPR AVS APDO's walk (the AVS checks above judged on the EPR window, which has its own family).
    EAvsMonotonic,
    EAvsAccuracy,
    EAvsBand,
    EAvsPsRdy,
    EAvsOvershoot,
    EAvsTransient,
    EAvsTrack,
    // Appended in 1.4.3 (PSC3 readers take the count from the header; the tool record's version 5 carries them): every measured
    // programmable level held still, VBUS spread over its steady part (and the hold, when the engine looked longer).
    PpsStable,
    AvsStable,
    EAvsStable,
    // Appended with the analysis of the levels a pass already measured (version 7 records only: cells by id). Gain: a line fitted over
    // a pass's steady levels; step: each fine step's move; range: the top an upward pass reached; rdy_early: VBUS at PS_RDY.
    PpsGain,
    AvsGain,
    EAvsGain,
    PpsStep,
    AvsStep,
    EAvsStep,
    PpsRange,
    AvsRange,
    EAvsRange,
    PpsRdyEarly,
    AvsRdyEarly,
    EAvsRdyEarly,
    // Appended for the version 7 record (cells by id; the Deep section and the records before 7 never carry them): the probes of the
    // programmable family (engine.hpp "Probes").
    PpsToggle,      // a level that does not hold where its neighbours do (toggle.hpp): |residual - neighbours| or its spread
    AvsToggle,
    EAvsToggle,
    PpsBacklash,    // one request reached from a step above and a step below, five times: the spread of the levels it gave
    AvsBacklash,
    EAvsBacklash,
    ApdoEntry,      // fixed 5 V straight to an APDO's middle and top: kEn* fault bits
    ApdoHandoff,    // APDO to APDO (PPS to AVS) with no 5 V between: kEn* fault bits
    // Appended for the USB-IF source-test limit on small PPS steps (version 7 record only): PpsPsRdy judges a step up to vPpsSmallStep against
    // tSrcTransReq as CTS TEST.PD.PS.SRC.2 #2 does; this one keeps the spec figure (tPpsSrcTransSmall, PD R3.3 4.5.2.1, SPT 7.1.4.2.1 #11)
    // as a note: no penalty, its fails = the small steps whose PS_RDY came later, its worst = the latest.
    PpsRdySpec,
    // Appended 2026-12-29 (version 7 record only): the source respects a cable under 5 A (the last stage of a run, engine.hpp "limit"):
    // kLim* bits, 0 = every SPR offer within the cable's current and EPR entry refused, or not offered.
    CableLimit,
    Count
};
inline constexpr std::size_t kChecks = static_cast<std::size_t>(Check::Count);

enum class Kind : std::uint8_t { Max, Min, Range };
// A Range limit with one open side (an overshoot is bounded only on the side the step moves to) carries this as the open bound.
inline constexpr std::int32_t kOpenLimit = 1000000;
inline constexpr std::int32_t kNever = 99999999;   // a value for an event that never came (fails any Max limit, reads "none")
enum class Unit : std::uint8_t { Us, Ms, Mv, Count, Pct, Mv1 };   // Pct: hundredths of a percent; Mv1: mV kept whole in a cell (Mv: 10 mV)
// The PSC1 blob's checks (the first 21 of the table below).
inline constexpr std::size_t kChecksPsc1 = 21;

// The checks of PSC2 and ToolResult v1 (every check before the EPR AVS ones).
inline constexpr std::size_t kChecksV41 = 41;
// The checks of the 1.4 records (PSC3 before the stable checks, ToolResult versions 2 to 4).
inline constexpr std::size_t kChecksV48 = 48;
// The checks of the version 5 / 6 records: every one after these is in the version 7 record only (the PD Spec tool's alone).
inline constexpr std::size_t kChecksV51 = 51;

// The name (accept_time) names a check in the host tools' JSON (pdspec_blob.py reads the table, host builds print them). The firmware
// shows and logs the label and the key only, so on the K2 the name is dropped at compile time (34 strings and a pointer per check of flash).
#if defined(__arm__)
struct CheckKey {
    consteval CheckKey(const char*) {}
};
#else
using CheckKey = const char*;
#endif

// A check has two more names. The wire id is its Check value (the kDefs index): appended in order, never reused or
// reordered, so every record carries cells by id. The key (docs/features/PD_SPEC_CHECK.md) is a family letter and a number spaced by 10 (T10, P35
// slots in between later); a released key is never renamed or reused, and the display order follows it (kKeyFamilies, then the number).
// Families: C offers and power, T fixed-level timing, F fixed levels, P PPS, A AVS, E EPR AVS, R resets and detach, K keep-alive
// timeouts, X protocol answers. The P, A and E numbers name the same measurement (P10 / A10 / E10 the level's accuracy).
inline constexpr char kKeyFamilies[] = "CTFPAERKX";   // k2-plain: a char table indexed by family, never printed whole
inline constexpr std::size_t kKeyFamilyCount = sizeof(kKeyFamilies) - 1;

// The result matrix (record.hpp): a check measured per level has a row with a cell per PDO / APDO column 1..11 of the kinds it takes; the
// rest (kColRun) are judged once per run, in the run column. A column's kind is its PDO's: fixed (SPR or EPR), PPS, AVS (positions 1..7)
// or EPR AVS (8..11). A released check's kinds never change (a reader sizes the rows by them).
inline constexpr std::uint8_t kColRun = 0, kColFix = 1, kColPps = 2, kColAvs = 4, kColEavs = 8, kColAny = 15, kColProg = 6;

// Eight bytes on the K2: the small fields share two (cols:4 + kind:2 + inferred:1 in byte 2; unit:3 + weight:5 in byte 3).
struct CheckDef {
    char fam;                             // the key's family letter (kKeyFamilies)
    std::uint8_t num;                     // the key's number (10, 20, ..., at most 99: three characters)
    std::uint8_t cols : 4;                // the matrix columns it takes (kCol*; kColRun = none: a run check); frozen once released: v7 row widths
    Kind kind : 2;
    bool inferred : 1;          // the limit is a K2 figure, not the specification's: the check is reported as Unverified, no penalty
    Unit unit : 3;
    std::uint8_t weight : 5;    // the check's weight in the score (provisional); 0 = a note: a count over the limit reads Unverified
    const char* label;          // on the K2 (<= 13 characters, the result grid's cell)
    [[no_unique_address]] CheckKey key;   // report / JSON name, "accept_time" (host builds only)

    static void check_def_weight_overflow();
    consteval CheckDef(char f, std::uint8_t n, std::uint8_t c, CheckKey k, const char* l, Kind kd, Unit u, std::uint8_t w, bool inf = false)
        : fam(f), num(n), cols(c), kind(kd), inferred(inf), unit(u), weight(w), label(l), key(k) {
        if (w > 31) check_def_weight_overflow();
    }
};
#ifdef __arm__
static_assert(sizeof(CheckDef) == 8);
#endif

inline constexpr std::array<CheckDef, kChecks> kDefs{{
    {'T', 10, kColAny, K2_P("accept_time"), K2_P("Accept"), Kind::Max, Unit::Us, 1},
    {'T', 20, kColFix, K2_P("ps_rdy_time"), K2_P("PS_RDY time"), Kind::Max, Unit::Us, 2},
    {'T', 30, kColFix, K2_P("src_start"), K2_P("VBUS start"), Kind::Min, Unit::Us, 1},
    {'F', 40, kColFix, K2_P("ps_rdy_early"), K2_P("PS_RDY early"), Kind::Max, Unit::Mv, 3},
    {'F', 30, kColFix, K2_P("ps_rdy_low"), K2_P("PS_RDY low"), Kind::Min, Unit::Mv, 3},
    {'T', 40, kColFix, K2_P("rise_time"), K2_P("Rise time"), Kind::Max, Unit::Us, 2},
    {'T', 50, kColFix, K2_P("fall_time"), K2_P("Fall time"), Kind::Max, Unit::Us, 2},
    {'F', 20, kColFix, K2_P("overshoot"), K2_P("Overshoot"), Kind::Range, Unit::Mv, 3},
    {'F', 10, kColFix, K2_P("accuracy"), K2_P("Accuracy"), Kind::Range, Unit::Mv, 3},
    {'P', 30, kColPps, K2_P("pps_monotonic"), K2_P("PPS monotonic"), Kind::Min, Unit::Mv, 3},
    {'P', 10, kColPps, K2_P("pps_accuracy"), K2_P("PPS accuracy"), Kind::Range, Unit::Mv, 2},
    {'P', 70, kColPps, K2_P("pps_settle"), K2_P("PPS settle"), Kind::Max, Unit::Us, 1, true},          // 20 mV steps: under the meter's resolution, unverified
    {'K', 10, kColPps, K2_P("pps_keepalive"), K2_P("PPS timeout"), Kind::Range, Unit::Ms, 5},
    {'K', 20, kColFix, K2_P("epr_keepalive"), K2_P("EPR timeout"), Kind::Range, Unit::Ms, 5},
    {'R', 20, kColRun, K2_P("hr_safe0v"), K2_P("HR to 0 V"), Kind::Max, Unit::Ms, 5},
    {'R', 30, kColRun, K2_P("hr_recover"), K2_P("HR off time"), Kind::Range, Unit::Ms, 3},
    {'R', 40, kColRun, K2_P("hr_turn_on"), K2_P("HR turn-on"), Kind::Max, Unit::Ms, 3},
    {'R', 50, kColRun, K2_P("hr_caps"), K2_P("HR caps"), Kind::Max, Unit::Ms, 2},
    {'R', 60, kColRun, K2_P("detach_safe0v"), K2_P("Detach to 0 V"), Kind::Max, Unit::Ms, 5},         // tSRCDisconnect + tVBUSOFF
    {'R', 70, kColRun, K2_P("reattach"), K2_P("Re-attach"), Kind::Max, Unit::Ms, 10},                 // Rd back -> vSafe5V: tCCDebounce + tBulkDischarge + tVBUSON
    {'R', 10, kColRun, K2_P("source_reset"), K2_P("Source reset"), Kind::Max, Unit::Count, 20},
    {'P', 50, kColPps, K2_P("pps_band"), K2_P("PPS in band"), Kind::Max, Unit::Us, 2},
    {'P', 60, kColPps, K2_P("pps_ps_rdy"), K2_P("PPS PS_RDY"), Kind::Max, Unit::Us, 2},
    {'P', 80, kColPps, K2_P("pps_overshoot"), K2_P("PPS overshoot"), Kind::Range, Unit::Mv, 3},
    {'P', 90, kColPps, K2_P("pps_transient"), K2_P("PPS transient"), Kind::Max, Unit::Us, 2},
    {'X', 10, kColPps, K2_P("pps_status"), K2_P("PPS_Status"), Kind::Max, Unit::Count, 3},
    {'X', 20, kColPps, K2_P("pps_status_time"), K2_P("PPS_Status t"), Kind::Max, Unit::Us, 1},
    {'A', 30, kColAvs, K2_P("avs_monotonic"), K2_P("AVS monotonic"), Kind::Min, Unit::Mv, 3},
    {'A', 10, kColAvs, K2_P("avs_accuracy"), K2_P("AVS accuracy"), Kind::Range, Unit::Mv, 2},
    {'A', 50, kColAvs, K2_P("avs_band"), K2_P("AVS in band"), Kind::Max, Unit::Us, 2},
    {'A', 60, kColAvs, K2_P("avs_ps_rdy"), K2_P("AVS PS_RDY"), Kind::Max, Unit::Us, 2},
    {'A', 80, kColAvs, K2_P("avs_overshoot"), K2_P("AVS overshoot"), Kind::Range, Unit::Mv, 3},
    {'A', 90, kColAvs, K2_P("avs_transient"), K2_P("AVS transient"), Kind::Max, Unit::Us, 2},
    {'R', 80, kColRun, K2_P("reattach_caps"), K2_P("Reattach caps"), Kind::Max, Unit::Ms, 2},
    {'P', 40, kColPps, K2_P("pps_track"), K2_P("PPS tracking"), Kind::Max, Unit::Mv, 2},   // value = how far the offset grew over the step, limit min(step + 50, 150) mV
    {'A', 40, kColAvs, K2_P("avs_track"), K2_P("AVS tracking"), Kind::Max, Unit::Mv, 2},
    {'C', 10, kColRun, K2_P("pdo_order"), K2_P("PDO order"), Kind::Max, Unit::Count, 3},   // value = the kOrd* bits, hi = the bits that stay a note, lo = header_claim, b = Revision
    // value = the finding bits (kCapsWords), hi = kCapsNote when every bit is a note (below its word's revision), lo = the PDP (caps_meas), a = the PDO,
    // b = the value wanted (kCapsWords unit)
    {'C', 20, kColRun, K2_P("pdp_fixed"), K2_P("Fixed per PDP"), Kind::Max, Unit::Count, 3},
    {'C', 30, kColRun, K2_P("pdp_avs"), K2_P("AVS per PDP"), Kind::Max, Unit::Count, 3},
    {'C', 40, kColRun, K2_P("pdp_pps"), K2_P("PPS per PDP"), Kind::Max, Unit::Count, 3},
    {'C', 50, kColRun, K2_P("pdp_epr"), K2_P("EPR per PDP"), Kind::Max, Unit::Count, 3},
    {'E', 30, kColEavs, K2_P("eavs_monotonic"), K2_P("EAVS monotone"), Kind::Min, Unit::Mv, 3},
    {'E', 10, kColEavs, K2_P("eavs_accuracy"), K2_P("EAVS accuracy"), Kind::Range, Unit::Mv, 2},
    {'E', 50, kColEavs, K2_P("eavs_band"), K2_P("EAVS in band"), Kind::Max, Unit::Us, 2},
    {'E', 60, kColEavs, K2_P("eavs_ps_rdy"), K2_P("EAVS PS_RDY"), Kind::Max, Unit::Us, 2},
    {'E', 80, kColEavs, K2_P("eavs_overshoot"), K2_P("EAVS overshot"), Kind::Range, Unit::Mv, 3},
    {'E', 90, kColEavs, K2_P("eavs_transient"), K2_P("EAVS transit"), Kind::Max, Unit::Us, 2},
    {'E', 40, kColEavs, K2_P("eavs_track"), K2_P("EAVS tracking"), Kind::Max, Unit::Mv, 2},
    // value = max - min of the level's 4-sample mean over its steady part, limit stable_limit_mv (inferred, prog_judge.hpp)
    {'P', 20, kColPps, K2_P("pps_stable"), K2_P("PPS stable"), Kind::Max, Unit::Mv, 3},
    {'A', 20, kColAvs, K2_P("avs_stable"), K2_P("AVS stable"), Kind::Max, Unit::Mv, 3},
    {'E', 20, kColEavs, K2_P("eavs_stable"), K2_P("EAVS stable"), Kind::Max, Unit::Mv, 3},
    // The analysis (prog_shape.hpp), limits inferred but judged (findings far past the meter's noise, as *_track and *_stable):
    // value = the gain error of the pass's line fit, limit +-2 %; b = its offset at 0 V in 10 mV (int8), over +-150 mV fails too
    {'P', 15, kColPps, K2_P("pps_gain"), K2_P("PPS gain"), Kind::Range, Unit::Pct, 2},
    {'A', 15, kColAvs, K2_P("avs_gain"), K2_P("AVS gain"), Kind::Range, Unit::Pct, 2},
    {'E', 15, kColEavs, K2_P("eavs_gain"), K2_P("EAVS gain"), Kind::Range, Unit::Pct, 2},
    // value = a fine step's move (20 mV PPS, 100 mV AVS), limit -8..40 mV PPS (2 x the step), 50..150 mV AVS (0.5..1.5 x the step)
    {'P', 35, kColPps, K2_P("pps_step"), K2_P("PPS step"), Kind::Range, Unit::Mv1, 1},
    {'A', 35, kColAvs, K2_P("avs_step"), K2_P("AVS step"), Kind::Range, Unit::Mv1, 1},
    {'E', 35, kColEavs, K2_P("eavs_step"), K2_P("EAVS step"), Kind::Range, Unit::Mv1, 1},
    // value = the effective top of an upward pass (the last level asked for that the output followed), lo = the advertised top less
    // one step; hi = the advertised bottom, b = the effective bottom in 100 mV, a bit 7 = the output folded past the top (else a plateau)
    {'P', 45, kColPps, K2_P("pps_range"), K2_P("PPS range"), Kind::Min, Unit::Mv, 3},
    {'A', 45, kColAvs, K2_P("avs_range"), K2_P("AVS range"), Kind::Min, Unit::Mv, 3},
    {'E', 45, kColEavs, K2_P("eavs_range"), K2_P("EAVS range"), Kind::Min, Unit::Mv, 3},
    // value = how far VBUS still was from the settled level when PS_RDY came, limit vPpsNew / vAvsNew of the request (5 %)
    {'P', 65, kColPps, K2_P("pps_rdy_early"), K2_P("PPS rdy early"), Kind::Max, Unit::Mv, 3},
    {'A', 65, kColAvs, K2_P("avs_rdy_early"), K2_P("AVS rdy early"), Kind::Max, Unit::Mv, 3},
    {'E', 65, kColEavs, K2_P("eavs_rdy_early"), K2_P("EAVS early"), Kind::Max, Unit::Mv, 3},
    // value = the level's spread (limit toggle_spread_mv: 30 mV PPS, 60 mV AVS) or |residual - the neighbours' median| (limit kToggleOffMv,
    // 60 mV), whichever is nearer its limit (inferred, toggle.hpp ToggleOut::value)
    {'P', 25, kColPps, K2_P("pps_toggle"), K2_P("PPS toggle"), Kind::Max, Unit::Mv, 3},
    {'A', 25, kColAvs, K2_P("avs_toggle"), K2_P("AVS toggle"), Kind::Max, Unit::Mv, 3},
    {'E', 25, kColEavs, K2_P("eavs_toggle"), K2_P("EAVS toggle"), Kind::Max, Unit::Mv, 3},
    // value = max - min of the levels one request gave, limit backlash_limit_mv (inferred, prog_judge.hpp)
    {'P', 55, kColPps, K2_P("pps_backlash"), K2_P("PPS backlash"), Kind::Max, Unit::Mv, 3},
    {'A', 55, kColAvs, K2_P("avs_backlash"), K2_P("AVS backlash"), Kind::Max, Unit::Mv, 3},
    {'E', 55, kColEavs, K2_P("eavs_backlash"), K2_P("EAVS backlash"), Kind::Max, Unit::Mv, 3},
    // value = the kEn* bits (0 = clean), filed under the APDO asked for
    {'T', 60, kColProg, K2_P("apdo_entry"), K2_P("APDO entry"), Kind::Max, Unit::Count, 3},
    {'T', 70, kColProg, K2_P("apdo_handoff"), K2_P("APDO handoff"), Kind::Max, Unit::Count, 3},
    // value = Accept -> PS_RDY of a PPS step up to vPpsSmallStep, limit tPpsSrcTransSmall + the wire (27 ms); weight 0: a note, no penalty
    {'P', 61, kColRun, K2_P("pps_rdy_spec"), K2_P("PPS rdy 25ms"), Kind::Max, Unit::Us, 0},
    // value = the kLim* bits, hi = 0. Fail: a = the PDO over the cable's current (0 = none), b = its current in 50 mA. Pass: a = 0,
    // b = the reason of the EPR refusal (EPR_Mode Enter Failed's data; kLimNoReply = no answer; 0 = no EPR offered, or no reason given)
    {'C', 60, kColRun, K2_P("cable_limit"), K2_P("3A cable kept"), Kind::Max, Unit::Count, 20},
}};
static_assert(kDefs.size() == kChecks);

constexpr const CheckDef& def(Check c) { return kDefs[static_cast<std::size_t>(c)]; }
constexpr char family(Check c) { return def(c).fam; }
// The family's place in the display order (kKeyFamilyCount = not a family).
constexpr std::size_t family_rank(char f) {
    for (std::size_t i = 0; i < kKeyFamilyCount; ++i)
        if (kKeyFamilies[i] == f) return i;
    return kKeyFamilyCount;
}
// The display rank of a key: family, then the number (any step 1..99: P15 sorts between P10 and P20).
constexpr unsigned key_rank(char fam, unsigned num) { return static_cast<unsigned>(family_rank(fam) * 256 + num); }
constexpr unsigned key_rank(Check c) { return key_rank(family(c), def(c).num); }
// The key as text ("T10", "P15"): three characters and a NUL.
constexpr void key_text(char fam, unsigned num, char (&out)[4]) {
    out[0] = fam; out[1] = static_cast<char>('0' + num / 10); out[2] = static_cast<char>('0' + num % 10); out[3] = 0;
}
constexpr void key_text(Check c, char (&out)[4]) { key_text(family(c), def(c).num, out); }
// The checks in display order (by key).
inline constexpr std::array<Check, kChecks> kByKey = [] {
    std::array<Check, kChecks> o{};
    for (std::size_t i = 0; i < kChecks; ++i) o[i] = static_cast<Check>(i);
    for (std::size_t i = 1; i < kChecks; ++i)
        for (std::size_t j = i; j > 0 && key_rank(o[j]) < key_rank(o[j - 1]); --j) { const Check t = o[j]; o[j] = o[j - 1]; o[j - 1] = t; }
    return o;
}();
constexpr bool keys_valid() {
    for (std::size_t i = 0; i < kChecks; ++i) {
        const CheckDef& d = kDefs[i];
        if (family_rank(d.fam) == kKeyFamilyCount || d.num < 1 || d.num > 99) return false;
        if (i && key_rank(kByKey[i]) == key_rank(kByKey[i - 1])) return false;
    }
    return true;
}
static_assert(keys_valid(), "every check has a key of a known family, two digits, no key twice");

// ---- the result matrix: a verdict per (check, level) ----------------------------------------------------------------------------
// The columns are the PDO / APDO positions 1..kCols; a column's kind is 2 bits (kColKind*: an empty slot, fixed, PPS, AVS; an AVS column
// past position 7 is EPR AVS). A cell reads pass / fail / skip / not applicable: measured there (pass, or fail when any measurement
// there failed), else skip when the run planned the level and did not get to judge it (a refused level, a stopped or unselected
// family), else not applicable (no such measurement at that level: an up-step check at the lowest level, say).
inline constexpr std::size_t kCols = 11;
inline constexpr std::uint8_t kColKindNone = 0, kColKindFix = 1, kColKindPps = 2, kColKindAvs = 3;
enum class Mx : std::uint8_t { Na, Pass, Fail, Skip };
// The kCol* bit a column of that kind (2-bit code) at position col (0-based) takes.
constexpr std::uint8_t col_bit(std::uint8_t kind, std::size_t col) {
    return kind == kColKindFix ? kColFix : kind == kColKindPps ? kColPps : kind == kColKindAvs ? (col >= 7 ? kColEavs : kColAvs) : 0;
}
constexpr std::size_t count_rows() {
    std::size_t n = 0;
    for (const CheckDef& d : kDefs) n += d.cols != kColRun;
    return n;
}
inline constexpr std::size_t kMatrixRows = count_rows();
// The check's row (kMatrixRows for a run check): the per-level checks in id order.
inline constexpr std::array<std::uint8_t, kChecks> kRowOf = [] {
    std::array<std::uint8_t, kChecks> o{};
    std::size_t r = 0;
    for (std::size_t i = 0; i < kChecks; ++i) o[i] = static_cast<std::uint8_t>(kDefs[i].cols == kColRun ? kMatrixRows : r++);
    return o;
}();
constexpr std::size_t matrix_row(Check c) { return kRowOf[static_cast<std::size_t>(c)]; }
struct Matrix {
    struct Row { std::uint16_t seen = 0, fail = 0; };   // bit col: measured there, and failed there
    std::array<Row, kMatrixRows> rows{};
    std::uint32_t kinds = 0;        // 2 bits per column (kColKind*), column 0 in bits 0..1
    std::uint16_t skip_cols = 0;    // columns where an unmeasured cell reads skip (the rest: not applicable)

    constexpr std::uint8_t kind(std::size_t col) const { return static_cast<std::uint8_t>(kinds >> (2 * col) & 3u); }
    // Whether check c has a cell in column col (its row takes the column's kind).
    constexpr bool has(Check c, std::size_t col) const { return col < kCols && (def(c).cols & col_bit(kind(col), col)) != 0; }
    // One measurement of c at position pos (1-based); a run check or a column its row does not take is not kept. A check with an
    // inferred limit (Unverified, never a fail) marks its cells measured only: they read pass here, unverified in the readers.
    constexpr void add(Check c, std::uint8_t pos, bool bad) {
        const std::size_t r = matrix_row(c), col = static_cast<std::size_t>(pos) - 1;
        if (r == kMatrixRows || !pos || !has(c, col)) return;
        rows[r].seen = static_cast<std::uint16_t>(rows[r].seen | 1u << col);
        if (bad && !def(c).inferred) rows[r].fail = static_cast<std::uint16_t>(rows[r].fail | 1u << col);
    }
    constexpr Mx at(Check c, std::size_t col) const {
        const std::size_t r = matrix_row(c);
        if (r == kMatrixRows || !has(c, col)) return Mx::Na;
        if (rows[r].fail >> col & 1u) return Mx::Fail;
        if (rows[r].seen >> col & 1u) return Mx::Pass;
        return skip_cols >> col & 1u ? Mx::Skip : Mx::Na;
    }
    // The columns of a kind (kCol* bits) as a mask.
    constexpr std::uint16_t cols_of(std::uint8_t col_bits) const {
        std::uint16_t m = 0;
        for (std::size_t i = 0; i < kCols; ++i)
            if (col_bits & col_bit(kind(i), i)) m = static_cast<std::uint16_t>(m | 1u << i);
        return m;
    }
};

// PpsStatus fault bits (the check's value; 0 = a clean answer). No-load expectations of the PD CTS (SRC3.7#2).
inline constexpr std::int32_t kPsNotSupported = 1;   // Not_Supported instead of PPS_Status (Get_PPS_Status is required of a PPS source)
inline constexpr std::int32_t kPsNoAnswer = 2;       // nothing within the sink's answer window
inline constexpr std::int32_t kPsVoltage = 4;        // Output Voltage neither 0xFFFF nor within +-3 % (rounded to 20 mV) of the request
inline constexpr std::int32_t kPsCurrent = 8;        // Output Current neither 0x00..0x03 nor 0xFF at no load
inline constexpr std::int32_t kPsOmf = 16;           // OMF set: current limit mode at no load
inline constexpr std::int32_t kPsFlags = 32;         // reserved flag bits (bit 0, bits 4..7) set, or PTF = 2 / 3

// PdoOrder finding bits (the check's value; 0 = in order). Each bit's first revision is in kOrdWords (docs/features/PD_SPEC_RULES.md); the
// judgement is order_fail_bits.
inline constexpr std::int32_t kOrdAvsPps = 1;   // the SPR AVS APDO after a PPS APDO (6.4.1.1 item 5)
inline constexpr std::int32_t kOrdFirst = 2;    // PDO 1 is not the vSafe5V Fixed Supply
inline constexpr std::int32_t kOrdType = 4;     // a PDO out of the type order: fixed, battery, variable, SPR AVS, PPS (or none of them)
inline constexpr std::int32_t kOrdVolt = 8;     // a type out of voltage order (fixed and PPS by maximum, battery and variable by minimum)
inline constexpr std::int32_t kOrdDup = 16;     // two PDOs of the same type and voltage, or a second SPR AVS APDO
inline constexpr std::int32_t kOrdEpr = 32;     // EPR list: the SPR part not zero-filled to 7, or not fixed 28/36/48 V ascending from 8, then one EPR AVS
// A stored card keeps its APDOs' 1-based positions, not the list: the finding pdo_order reports as kOrdAvsPps is an SPR AVS APDO at a position
// beyond the first PPS one (0 = none of that kind). One rule for the lists and for the cards (tests/test_pdspec_plan.cpp keeps them equal).
constexpr bool avs_follows_pps(unsigned first_pps_pos, unsigned last_avs_pos) { return first_pps_pos != 0 && last_avs_pos > first_pps_pos; }
// The first revision each order bit is a Shall in (R2.0 6.4.1, R3.1 6.5.15.1, R3.2 6.4.1.1).
struct OrdWord { std::uint8_t bit, rev; };
inline constexpr std::array kOrdWords{OrdWord{kOrdFirst, 0x20}, OrdWord{kOrdType, 0x20}, OrdWord{kOrdVolt, 0x20}, OrdWord{kOrdDup, 0x20},
                                      OrdWord{kOrdEpr, 0x31}, OrdWord{kOrdAvsPps, 0x32}};
// The order bits that fail at the revision heard (major << 4 | minor; 0 = no Revision answer: the rules up to R3.1 still fail, as
// before the tables: an EPR list's own layout is an R3.1 source's at least).
constexpr std::int32_t order_fail_bits(std::uint8_t heard) {
    std::int32_t m = 0;
    for (const OrdWord& w : kOrdWords)
        if (w.rev <= (heard ? heard : 0x31)) m |= w.bit;
    return m;
}
constexpr std::uint8_t order_rev(std::int32_t bit) {
    for (const OrdWord& w : kOrdWords)
        if (bit & w.bit) return w.rev;
    return 0x20;
}
// The finding a value names first (the judged ones before the note): the grid cell and the detail's Worst.
constexpr const char* order_name(std::int32_t bits) {
    if (bits & kOrdFirst) return K2_P("5V not first");
    if (bits & kOrdType) return K2_P("type order");
    if (bits & kOrdVolt) return K2_P("voltage order");
    if (bits & kOrdDup) return K2_P("duplicate PDO");
    if (bits & kOrdEpr) return K2_P("EPR layout");
    if (bits & kOrdAvsPps) return K2_P("AVS after PPS");
    return K2_P("in order");
}

// The caps power rules (Check::PdpFixed .. PdpEpr): one bit per finding, in the order a value names them (the lowest set bit first: the
// grid cell, the detail's Worst, the footer). '#' in the text is b in the unit: V whole volts, A 50 mA steps, W whole watts. Each word
// names the first PD revision that makes it a fail (major << 4 | minor); below it, or with no Revision heard, the finding is a note
// (caps_meas: hi = kCapsNote). rev 0 = a note at every revision (a soft bit). No bit set reads kCapsPass.
inline constexpr std::size_t kCapsChecks = 4;
inline constexpr std::int32_t kCapsNote = 0xFF;
// The bit every caps rule carries when the source never sent its Source_Capabilities_Extended (the PDP then comes from the PDOs, a lower
// bound: no finding is a verdict). With it every bit is a note, the check reads "no SCE" beside the finding it would have named.
inline constexpr std::int32_t kCapsNoSce = 16;
struct CapsWord {   // members by size (12 bytes), the constructor by meaning
    const char* text;
    std::uint16_t bit;
    Check check;
    char unit;   // 'V', 'A', 'W'; 0 = the text has no '#'
    std::uint8_t rev;   // the first revision it fails on (0x32 = R3.2); 0 = never (a note)
    std::uint8_t until;   // the last revision it fails on (a later one replaced the rule); 0 = every one from rev on
    bool note;  // out of spec but good to have: never a fail, a note at every revision; rev says which revision's rule it is
    bool hard;  // fails at every revision, heard or not (the cable cannot carry the offer)

    consteval CapsWord(Check c, std::uint16_t b, char u, const char* t, std::uint8_t r, bool n = false, bool h = false, std::uint8_t to = 0)
        : text(t), bit(b), check(c), unit(u), rev(r), until(to), note(n), hard(h) {}
};
inline constexpr std::array kCapsWords{
    // docs/features/PD_SPEC_RULES.md: the section of every revision, and why each rev / until.
    CapsWord{Check::PdpFixed, 1, 'V', K2_P("no # fixed"), 0x20},          // a voltage the Max PDP requires is missing (R2.0 Table 10-2, R3.2 Table 3.1)
    CapsWord{Check::PdpFixed, 2, 'A', K2_P("needs #"), 0x20},       // below min(3 A, Present PDP / V); 20 V: PDP / 20, the cable's 3 A
    CapsWord{Check::PdpFixed, 4, 'V', K2_P("# not allowed"), 0x32},       // a Table 3.1 voltage the Max PDP has no place for (Table 3.1 "-")
    // an optional fixed voltage R3.2 3.2.5.1 bars (&gt; 9 V, above the top, EPR; R3.1 10.2.3.1: none on an EPR source): a note
    CapsWord{Check::PdpFixed, 8, 'V', K2_P("# out of spec"), 0x32, true},
    CapsWord{Check::PdpFixed, 16, 0, K2_P("no SCE"), 0},                  // no Source_Capabilities_Extended: the PDOs' PDP is a bound, every finding a note
    CapsWord{Check::PdpFixed, 32, 'A', K2_P("# over cable"), 0x20, false, true},   // a fixed offer above the presented cable's current
    CapsWord{Check::PdpFixed, 64, 'A', K2_P("# over PDP"), 0x20},         // above RoundUp(PDP / V) (R2.0 10.2.3, R3.2 3.2.5.1 item 4a)
    CapsWord{Check::PdpFixed, 128, 'V', K2_P("# W > next V"), 0x32},      // more power than a higher fixed PDO (R3.2 3.2.1 item 2)
    // Over 3 A with Cable Off and no cable read on this attach (no e-marker read): the source saw a cable the K2 did not read, so a
    // note at every revision (caps_unread_bit).
    CapsWord{Check::PdpFixed, 256, 0, K2_P("cable not read"), 0x20, true},
    // The source never asked the presented cable (no SOP' request after the re-attach and the one Hard Reset) though it is EPR capable,
    // over 60 W or offers over 3 A: a caution at every revision (kCapsUnasked, user 2026-12-29).
    CapsWord{Check::PdpFixed, 512, 0, K2_P("cable never asked"), 0},
    CapsWord{Check::PdpAvs, 1, 0, K2_P("no 15V fixed"), 0x32},            // SPR AVS without the 15 V fixed PDO (Table 3.2 note 1)
    CapsWord{Check::PdpAvs, 2, 'V', K2_P("max V want #"), 0x32},         // 15 V at a Max PDP up to 45 W, else 20 V
    CapsWord{Check::PdpAvs, 4, 'A', K2_P("9-15V want #"), 0x32},         // the 9-15 V current = the 15 V fixed PDO's
    CapsWord{Check::PdpAvs, 8, 'A', K2_P("15-20V want #"), 0x32},        // the 15-20 V current = the 20 V fixed PDO's
    CapsWord{Check::PdpAvs, 16, 0, K2_P("no SCE"), 0},
    CapsWord{Check::PdpAvs, 32, 'A', K2_P("# over cable"), 0x20, false, true},
    CapsWord{Check::PdpAvs, 64, 0, K2_P("cable not read"), 0x20, true},
    CapsWord{Check::PdpPps, 1, 'V', K2_P("# Prog barred"), 0x32},         // a Prog the Max PDP does not allow (Table 3.4 "-")
    CapsWord{Check::PdpPps, 2, 'A', K2_P("needs #"), 0x30},         // RoundDown(PDP / V) to 50 mA, at least 3 A; above 3 A only with 5 A (R3.0 Table 10-7)
    // R3.3 3.2.5.2 item 2: PPS needs the SPR AVS APDO. A fail only once the source read the K2's Sink_Capabilities_Extended (AVS bit)
    // and sent caps after it (3.2.4 item 3c); before that the AVS may be deferred (item 3a): "no AVS yet", a note.
    CapsWord{Check::PdpPps, 4, 0, K2_P("no SPR AVS"), 0x33},
    CapsWord{Check::PdpPps, 8, 0, K2_P("no AVS yet"), 0},
    CapsWord{Check::PdpPps, 16, 0, K2_P("no SCE"), 0},
    CapsWord{Check::PdpPps, 32, 0, K2_P("9V out of spec"), 0x32, true},   // R3.2 Table 3.4 / R3.3 Table 3.5: a note
    CapsWord{Check::PdpPps, 64, 'A', K2_P("# over cable"), 0x20, false, true},
    // A Prog the table does not list carries RoundDown(PDP / V), at most the cable's (R3.0 10.2, R3.1 10.2); R3.2 bars it (bit 1).
    CapsWord{Check::PdpPps, 128, 'A', K2_P("Prog want #"), 0x30, false, false, 0x31},
    // A Prog the PDP's row lists is missing (R3.0 / R3.1 10.2.3.2, R3.2 3.2.5.2, R3.3 3.2.5.2: the rows Tables 3.4 and 3.5 share).
    CapsWord{Check::PdpPps, 256, 'V', K2_P("no # Prog"), 0x30},
    CapsWord{Check::PdpPps, 512, 0, K2_P("cable not read"), 0x20, true},
    CapsWord{Check::PdpEpr, 1, 0, K2_P("no 20V fixed"), 0x31},            // the EPR caps drop the 20 V fixed PDO (R3.1 Table 10-9, R3.2 item 6)
    CapsWord{Check::PdpEpr, 2, 0, K2_P("20V fixed want 5A"), 0x31},     // EPR caps at a PDP of 100 W and up: 20 V 5 A (R3.1 Table 10-9, R3.2 item 4)
    CapsWord{Check::PdpEpr, 4, 0, K2_P("no 20V Prog"), 0x32},             // the EPR caps drop the 20 V Prog PPS APDO (item 6)
    CapsWord{Check::PdpEpr, 8, 'W', K2_P("AVS PDP want #"), 0x31},       // the EPR AVS PDP field against the top EPR fixed PDO (R3.1 Table 10-9, R3.2 Table 3.6)
    CapsWord{Check::PdpEpr, 16, 0, K2_P("no SCE"), 0},
    CapsWord{Check::PdpEpr, 32, 0, K2_P("EPR, 3A cable"), 0x32, true},   // EPR Capable on a source that saw no 5 A cable: a note
    CapsWord{Check::PdpEpr, 64, 'A', K2_P("# over cable"), 0x20, false, true},
    CapsWord{Check::PdpEpr, 128, 'V', K2_P("# EPR barred"), 0x31},        // 36 V at a Max PDP up to 140 W, 48 V up to 180 W (R3.1 Table 10-9 note 4)
    CapsWord{Check::PdpEpr, 256, 0, K2_P("cable not read"), 0x20, true},
    CapsWord{Check::PdpEpr, 512, 0, K2_P("cable never asked"), 0},        // here only when the fixed set's row holds a fail
};
// The revision a word's rule comes from (the families of the caps rules, one per revision that introduced them): R2.0 .. R3.3 by rev, a
// soft word (rev 0) with the R3.2 rules it annotates.
inline constexpr std::size_t kCapsRevs = 5;
constexpr std::size_t caps_rev_index(std::uint8_t rev) { return rev >= 0x33 ? 4 : rev == 0x32 || rev == 0 ? 3 : rev == 0x31 ? 2 : rev == 0x30 ? 1 : 0; }
// A word that fails at every revision (the cable limit): its bit is never softened by an old or missing Revision answer.
constexpr bool caps_hard(const CapsWord& w) { return w.hard; }
// Whether a word's finding fails at the revision heard (major << 4 | minor; 0 = no Revision answer: only a hard word fails).
constexpr bool caps_fails(const CapsWord& w, std::uint8_t heard) {
    if (w.note || !w.rev) return false;
    if (w.hard) return true;
    return heard && heard >= w.rev && (!w.until || heard <= w.until);
}
// The bits that read a note at every revision (rev 0 or a note word: the highest of their check, so any other bit still fails it).
constexpr std::int32_t caps_soft(Check c) {
    std::int32_t m = 0;
    for (const CapsWord& w : kCapsWords)
        if (w.check == c && (!w.rev || w.note) && w.bit != kCapsNoSce) m |= w.bit;   // "no SCE" (old cards) is no finding: it marks every finding a note
    return m;
}
inline constexpr const char* kCapsPass = K2_P("fits PDP");
constexpr bool caps_check(Check c) { return family(c) == 'C' && c != Check::PdoOrder && c != Check::CableLimit; }
// The checks that read in words (a finding, not a number) and turn a pass with a note bit set into a note.
constexpr bool word_check(Check c) { return c == Check::PdoOrder || caps_check(c); }
// The entry a value names (nullptr = no finding bit set).
constexpr const CapsWord* caps_word(Check c, std::int32_t bits) {
    for (const CapsWord& w : kCapsWords)
        if (w.check == c && (bits & w.bit)) return &w;
    return nullptr;
}
// The cable rule's note bit of each caps check (the "cable not read" word): Cable Off (or a refused spoof) with no cable read on this
// attach, an offer over 3 A. The source saw the real cable and the K2 did not read it, so the offer is not judged against a guess.
constexpr std::int32_t caps_unread_bit(Check c) {
    return c == Check::PdpFixed ? 256 : c == Check::PdpAvs ? 64 : c == Check::PdpPps ? 512 : c == Check::PdpEpr ? 256 : 0;
}
// PdpFixed's and PdpEpr's "cable never asked" bit (CapsIn::cable_unasked).
inline constexpr std::int32_t kCapsUnasked = 512;
// caps_meas's lo bits 10..13: the bit the cell names and its a / b belong to, as its index + 1 (caps_rules picks it: a fail at the claim,
// else the cable-not-read note, else a judged bit, else the rest; the lowest of a rank). 0 = not kept (a run stored before it, or the
// charger test's Deep stage, whose card forms carry no lo): the cell names its lowest bit, as a / b always did there.
inline constexpr int kCapsNamedShift = 10;
constexpr std::int32_t caps_named_lo(std::int32_t bit) {
    int i = 1;
    while (bit > 1) { bit >>= 1; ++i; }
    return std::int32_t(i) << kCapsNamedShift;
}
constexpr std::int32_t caps_named_bit(Check, std::int32_t bits, std::int32_t lo) {
    const int i = (lo >> kCapsNamedShift) & 15;
    const std::int32_t named = i ? std::int32_t(1) << (i - 1) : 0;
    return (named & bits) ? named : bits & -bits;
}
// The word a stored caps cell names (caps_named_bit), nullptr = no finding.
constexpr const CapsWord* caps_word(Check c, std::int32_t bits, std::int32_t lo) { return caps_word(c, caps_named_bit(c, bits, lo)); }

// The caps note (advisory, never a verdict): PPS without AVS is allowed before PD R3.3.
enum class CapsNote : std::uint8_t { None, PpsNoAvs, PpsAvs, AvsOnly };
constexpr const char* caps_note_name(CapsNote n) {
    return strpack::names<"?",
        strpack::Of<CapsNote::None, "no PPS, no AVS">,
        strpack::Of<CapsNote::PpsNoAvs, "PPS without AVS: allowed before PD R3.3">,
        strpack::Of<CapsNote::PpsAvs, "PPS + AVS present">, strpack::Of<CapsNote::AvsOnly, "AVS without PPS">>(n);
}

// CableLimit's finding bits. An overloaded cable is a safety matter: the weight of a source that drops its output.
inline constexpr std::int32_t kLimOffer = 1;   // a fixed, PPS or SPR AVS offer above the cable's current
inline constexpr std::int32_t kLimEpr = 2;     // EPR mode entered over the cable
inline constexpr std::uint8_t kLimNoReply = 0xFF;

// The entry / handoff probes (T family, run by the programmable family): kEn* fault bits, a clean move is 0.
inline constexpr std::int32_t kEnReject = 1;   // Reject or Wait instead of Accept
inline constexpr std::int32_t kEnRdy = 2;      // PS_RDY later than tSrcTransReq (325 ms SPR), or none
inline constexpr std::int32_t kEnLevel = 4;    // VBUS not inside +-5 % of the request after PS_RDY and the settle allowance
inline constexpr std::int32_t kEnReset = 8;    // the contract went (a Hard Reset either way, a detach)
inline constexpr std::int32_t kEnLanded = 16;  // the level off the one the same Request gave again by more than two programming steps
constexpr bool probe_move_check(Check c) { return c == Check::ApdoEntry || c == Check::ApdoHandoff; }
// The checks only the version 7 record carries: the EPR AVS walk and the stable checks are the PD Spec tool's alone too.
constexpr bool v7_only(Check c) { return static_cast<std::size_t>(c) >= kChecksV51; }

// The programmable checks that belong to the AVS APDO (the rest of the Pps family is PPS), and to the EPR AVS APDO.
constexpr bool avs_check(Check c) { return family(c) == 'A'; }
constexpr bool eavs_check(Check c) { return family(c) == 'E'; }
// The stable checks: the PD Spec tool's alone (the Deep section's 32-check wire is frozen).
constexpr bool stable_check(Check c) { return c == Check::PpsStable || c == Check::AvsStable || c == Check::EAvsStable; }
// The checks the PD Spec tool alone judges (the Deep section's 32-check wire is frozen): the stable checks and everything appended after.
constexpr bool tool_only(Check c) { return stable_check(c) || c >= Check::PpsGain; }
// The EPR counterpart of an AVS check (the engine files an EPR AVS window's measurement there).
inline constexpr Check kEavsOf[][2] = {
    {Check::AvsMonotonic, Check::EAvsMonotonic}, {Check::AvsAccuracy, Check::EAvsAccuracy}, {Check::AvsBand, Check::EAvsBand},
    {Check::AvsPsRdy, Check::EAvsPsRdy}, {Check::AvsOvershoot, Check::EAvsOvershoot}, {Check::AvsTransient, Check::EAvsTransient},
    {Check::AvsTrack, Check::EAvsTrack}, {Check::AvsStable, Check::EAvsStable}, {Check::AvsGain, Check::EAvsGain},
    {Check::AvsStep, Check::EAvsStep}, {Check::AvsRange, Check::EAvsRange}, {Check::AvsRdyEarly, Check::EAvsRdyEarly},
    {Check::AvsToggle, Check::EAvsToggle}, {Check::AvsBacklash, Check::EAvsBacklash},
};
constexpr Check eavs_of(Check c) {
    for (const auto& p : kEavsOf) if (p[0] == c) return p[1];
    return c;
}

// Why a check measured nothing.
enum class Skip : std::uint8_t {
    None, NotOffered, OneLevel, NoPps, NoEpr, NoEprProof, NoCapture, Refused, Stopped, NotReached, SelfPowered, NoData, NotSelected,
    NoAvs, NoSce,
    SmallCharger, NotAsked, NotShown   // CableLimit: at most 60 W and 3 A; the source never asked the cable; the 3 A identity refused
};
inline constexpr Skip kSkipLast = Skip::NotShown;   // the records before version 7 end at NoSce
constexpr const char* skip_name(Skip s) {
    return strpack::names<"?",
        strpack::Of<Skip::None, "-">, strpack::Of<Skip::NotOffered, "not offered">,
        strpack::Of<Skip::OneLevel, "one fixed level">, strpack::Of<Skip::NoPps, "no PPS">,
        strpack::Of<Skip::NoEpr, "no EPR">, strpack::Of<Skip::NoEprProof, "no EPR proof">,
        strpack::Of<Skip::NoCapture, "capture busy">, strpack::Of<Skip::Refused, "level refused">,
        strpack::Of<Skip::Stopped, "run stopped">, strpack::Of<Skip::NotReached, "not reached">,
        strpack::Of<Skip::SelfPowered, "self-powered">, strpack::Of<Skip::NoData, "no data">,
        strpack::Of<Skip::NotSelected, "not selected">, strpack::Of<Skip::NoAvs, "no AVS">,
        strpack::Of<Skip::NoSce, "no SCE">, strpack::Of<Skip::SmallCharger, "max 60W, 3A">,
        strpack::Of<Skip::NotAsked, "cable not asked">, strpack::Of<Skip::NotShown, "cable not shown">>(s);
}

enum class Verdict : std::uint8_t { Pending, Pass, Fail, Skip, Unverified };
constexpr const char* verdict_name(Verdict v) {
    return strpack::names<"?",
        strpack::Of<Verdict::Pending, "pending">, strpack::Of<Verdict::Pass, "pass">, strpack::Of<Verdict::Fail, "fail">,
        strpack::Of<Verdict::Skip, "skip">, strpack::Of<Verdict::Unverified, "unverified">>(v);
}

// One measurement: value with its uncertainty (a time measured between two samples: the event lies in (value - gap, value]).
// lo / hi bound the passing range (Max uses hi, Min uses lo, Range both). Missed only when the whole bracket is outside.
struct Meas {
    std::int32_t value = 0;
    std::int32_t gap = 0;
    std::int32_t lo = 0, hi = 0;
    std::uint8_t a = 0, b = 0;   // the item: from / to position (transitions), APDO position / point index (PPS)
};

// source_reset's where (its cell's a / b): the loss the report names. a bits 0-3 the PDO, bit 4 the level is past 25.5 V, bit 5 VBUS
// went with no Hard Reset, bit 7 the family or probe stage ended there (what it had left was not run); b the level asked for, 100 mV.
// a = 0: a run saved before, or no level asked yet.
inline constexpr std::uint8_t kLossPos = 0x0F, kLossHigh = 0x10, kLossCut = 0x20, kLossEnded = 0x80;
constexpr std::int32_t loss_mv(std::uint8_t a, std::uint8_t b) { return (std::int32_t(b) + ((a & kLossHigh) ? 256 : 0)) * 100; }

// How far outside the passing range (0 = inside, counting the bracket in the measurement's favour).
constexpr std::int32_t excess(Kind k, const Meas& m) {
    std::int32_t over = 0;
    if (k != Kind::Min && m.value - m.gap > m.hi) over = m.value - m.gap - m.hi;
    if (k != Kind::Max && m.value < m.lo) { const std::int32_t under = m.lo - m.value; if (under > over) over = under; }
    return over;
}
constexpr bool passes(Kind k, const Meas& m) { return excess(k, m) == 0; }
// The value a measurement is kept as: one over its limit that passes on its bracket alone is kept at the limit, so a shown worst never
// reads over a limit its verdict passed.
constexpr Meas kept(Kind k, const Meas& m) {
    Meas r = m;
    if (k != Kind::Min && m.value > m.hi && excess(k, m) == 0) r.value = m.hi;
    return r;
}

struct Agg {
    std::uint16_t n = 0, fails = 0;
    std::int32_t worst = 0;          // the value of the worst measurement (largest excess; the largest margin-use while all pass)
    std::int32_t lo = 0, hi = 0;     // the limits it was judged against
    std::uint8_t a = 0, b = 0;
    Skip skip = Skip::None;
    bool worst_failed = false;       // the kept measurement failed (its rank is redone from worst/lo/hi: 20 bytes, RAM)

    // True when the measurement failed (the engine marks the transition's record with it). also_bad: a finding the value does not carry
    // failed it too (the gain check's offset, kept in b).
    bool add(Kind k, const Meas& in, bool also_bad = false) {
        const std::int32_t ex = excess(k, in);
        const Meas m = kept(k, in);
        const bool bad = ex > 0 || also_bad;
        if (bad) ++fails;
        // Among passing measurements the worst is the one closest to its limit. The kept one is ranked again from its stored value
        // without its sample bracket (not kept): a kept failure can only rank higher by less than its bracket, a kept pass ranks exactly.
        if (n++ == 0 || rank(k, m, bad) > rank(k, {worst, 0, lo, hi}, worst_failed)) {
            worst = m.value; lo = m.lo; hi = m.hi; a = m.a; b = m.b; worst_failed = bad;
        }
        return bad;
    }
    static std::int32_t rank(Kind k, const Meas& m, bool failed) {
        if (!failed) return closeness(k, m);
        const std::int32_t ex = excess(k, m);
        return (ex > 0 ? ex : 1) + (1 << 24);
    }
    static constexpr std::int32_t closeness(Kind k, const Meas& m) {
        // Larger = closer to a limit; kept below 2^24 so a failure always ranks higher.
        std::int32_t c = 0;
        if (k != Kind::Min) c = m.value - m.hi + (1 << 23);
        if (k != Kind::Max) { const std::int32_t d = m.lo - m.value + (1 << 23); if (d > c) c = d; }
        return c < 0 ? 0 : c >= (1 << 24) ? (1 << 24) - 1 : c;
    }
    Verdict verdict() const { return n == 0 ? Verdict::Skip : fails ? Verdict::Fail : Verdict::Pass; }   // judged as if sourced
};
static_assert(sizeof(Agg) == 20, "kChecks of these live in RAM for the whole run");

// Marginal (user decision 2026-12-19): a time over its limit by no more than the wire allowance that limit already carries
// (pd_spec_timing.hpp kAcceptWireOverheadMs: the K2 stamps received frames, so its reading carries frame times). It reads as a note
// ("marginal 278.0ms") and, under the score rule below, weighs kMarginalWeight instead of the check's weight. The rows: accept_time,
// pps_ps_rdy, avs_ps_rdy, eavs_ps_rdy, pps_status_time; pps_rdy_spec is a note already, ps_rdy_time / hr_caps / reattach_caps carry no
// allowance. Judged at the record's 0.1 ms grain, so the K2, the record and the host readers (tools/pdspec_blob.py,
// tools/web/k2proto.js) agree. Worst = the largest excess: a marginal worst means every fail was marginal; one fail past the band
// keeps the whole check a fail.
constexpr std::int32_t wire_allowance_us(Check c) {
    switch (c) {
        case Check::AcceptTime: case Check::PpsPsRdy: case Check::AvsPsRdy: case Check::EAvsPsRdy: case Check::PpsStatusTime:
            return std::int32_t(pd::spec::kAcceptWireOverheadMs) * 1000;
        default: return 0;
    }
}
// A cell of such a check reads Unverified only when marginal (none of them is inferred, a note check or a word check).
inline constexpr std::uint8_t kMarginalWeight = 1;   // a marginal check's weight (user 2026-12-19; by the share since 2026-12-28)
constexpr bool marginal_check(Check c) { return wire_allowance_us(c) != 0; }
// value and hi in 0.1 ms (a cell of a Unit::Us check) of a failed measurement.
constexpr bool marginal_cell(Check c, std::int32_t value_q, std::int32_t hi_q) {
    const std::int32_t a = wire_allowance_us(c) / 100;
    return a != 0 && value_q <= hi_q + a;
}
constexpr std::int32_t round_100us(std::int32_t us) { return us >= 0 ? (us + 50) / 100 : -((-us + 50) / 100); }   // specsec::quantize, Unit::Us
constexpr bool marginal(Check c, const Agg& a) {
    return a.verdict() == Verdict::Fail && a.worst_failed && marginal_cell(c, round_100us(a.worst), round_100us(a.hi));
}

// The verdict the result shows: an inferred limit never passes or fails a charger (the count over it stays in fails); a PDO order or
// caps rule that passed with a finding set (an R3.2 rule below a reported R3.2) is a note, not a pass.
constexpr Verdict verdict(Check c, const Agg& a) {
    const Verdict v = a.verdict();
    if (word_check(c) && v == Verdict::Pass && a.worst != 0) return Verdict::Unverified;
    if (def(c).weight == 0 && v == Verdict::Fail) return Verdict::Unverified;   // a note check (PpsRdySpec): over its limit is a note
    if (marginal(c, a)) return Verdict::Unverified;                              // over by no more than the wire allowance
    return def(c).inferred && v != Verdict::Skip ? Verdict::Unverified : v;
}

// ---- per-item records (the report's detail) ------------------------------------------------------------------------------------

// One fixed transition of the walk. Times in units of 0.1 ms (Accept) or ms; 0xFFFF = not seen.
// In RAM 18 bytes, 20 with K2_SPECROWS (the record pool, engine.hpp); on the wire 20 (kTransBytes: flags, a zero byte, ..., gap_ms as a u16 last).
struct TransRec {
    std::uint8_t from = 0, to = 0;       // PDO positions
    std::uint8_t flags = 0;              // kTr* below
    std::uint8_t gap_ms = 0;             // the largest sample gap of the capture (saturates at 255)
    std::uint16_t accept_100us = 0xFFFF; // Request -> Accept
    std::uint16_t psrdy_ms = 0xFFFF;     // Accept -> PS_RDY
    std::uint16_t start_ms = 0xFFFF;     // Accept -> VBUS starts to move
    std::uint16_t band_ms = 0xFFFF;      // Accept -> VBUS inside vSrcNew
    std::uint16_t psrdy_mv = 0;          // VBUS at PS_RDY: the first sample at or after it (0 = unknown)
    std::uint16_t peak_mv = 0;           // highest (up) / lowest (down) VBUS after the Accept
    std::uint16_t final_mv = 0;          // settled level (0 = not settled in the capture)
#if K2_SPECROWS
    std::uint8_t seen = 0, fails = 0;    // per check (kTrBit* below): measured on this transition, and judged failing; RAM only, the per-transition rows
#endif
};
static_assert(sizeof(TransRec) == (K2_SPECROWS ? 20 : 18));
inline constexpr std::size_t kTransBytes = 20;   // a TransRec on the wire
#if K2_SPECROWS
// The per-check bits of TransRec::seen / fails: the checks that measure once per fixed transition.
inline constexpr std::uint8_t kTrBitAccept = 1, kTrBitPsRdy = 2, kTrBitSrcStart = 4, kTrBitEarly = 8, kTrBitOver = 16, kTrBitSlew = 32, kTrBitAcc = 64;
constexpr std::uint8_t tr_bit(Check c) {
    switch (c) {
        case Check::AcceptTime: return kTrBitAccept;
        case Check::PsRdyTime: return kTrBitPsRdy;
        case Check::SrcStart: return kTrBitSrcStart;
        case Check::PsRdyEarly: case Check::PsRdyLow: return kTrBitEarly;
        case Check::Overshoot: return kTrBitOver;
        case Check::RiseTime: case Check::FallTime: return kTrBitSlew;
        case Check::Accuracy: return kTrBitAcc;
        default: return 0;
    }
}
#endif
inline constexpr std::uint8_t kTrEpr = 1, kTrLiveBand = 2, kTrRefused = 4, kTrNoCapture = 8, kTrSuspectStamp = 16;

// One pass of the programmable sweep: one window of an APDO (plan.hpp Prog) at one step class (20 / 100 / 500 mV for PPS, 100 / 500 /
// 1000 mV for AVS, or the two slams), up and back down. Times in units of 0.1 ms, saturating at 0xFFFE; 0xFFFF = never.
struct PassRec {
    std::uint8_t pos = 0;                // APDO position
    std::uint8_t cls = 0;                // step class 0..3 (3 = slam), bit 7 = AVS
    std::uint16_t steps = 0;             // moves measured (a full 20 mV sweep makes hundreds)
    std::uint16_t lo_mv = 0, hi_mv = 0;  // the window swept
    std::uint16_t band_100us = 0;        // the slowest Accept -> inside vPpsNew / vAvsNew (classes 1..3), or the slowest settle on the
                                         // final level (class 0, 20 mV)
    std::uint16_t psrdy_100us = 0;       // the slowest Accept -> PS_RDY
    std::int16_t worst_err_mv = 0;       // the largest |final - requested|, signed
    std::int16_t min_delta_mv = 0;       // the smallest step-to-step change, signed in the step's direction (monotonic)
    std::int16_t over_mv = 0;            // the largest excursion beyond vPpsNew / vAvsNew after the Accept (<= 0: none)
    std::uint16_t out_100us = 0;         // the longest stretch outside the band after the first entry
    std::uint8_t band_fails = 0, psrdy_fails = 0, mono_fails = 0, acc_fails = 0, over_fails = 0, out_fails = 0;   // saturating
    std::uint8_t status = 0;             // the PpsStatus fault bits of the pass's Get_PPS_Status asks, or-ed (PPS only)
    std::uint8_t track = 0;              // 1 = a fold / track break was named in this pass (pd/prog_track.hpp); only the first is judged
};
static_assert(sizeof(PassRec) == 28);
inline constexpr std::size_t kPassBytes = sizeof(PassRec);   // the same on the wire
constexpr void bump_sat(std::uint8_t& n) { if (n < 0xFF) ++n; }
inline constexpr std::uint8_t kPassAvs = 0x80;

// The timer checks' raw numbers (ms; 0xFFFFFFFF = not seen).
struct Timers {
    std::uint32_t pps_ka_ms = 0xFFFFFFFF;    // the PPS Request -> the source's Hard Reset
    std::uint32_t epr_ka_ms = 0xFFFFFFFF;    // keep-alives silenced -> the source's Hard Reset
    std::uint16_t hr_from_mv = 0;            // the level the K2 Hard Reset was sent from
    std::uint16_t hr_off_ms = 0xFFFF, hr_dark_ms = 0xFFFF, hr_on_ms = 0xFFFF, hr_caps_ms = 0xFFFF;
    std::uint16_t det_from_mv = 0;
    std::uint16_t det_off_ms = 0xFFFF, det_back_ms = 0xFFFF;
    std::uint16_t poll_gap_ms = 0;           // the largest poll spacing of the live timer measurements
    // The K2's own state (word 7 on the wire, zero before): its main loop's longest stage of the run (ms, stage::Id), and the timings
    // read off a main-loop time that missed their limit: suspect, not judged (Engine::judge_time).
    std::uint16_t stall_ms = 0;
    std::uint8_t stall_stage = 0, suspect = 0;
};

// ---- the blob ----------------------------------------------------------------------------------------------------------------------
// Little endian. Header (24): magic "PSC3" | state u8 | stop u8 | n_trans u8 | n_pass u8 | score u16 | elapsed_s u16 | flags u8 |
// n_checks u8 | caps_note u8 | opts u8 | families u16 | cable id u8 | cable max_ma / 50 u8 | cable max_mv / 1000 u8 | revision u8 | notes u8 |
// the list-change flag (1 = a CapsChange trailer ends the blob, kChangeBytes; else 0). (PSC2: the first 16 bytes with magic "PSC2", 41
// checks.) Then n_checks x 20 (verdict u8, skip u8, a u8, b u8, n u16, fails u16, worst i32, lo i32, hi i32),
// Timers (32), n_trans x TransRec (20), n_pass x PassRec (28), [CapsChange (68)]. (PSC1, before the programmable sweep: 21 checks, bytes 13..15 zero and
// 14-byte PPS point records; tools/pdspec_blob.py reads both.)
// The "where" of a programmable check's worst value (Agg a / b): a = APDO position | class << 4 | down << 7, b = the target / 100 mV.
inline constexpr std::size_t kBlobHeader = 24, kAggBytes = 20, kTimerBytes = 32;
inline constexpr std::size_t kMaxTrans = 60;   // the walk of 8 nodes (56) plus room
inline constexpr std::size_t kMaxPass = 16;    // kMaxProg windows x kClasses
// The transitions and the passes share one pool (engine.hpp kPoolBytes): its wire form is at most kMaxTrans transitions' bytes, passes
// or not (engine.hpp asserts it), so the records add kMaxTrans x kTransBytes, not both maxima.
inline constexpr std::size_t kMaxRecBytes = kMaxTrans * kTransBytes;
inline constexpr std::size_t kMaxBlob = kBlobHeader + kChecks * kAggBytes + kTimerBytes + kMaxRecBytes;
inline constexpr std::uint8_t kOptFull20 = 1;  // opts: the 20 mV class swept the whole window (else three 10-step windows)
inline constexpr std::uint8_t kOptEprAvs = 2;  // opts: the EPR AVS APDO the run met (Env::epr_avs) is a window too; not kept in opts()
inline constexpr std::uint8_t kOptUnlocks = 8;  // opts (session only, not kept in the blob): present the plain cable, the EPR spoof and the Xiaomi 6 A cable in turn, one pass each
inline constexpr std::uint8_t kOptPhone = 4;   // opts: the 20 mV class over the zones plus 6.6-11 V and 13.6-21 V (plan.hpp Fine::Phone; kOptFull20 wins)

// The family mask: what a run judged (an engine input, kept in the result). Bits 0..5 are the run units of the first masks (a fixed
// transition walk, the programmable sweep, the PPS and EPR timeouts, the K2 Hard Reset, the detach gap); the sweep's AVS and EPR AVS
// windows and the caps rules of each PD revision have bits of their own. A mask without kFamNew is an old one (all windows, all caps
// rules, whatever its low bits select); 0 selects everything.
inline constexpr std::uint16_t kFamFixed = 1, kFamPps = 2, kFamPpsTimeout = 4, kFamEprTimeout = 8, kFamReset = 16, kFamDetach = 32,
                               kFamAvs = 64, kFamEprAvs = 128, kFamCaps = 0x1F00, kFamNew = 0x8000;
inline constexpr std::uint16_t kFamTimeouts = kFamPpsTimeout | kFamEprTimeout, kFamHardReset = kFamReset | kFamDetach;
inline constexpr std::uint16_t kFamAll = kFamNew | kFamCaps | 0xFF;
constexpr std::uint16_t fam_caps_bit(std::size_t rev_index) { return static_cast<std::uint16_t>(0x100u << rev_index); }
// The bits of a check's words whose revision family is selected (the family mask, kFamCaps): 0 = none of the check's words is.
constexpr std::int32_t caps_sel_bits(Check c, std::uint16_t mask) {
    std::int32_t m = 0;
    for (const CapsWord& w : kCapsWords)
        if (w.check == c && (mask & fam_caps_bit(caps_rev_index(w.rev)))) m |= w.bit;
    return m;
}
// What a caps value's bits mean at the revision the source reported (heard: major << 4 | minor, 0 = none): hard = bits that fail at every
// revision, notes = bits that stay a note (soft words, and findings of a revision above the heard one). A bit in neither is a judged fail.
struct CapsJudge { std::int32_t hard, notes; };
constexpr CapsJudge caps_judge(Check c, std::uint8_t heard) {
    CapsJudge j{0, caps_soft(c)};
    for (const CapsWord& w : kCapsWords) {
        if (w.check != c) continue;
        if (caps_hard(w)) j.hard |= w.bit;
        else if (w.bit != kCapsNoSce && !caps_fails(w, heard)) j.notes |= w.bit;
    }
    return j;
}
// A caps value split by the revision family of each finding (caps_rev_index: bit i = R2.0, R3.0, R3.1, R3.2, R3.3): the families with a judged
// fail and the families with a note only. The findings of one family are the words whose rule first applies at that revision.
struct CapsSplit { std::uint8_t fail, note; };
constexpr CapsSplit caps_split(Check c, std::int32_t bits, std::uint8_t heard) {
    CapsSplit s{0, 0};
    if (bits & kCapsNoSce) return s;   // an old card: no SCEDB, every finding a bound, no finding at all
    const CapsJudge j = caps_judge(c, heard);
    for (const CapsWord& w : kCapsWords) {
        if (w.check != c || !(bits & w.bit)) continue;
        const auto f = static_cast<std::uint8_t>(1u << caps_rev_index(w.rev));
        if ((j.hard & w.bit) || !(j.notes & w.bit)) s.fail |= f;
        else s.note |= f;
    }
    s.note &= static_cast<std::uint8_t>(~s.fail);   // a family with a fail counts as a fail, not also as a note
    return s;
}
// The finding bits of a word check that fail at the revision heard (0 = none: a pass, or a note when bits are set). The K2's cells, the
// web (k2proto.js pdSpecWordFails) and tools/pdspec_blob.py judge stored runs with it, so a re-tag needs no re-run. kCapsNoSce (an old
// card: the PDOs' PDP was a bound) leaves only the hard bits.
// The caps words a run stored before the claim (no header claim in its order cell) computed by the strictest rules (R3.2's PDP basis and
// PPS currents, the Prog rows): judged at a header claim they could fail a rule R3.0 V1.1 or R2.0 allows, so they stay notes there.
constexpr std::int32_t claim_loose(Check c) { return c == Check::PdpFixed ? 1 : c == Check::PdpPps ? (2 | 128 | 256) : 0; }
// heard = the claimed revision (Claim::code; 0 = not known: a caps finding is a note, the order rules up to R3.1 fail); legacy = a
// header claim on a run stored before the claim (claim_loose).
constexpr std::int32_t word_fail_bits(Check c, std::int32_t bits, std::uint8_t heard, bool legacy = false) {
    if (c == Check::PdoOrder) return bits & order_fail_bits(heard);
    if (!caps_check(c)) return 0;
    const CapsJudge j = caps_judge(c, heard);
    return bits & (j.hard | ((bits & kCapsNoSce) ? 0 : ~(j.notes | kCapsNoSce | (legacy ? claim_loose(c) : 0))));
}
constexpr Verdict word_verdict(Check c, std::int32_t bits, std::uint8_t heard, bool legacy = false) {
    return word_fail_bits(c, bits, heard, legacy) ? Verdict::Fail : bits ? Verdict::Unverified : Verdict::Pass;
}

// The revision the source claims (docs/features/PD_SPEC_RULES.md "The claim"): its Revision answer, else its message header (2.0 claims R2.0, 3.x
// R3.0 at least: the header cannot say 3.1 or later); an EPR list (or EPR mode) raises it to R3.1 at least. Judged against every rule of
// that revision and the ones before it.
enum class ClaimFrom : std::uint8_t { None, Header, Revision, Epr };
struct Claim {
    std::uint8_t code = 0;      // major << 4 | minor; 0 = none (no caps heard, or a record that kept no header)
    ClaimFrom from = ClaimFrom::None;
    std::uint8_t header = 0;    // the header's claim when known (0x20, 0x30; 0 = not kept)
    bool legacy = false;        // a header claim on a run stored before the claim (word_fail_bits legacy)
    std::uint8_t answer = 0;    // the Revision answer (0 = none): what an EPR raise overrode, with the header
    constexpr bool disagree() const { return from == ClaimFrom::Revision && header && (header >> 4) != (code >> 4); }
};
constexpr std::uint8_t header_claim(std::uint8_t spec_rev) { return spec_rev >= 2 ? 0x30 : spec_rev == 1 ? 0x20 : 0; }
inline constexpr std::int32_t kClaimEpr = 0x100;   // the PdoOrder cell's lo: an EPR list was read (with the header's claim below)
inline constexpr std::uint8_t kEprClaim = 0x31;    // EPR came with R3.1
// A check that is measured only after an EPR list was read: the EPR caps rule, EPR keep-alive, the EPR AVS walk.
constexpr bool epr_check(Check c) { return c == Check::PdpEpr || c == Check::EprKeepAlive || eavs_check(c); }
// From the PdoOrder cell (b = the Revision answer, lo = the header's claim and kClaimEpr since the claim; both 0 before), the record's
// revision byte (the Revision answer, else the header's: ToolMeta rev, the blob's revision) and whether an EPR check was measured.
constexpr Claim claim_of(std::uint8_t b, std::int32_t order_lo, std::uint8_t meta, bool epr = false) {
    const std::int32_t h0 = order_lo & ~kClaimEpr;
    const bool ok = order_lo >= 0 && order_lo < 2 * kClaimEpr && (h0 == 0x20 || h0 == 0x30 || (h0 == 0 && order_lo));   // a claim's lo only
    const auto lo = static_cast<std::uint8_t>(ok ? h0 : 0);
    epr = epr || (ok && (order_lo & kClaimEpr));
    Claim c;
    if (b) c = {b, ClaimFrom::Revision, lo, false, b};
    else if (lo) c = {lo, ClaimFrom::Header, lo, false, 0};
    else if (ok) c = {};   // EPR read, no header kept (not written: a header comes with every list)
    else if (const auto h = static_cast<std::uint8_t>(meta >= 0x30 ? 0x30 : meta >= 0x20 ? 0x20 : 0)) c = {h, ClaimFrom::Header, h, true, 0};   // the byte is the header's
    if (epr && c.code < kEprClaim) { c.code = kEprClaim; c.from = ClaimFrom::Epr; }
    return c;
}
constexpr std::uint16_t fam_normal(std::uint16_t m) {
    if (!m) return kFamAll;
    if (m & kFamNew) return m;
    if (m & kFamPps) m |= kFamAvs;   // the EPR AVS walk was an option then (kOptEprAvs adds it): it stays one for an old mask
    return static_cast<std::uint16_t>(m | kFamCaps | kFamNew);
}
// A run of every family. The EPR AVS window does not count: it was an option (fam_normal). A family the charger or the cable does not have
// is skipped inside the run and stays in the mask.
constexpr bool fam_full(std::uint16_t m) { return (fam_normal(m) | kFamEprAvs) == kFamAll; }
// Whether a card's saved run (mask `was`) stays when a run with mask `now` ends: it judged every family and `now` leaves one of them out.
constexpr bool fam_keeps(std::uint16_t was, std::uint16_t now) { return fam_full(was) && (fam_normal(was) & ~fam_normal(now)) != 0; }
static_assert(fam_full(0) && fam_full(0x3F) && fam_full(kFamNew | kFamCaps | 0x7F) && !fam_full(0x02) && !fam_full(kFamNew));
static_assert(fam_keeps(0, kFamPps) && !fam_keeps(0, 0) && !fam_keeps(0x3F, kFamAll) && fam_keeps(kFamAll, 0x3F) && !fam_keeps(kFamPps, kFamFixed));

// The cable the source saw (the PD Spec's choice and what it states): id 0 = none chosen (an old result), 1 Off, 2 3 A, 3 5 A, 4 EPR,
// 5 a vendor's spoof, 6 a spoof that could not be presented (the run judged the physical cable as Off does); the limits are the
// e-marker's (whole 50 mA / whole volts on the wire). Off and refused with limits 0 / 0: no cable read on this attach (Cable::unread);
// before that state existed they carried 3 A / 20 V for it.
inline constexpr std::uint8_t kCableUnset = 0, kCableOff = 1, kCable3A = 2, kCable5A = 3, kCableEpr = 4, kCableVendor = 5, kCableRefused = 6;
// The cable choice as the remote and the tool state it (one byte): 0 = the default (EPR), 1 Off, 2 3 A, 3 5 A (built-in identity 0), 4 EPR
// (built-in 1), kPickBuiltin + id a built-in vendor identity, kPickSaved + seq a saved clone.
inline constexpr std::uint8_t kPickDefault = 0, kPickOff = 1, kPick3A = 2, kPick5A = 3, kPickEpr = 4, kPickBuiltin = 16, kPickSaved = 64;
struct Cable {
    std::uint8_t id = kCableUnset;
    std::uint16_t max_ma = 3000, max_mv = 20000;
    bool unasked = false;   // refused because the source never asked it (not on the wire: the caps cells carry the finding)
    constexpr bool a5() const { return max_ma >= 5000; }
    constexpr bool epr() const { return max_mv > 20000 && max_ma >= 5000; }
    // Off or a refused spoof with no cable read on this attach (limits 0 / 0, kept so on the wire): the cable rules are notes.
    constexpr bool unread() const { return (id == kCableOff || id == kCableRefused) && max_ma == 0; }
};

struct SegTag;
struct BlobHead {
    std::uint8_t state = 0, stop = 0, n_trans = 0, n_pass = 0;
    std::uint16_t score = 0, elapsed_s = 0;
    std::uint8_t flags = 0;
    CapsNote caps_note = CapsNote::None;
    std::uint8_t opts = 0;
    std::uint16_t families = kFamAll;   // PSC3: the family mask the run judged
    Cable cable{};                      // PSC3: the cable presented
    std::uint8_t rev = 0;               // PSC3: the revision the source reported (major << 4 | minor; 0 = none heard)
    std::uint8_t notes = 0;             // PSC3: the checks that read a note
    std::uint32_t fp = 0;               // the charger's fingerprint (report_card::fingerprint, as the cards key it; 0 = none): the tail
    const std::uint8_t* prov = nullptr; // the run's provenance record (k2/chargertest/provenance.hpp, kProvBytes) after the fp; null = none
    const ProbeLists* lists = nullptr;  // the probe lists after the provenance (with it only); null or empty = none
    const SegTag* seg = nullptr;        // the segment tag after the lists (with the provenance only); null = none
};

// A run the source's list stopped (Stop::CapsChanged): why, the run's list, the one that differs, and where. why Corrupt = the new list
// fails caps_check (fault / pos name the first bad PDO), NeverSettled = no quiet second inside kCapsSettleMaxMs; the list words are
// PDOs 1..7 (0 = empty), or for an EPR list (epr) its PDOs 8..11. The blob carries it as a trailer (header byte 23 = 1): 68 bytes after
// the pass records, only for this stop, so every other blob and the card / QR record stay as they were.
// The PPS timeout's finding (its Agg b bit): the list after the timeout's Hard Reset lacked the run's PPS APDOs and a re-attach brought
// them back (Baseus Blade H1 bank, 2026-12-16); the run went on.
inline constexpr std::uint8_t kKaPpsWithdrawn = 1;
enum class ChgWhy : std::uint8_t { None, Corrupt, Voltage, Less, Added, Removed, NeverSettled, Churn };
constexpr const char* chg_name(ChgWhy w) {
    return strpack::names<"?",
        strpack::Of<ChgWhy::None, "none">, strpack::Of<ChgWhy::Corrupt, "corrupt">, strpack::Of<ChgWhy::Voltage, "voltage">,
        strpack::Of<ChgWhy::Less, "less current">, strpack::Of<ChgWhy::Added, "PDO added">,
        strpack::Of<ChgWhy::Removed, "PDO removed">, strpack::Of<ChgWhy::NeverSettled, "never settled">,
        strpack::Of<ChgWhy::Churn, "list keeps changing">>(w);
}
struct CapsChange {
    ChgWhy why = ChgWhy::None;
    std::uint8_t fault = 0;           // pd::CapsFault of a Corrupt list
    std::uint8_t pos = 0;             // 1-based position of the first bad / differing PDO (0 = none)
    bool epr = false;                 // the new list is the EPR one (new_raw = its positions 8-11)
    bool cont = false;                // the change did not stop the run: it ended as a finished segment and the next run goes on (byte 7)
    std::uint8_t family = 0, item = 0, items = 0;   // where the run was (Family, 0-based item, items)
    std::uint32_t at_ms = 0;          // ms into the run
    std::uint32_t old_raw[7] = {}, new_raw[7] = {};
};
inline constexpr std::size_t kChangeBytes = 12 + 2 * 7 * 4;
// The fingerprint tail (BlobHead::fp, u32): the last 4 bytes of a 1.4 blob, after everything else. Readers find it by the length (older
// blobs end without it), so older readers, which stop at what the header counts, are unchanged.
inline constexpr std::size_t kFpBytes = 4;
// The provenance tail (1.4.2 on): the build and the cable the charger saw (provenance::kBytes, its own version byte first), after the
// fingerprint. Readers find it by the length; older readers stop at the fingerprint.
inline constexpr std::size_t kProvBytes = 30;
// The probe lists tail (ProbeLists, toggle.hpp; its len byte first): after the provenance, only with it. Readers find it by the length;
// older readers stop at the provenance.

// The segment tag (a run that is one list's part of a START, see engine.hpp SegInfo): after the probe lists, which are then always present
// (a header-only list, kPlEmpty bytes, when the run has none) so a reader that knows the lists finds the tag at their end and an older one
// stops at them. Written only when the run belongs to a group (a list change split it): every other blob is as it was.
inline constexpr std::size_t kSegBytes = 17, kPlEmpty = 4;
struct SegTag {
    std::uint8_t flags = 0;        // bit0: the run ended on a list change (the next segment follows), bit1: a presentation pass follows (a cable presentation of its own), bit2: the list is the one an earlier presentation judged (next_id = its id): nothing measured
    std::uint8_t seg = 0, pass = 0;   // the segment's number in the START (0 first), the cable presentation's number
    std::uint8_t events = 0, fresh = 0;   // list changes of the pass so far, the lists among them never seen before
    std::uint8_t act = 0, act_pos = 0;    // what the K2 did last before the change (Act), the level it asked for
    std::uint16_t act_mv = 0;
    std::uint32_t list_id = 0, next_id = 0;   // the list this segment ran on (list_epoch.hpp list_id) and the one it ended on (0 = none)
};
constexpr std::size_t blob_len(std::size_t n_trans, std::size_t n_pass, bool chg = false, bool prov = false, std::size_t lists = 0, bool seg = false) {
    return kBlobHeader + kChecks * kAggBytes + kTimerBytes + n_trans * kTransBytes + n_pass * kPassBytes + (chg ? kChangeBytes : 0) + kFpBytes +
           (prov ? kProvBytes + (seg && lists < kPlEmpty ? kPlEmpty : lists) + (seg ? kSegBytes : 0) : 0);
}

// ---- one outcome: a re-run of a charger against its stored run -------------------------------------------------------------------
// Two runs' check is one outcome when it reads the same verdict and skip and the worst values lie within the check's margin: a tenth
// of its limit (Max: hi, Min: lo, Range: the half width, or the closed side of an open one), at least the unit's floor (us 500,
// ms 2, mV 50; a count is exact). An event that never came (kNever) matches only itself. The run's limits judge the margin.
inline constexpr std::array<std::int32_t, 6> kSameFloor{500, 2, 50, 0, 10, 10};   // per Unit: Us, Ms, Mv, Count, Pct (0.1 %), Mv1
constexpr std::int32_t same_margin(Check c, std::int32_t lo, std::int32_t hi) {
    const CheckDef& d = kDefs[static_cast<std::size_t>(c)];
    const auto mag = [](std::int32_t v) { return v < 0 ? -v : v; };
    std::int32_t ref = d.kind == Kind::Max ? hi : d.kind == Kind::Min ? lo
                     : hi >= kOpenLimit ? lo : lo <= -kOpenLimit ? hi : (hi - lo) / 2;
    ref = mag(ref) / 10;
    const std::int32_t floor = kSameFloor[static_cast<std::size_t>(d.unit)];
    return d.unit == Unit::Count ? 0 : ref > floor ? ref : floor;
}
// a and b: one check's aggregate as the blob carries it (kAggBytes: verdict, skip, a, b, n, fails, worst, lo, hi).
constexpr bool same_agg(Check c, std::span<const std::uint8_t> a, std::span<const std::uint8_t> b) {
    if (a.size() < kAggBytes || b.size() < kAggBytes || a[0] != b[0] || a[1] != b[1]) return false;
    const auto i32 = [](std::span<const std::uint8_t> s, std::size_t at) {
        return static_cast<std::int32_t>(std::uint32_t(s[at]) | std::uint32_t(s[at + 1]) << 8 | std::uint32_t(s[at + 2]) << 16 | std::uint32_t(s[at + 3]) << 24);
    };
    const std::int32_t wa = i32(a, 8), wb = i32(b, 8);
    if (wa == kNever || wb == kNever) return wa == wb;
    const std::int32_t d = wa > wb ? wa - wb : wb - wa;
    return d <= same_margin(c, i32(b, 12), i32(b, 16));
}

// Writes the byte at blob offset `off` (a streaming reader: the K2 never holds the whole blob, the remote reads it in chunks).
class BlobReader {
public:
    BlobReader(const BlobHead& h, std::span<const Agg> agg, const Timers& t, std::span<const TransRec> tr, std::span<const PassRec> pp,
               const CapsChange* chg = nullptr)
        : h_(h), agg_(agg), t_(t), tr_(tr), pp_(pp), chg_(chg) {}
    std::size_t size() const { return blob_len(tr_.size(), pp_.size(), chg_ != nullptr, h_.prov != nullptr, h_.lists ? h_.lists->size() : 0, h_.seg != nullptr); }
    std::size_t read(std::size_t off, std::span<std::uint8_t> out) const {
        std::size_t n = 0;
        for (; n < out.size() && off + n < size(); ++n) out[n] = at(off + n);
        return n;
    }

private:
    static std::uint8_t le(std::uint32_t v, std::size_t i) { return std::uint8_t(v >> (8 * i)); }
    std::uint8_t at(std::size_t o) const {
        if (o < kBlobHeader) {
            switch (o) {
                case 0: return 'P'; case 1: return 'S'; case 2: return 'C'; case 3: return '3';
                case 4: return h_.state; case 5: return h_.stop; case 6: return h_.n_trans; case 7: return h_.n_pass;
                case 8: case 9: return le(h_.score, o - 8);
                case 10: case 11: return le(h_.elapsed_s, o - 10);
                case 12: return h_.flags;
                case 13: return std::uint8_t(kChecks);
                case 14: return std::uint8_t(h_.caps_note);
                case 15: return h_.opts;
                case 16: case 17: return le(h_.families, o - 16);
                case 18: return h_.cable.id;
                case 19: return std::uint8_t(h_.cable.max_ma / 50);
                case 20: return std::uint8_t(h_.cable.max_mv / 1000);
                case 21: return h_.rev;
                case 22: return h_.notes;
                case 23: return chg_ ? 1 : 0;   // 1 = the list-change trailer follows the pass records
                default: return 0;
            }
        }
        o -= kBlobHeader;
        if (o < kChecks * kAggBytes) {
            const std::size_t k = o / kAggBytes, i = o % kAggBytes;
            const Agg& a = agg_[k];
            switch (i) {
                case 0: return std::uint8_t(verdict(Check(k), a));
                case 1: return std::uint8_t(a.skip);
                case 2: return a.a;
                case 3: return a.b;
                case 4: case 5: return le(a.n, i - 4);
                case 6: case 7: return le(a.fails, i - 6);
                default: break;
            }
            if (i < 12) return le(std::uint32_t(a.worst), i - 8);
            if (i < 16) return le(std::uint32_t(a.lo), i - 12);
            return le(std::uint32_t(a.hi), i - 16);
        }
        o -= kChecks * kAggBytes;
        if (o < kTimerBytes) {
            const std::uint32_t w[8] = {t_.pps_ka_ms, t_.epr_ka_ms, std::uint32_t(t_.hr_from_mv) | std::uint32_t(t_.hr_off_ms) << 16,
                                        std::uint32_t(t_.hr_dark_ms) | std::uint32_t(t_.hr_on_ms) << 16,
                                        std::uint32_t(t_.hr_caps_ms) | std::uint32_t(t_.det_from_mv) << 16,
                                        std::uint32_t(t_.det_off_ms) | std::uint32_t(t_.det_back_ms) << 16, t_.poll_gap_ms,
                                        std::uint32_t(t_.stall_ms) | std::uint32_t(t_.stall_stage) << 16 | std::uint32_t(t_.suspect) << 24};
            return le(w[o / 4], o % 4);
        }
        o -= kTimerBytes;
        if (o < tr_.size() * kTransBytes) return bytes(tr_[o / kTransBytes], o % kTransBytes);
        o -= tr_.size() * kTransBytes;
        if (o < pp_.size() * kPassBytes) return bytes(pp_[o / kPassBytes], o % kPassBytes);
        o -= pp_.size() * kPassBytes;
        if (chg_ && o < kChangeBytes) return change(o);
        if (chg_) o -= kChangeBytes;
        if (o < kFpBytes) return le(h_.fp, o);
        o -= kFpBytes;
        if (o < kProvBytes) return h_.prov[o];
        o -= kProvBytes;
        const std::size_t pl = h_.lists ? h_.lists->size() : 0, pn = h_.seg && pl < kPlEmpty ? kPlEmpty : pl;
        if (o < pn) return pl ? h_.lists->at(o) : o == 0 ? std::uint8_t(kPlEmpty - 1) : std::uint8_t(0);   // a header-only list: len 3, no toggles, no spans
        return seg(o - pn);
    }
    // The segment tag: flags, seg, pass, events, fresh, act, act_pos, act_mv u16, list_id u32, next_id u32 (kSegBytes).
    std::uint8_t seg(std::size_t o) const {
        const SegTag& s = *h_.seg;
        const std::uint8_t b[7] = {s.flags, s.seg, s.pass, s.events, s.fresh, s.act, s.act_pos};
        if (o < 7) return b[o];
        if (o < 9) return le(s.act_mv, o - 7);
        if (o < 13) return le(s.list_id, o - 9);
        return le(s.next_id, o - 13);
    }
    // The trailer: why, fault, pos, flags (bit 0 = EPR list), family, item, items, 0, at_ms u32, then the run's 7 words, then the new 7.
    std::uint8_t change(std::size_t o) const {
        const CapsChange& c = *chg_;
        if (o < 8) {
            const std::uint8_t b[8] = {std::uint8_t(c.why), c.fault, c.pos, std::uint8_t(c.epr ? 1 : 0), c.family, c.item, c.items, std::uint8_t(c.cont ? 1 : 0)};
            return b[o];
        }
        if (o < 12) return le(c.at_ms, o - 8);
        o -= 12;
        return le(o < 28 ? c.old_raw[o / 4] : c.new_raw[(o - 28) / 4], o % 4);
    }
    static std::uint8_t bytes(const TransRec& r, std::size_t i) {
        const std::uint16_t w[10] = {std::uint16_t(r.from | r.to << 8), r.flags, r.accept_100us, r.psrdy_ms, r.start_ms,
                                     r.band_ms, r.psrdy_mv, r.peak_mv, r.final_mv, r.gap_ms};
        return le(w[i / 2], i % 2);
    }
    static std::uint8_t bytes(const PassRec& r, std::size_t i) {
        const std::uint16_t w[14] = {std::uint16_t(r.pos | r.cls << 8), r.steps, r.lo_mv, r.hi_mv, r.band_100us, r.psrdy_100us,
                                     std::uint16_t(r.worst_err_mv), std::uint16_t(r.min_delta_mv), std::uint16_t(r.over_mv), r.out_100us,
                                     std::uint16_t(r.band_fails | r.psrdy_fails << 8), std::uint16_t(r.mono_fails | r.acc_fails << 8),
                                     std::uint16_t(r.over_fails | r.out_fails << 8), std::uint16_t(r.status | r.track << 8)};
        return le(w[i / 2], i % 2);
    }
    const BlobHead& h_;
    std::span<const Agg> agg_;
    const Timers& t_;
    std::span<const TransRec> tr_;
    std::span<const PassRec> pp_;
    const CapsChange* chg_;
};

// The score rule (user decision 2026-12-28): a failing check adds its weight x1, x5 or x10 by the share of its own measurements that
// failed, so a count that moves with a tester's noise moves the score in steps. Under kShareMinN measurements it is always x1.
// tools/pdspec_blob.py and tools/web/k2proto.js hold the twins (tests/fixtures/pdspec/score_vectors.tsv).
inline constexpr std::uint32_t kShareMinN = 20, kShareMidPct = 4, kShareHighPct = 33, kShareMid = 5, kShareHigh = 10;
constexpr std::uint32_t share_factor(std::uint32_t n, std::uint32_t fails) {
    if (n < kShareMinN || fails * 100 < n * kShareMidPct) return 1;
    return fails * 100 < n * kShareHighPct ? kShareMid : kShareHigh;
}
// One check's points: none for an inferred limit or no fail; a marginal one weighs kMarginalWeight, by the same shares.
constexpr std::uint32_t penalty(Check c, std::uint32_t n, std::uint32_t fails, bool marg) {
    const CheckDef& d = def(c);
    if (d.inferred || !fails) return 0;
    return (marg ? kMarginalWeight : d.weight) * share_factor(n, fails);
}
// The run's score: the checks' points, summed (saturates at 0xFFFF).
inline std::uint16_t score(std::span<const Agg> agg) {
    std::uint32_t s = 0;
    for (std::size_t k = 0; k < agg.size() && k < kChecks; ++k) s += penalty(Check(k), agg[k].n, agg[k].fails, marginal(Check(k), agg[k]));
    return std::uint16_t(s > 0xFFFF ? 0xFFFF : s);
}

}  // namespace k2::pdspec
