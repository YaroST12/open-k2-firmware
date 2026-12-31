// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/charger_test.hpp"
#ifdef __arm__
#include "k2/ui/ui_pages.hpp"
#endif
#include "k2/chargertest/prog_check.hpp"
#include "k2/chargertest/text_out.hpp"
#include "k2/core/fmt.hpp"
#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/pd/link_guard.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/pd_spec_timing.hpp"
#include "k2/fastcharge/qc.hpp"
#include <algorithm>
#include <bit>
#include <cstdlib>
#include <cstring>
#include <type_traits>

namespace k2::charger_test {
// The unit and verdict sets the Runner's row scans take (count_rows, skip_rows, end_rows).
static constexpr unsigned bit(Unit u) { return 1u << unsigned(u); }
static constexpr unsigned bit(Verdict v) { return 1u << unsigned(v); }
static constexpr unsigned kPdUnits = bit(Unit::Pd) | bit(Unit::PdLow), kLegacyUnits = ~kPdUnits, kAllUnits = ~0u;
static constexpr unsigned kVoocUnits = bit(Unit::Vooc) | bit(Unit::SuperVooc) | bit(Unit::SuperVooc65);
static constexpr unsigned kRan = ~(bit(Verdict::Pending) | bit(Verdict::Skip));
Group group(Algorithm a) {
    constexpr Group groups[] = {
        Group::Pd, Group::Pd, Group::Pd, Group::Pd, Group::Pd, Group::Qc2, Group::Qc3,
        Group::Qc3Plus, Group::Afc, Group::Fcp, Group::Scp, Group::Vooc, Group::SuperVooc,
        Group::SuperVooc65, Group::Ufcs, Group::Vivo, Group::Pd, Group::Pd, Group::Pd, Group::Pd, Group::Qc2, Group::Qc3
    };
    static_assert(std::size(groups) == unsigned(Algorithm::Count));
    return a < Algorithm::Count ? groups[unsigned(a)] : Group::Count;
}
const char* name(Algorithm a) {
    constexpr auto names = strpack::texts<
        "PD2.0 fixed", "PD3.x fixed", "PD3.1+ EPR", "PD3.2+ SPR AVS", "PPS (PD3.x)",
        "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC 5V handshake", "SVOOC 5V handshake",
        "SVOOC65 5V handshake", "UFCS", "VIVO", "PD3.0 revision", "PD3.1 revision", "PD3.2 revision", "EPR AVS", "QC2 Class B", "QC3 Class B"
>;
    static_assert(std::size(names) == unsigned(Algorithm::Count));
    return a < Algorithm::Count ? names[unsigned(a)] : "?";
}
const char* name(Group g) {
    static constexpr auto names = strpack::texts<"PD", "QC2", "QC3", "QC3+", "AFC", "FCP", "SCP", "VOOC", "SVOOC", "SVOOC65", "UFCS", "VIVO">;
    return g < Group::Count ? names[static_cast<unsigned>(g)] : "?";
}
const char* name(Verdict v) {
    static constexpr const char* names[] = {"WAIT", "RUN", "PASS", "FAIL", "SKIP"};
    return names[static_cast<unsigned>(v)];
}
const char* name(Level l) {
    static constexpr auto names = strpack::texts<"Medium", "Light", "Deep", "Old">;   // Old: the retired byte 3 on an old card
    static_assert(std::size(names) == unsigned(Level::Retired) + 1);
    return unsigned(l) <= unsigned(Level::Retired) ? names[unsigned(l)] : "?";
}
const char* name(Reason r) {
    static constexpr auto names = strpack::texts<
        "", "disabled", "not advertised", "over voltage cap", "not implemented", "confirm no load",
        "no power monitor", "no source", "load attached", "tool busy", "fake offers",
        "request failed", "timeout", "voltage outside band", "hard reset", "source lost",
        "cancelled", "5V release failed", "offers changed", "PD active: use QC port",
        "revision cannot be forced", "select at least one test", "physical cable limit", "unsupported PDO layout",
        "charger stayed in PD", "rebooted during request", "rebooted during handover", "EPR entry refused",
        "no contract", "source shut off (needs replug)", "no PD after re-attach", "VBUS cut, source recovered",
        "blocked by PD", "no QC3+ response", "rebooted 3x", "needs external power", "PD gave up before START",
        "Class A only (no 20 V)", "not unlocked", "20 V via QC3 only", "PD only (output off)", "capped below target",
        "withdrawn by source", "wrong voltage on 5V contract", "needs load", "floored above target", "step resolution",
        "HID-cable loop: 5V lock", "advertised", "light run: not asked", "port cuts without load",
        "output folds back", "Xiaomi chain", "transition check", "D+/D- open: flip or data cable",   // flipping fixes a one-sided plug, a data cable fixes a charge-only one; 30 = the toast pill's cells
        "VID not OPPO/OnePlus/vivo", "no VBUS with OPPO cable", "output dips",
        "VBUS lost, no handshake", "no QC2 level", "floor above QC3 min",
        "floor above SCP min", "max current failed"
>;
    static_assert(std::size(names) == unsigned(Reason::MaxRefused) + 1);
    return names[static_cast<unsigned>(r)];
}
const char* refusal_words(Reason r) {
    switch (r) {
    case Reason::Release: return K2_P("VBUS not safe 5V");
    case Reason::ShutOff: return K2_P("Source shut off. Replug");
    case Reason::WrongVoltage: return K2_P("wrong V on 5V contract");
    default: return name(r);
    }
}
size_t refusal_footer_text(Reason r, int vbus_mv, std::span<char> out) {
    if (r == Reason::WrongVoltage && vbus_mv >= 0 && out.size() > 1) {
        // The 27-cell footer line: "VBUS 8.5 V on a 5V contract" (8470 mV reads 8.5 V). The log line carries the full
        // "(shared bus)" phrase, so screen and log name the same case.
        const int tenths = (vbus_mv + 50) / 100;
        return fmt::format(out, K2_P("VBUS %d.%d V on a 5V contract"), tenths / 10, tenths % 10);
    }
    return fmt::format(out, "%s", refusal_words(r));
}
void Runner::note_preflight_refusal(Reason r, int vbus_mv, const char* detail) {
    if (busy()) return;   // only a refusal outside a run is recorded (the run id stays where it was)
    reason_ = r;
    refusal_mv_ = vbus_mv >= 0 ? uint16_t(std::min(vbus_mv, 65535)) : 0;
    if (r == Reason::WrongVoltage && vbus_mv >= 0) {
        // A live PDO 1 contract held outside vSafe5V (pattern shared-bus-split): name the measured level, so the
        // log and ct_start.py say why the run id stayed 0 - "VBUS 8.5 V on a 5 V contract (shared bus)".
        const int tenths = (vbus_mv + 50) / 100;   // 8470 mV reads 8.5 V
        K2LOG("[TEST] preflight refused: VBUS %d.%d V on a 5 V contract (shared bus)\n", tenths / 10, tenths % 10);
    } else if (r == Reason::Busy && detail && detail[0]) {
        // "tool busy" alone does not say which tool holds the line: the UI's busy_reason text does ("PD hold:
        // release it", "Test running. Stop it", ...), so the refusal line names it for ct_start.py.
        K2LOG("[TEST] preflight refused: tool busy: %s (%d mV)\n", detail, vbus_mv);
    } else if (r == Reason::Inline && detail && detail[0]) {
        // "load attached" at 0 mA says nothing: the latch's cause does (pd::inline_cause_name: load or sink request).
        K2LOG("[TEST] preflight refused: load attached, latched by %s (%d mV)\n", detail, vbus_mv);
    } else {
        K2LOG("[TEST] preflight refused: %s (%d mV)\n", refusal_words(r), vbus_mv);
    }
}
const char* name(State s) {
    static constexpr auto names = strpack::texts<"Setup", "Verify 5V", "Negotiating", "Hold", "Return to 5V", "Complete", "Stopped", "UNSAFE: unplug source", "Detach charger", "Initializing...", "SVOOC ceiling">;
    return names[static_cast<unsigned>(s)];
}
[[gnu::noinline]] const char* name(Unit u) {   // a unit below PdLow is its group (one name table)
    static_assert(unsigned(Unit::PdLow) == unsigned(Group::Count) && unsigned(Unit::PdLow) + 1 == unsigned(Unit::Count));
    return u == Unit::PdLow ? K2_P("PD low") : name(static_cast<Group>(u));
}
const char* name(Mode m) { return m == Mode::Pd ? "PD" : K2_P("legacy"); }
// The EPR 50 V cable class's VBUS guard: the spec's own ceiling for a 48 V level (1.05 x 48 + 0.5 V).
static constexpr int kEprCableGuardMv = 50900;
static_assert(kEprCableGuardMv == int(pd::spec::over_spec_mv(48000)));
namespace {
constexpr unsigned kScpSweepMa = 3000, kScpSweepFloorMv = 4500;   // the SCP deep sweep's current and floor (plan_scp_sweep)
// The low edge of a programmable range (below 5 V): some sources stop regulating there and latch their output off until
// the mains is replugged (pattern latch-off-low-pps, Lenovo C135). Those rows are the PdLow unit and run last.
bool low_programmable(const Step& s) {
    return s.group == Group::Pd && s.mv && s.mv < 5000 &&
        (s.algorithm == Algorithm::Pps || s.algorithm == Algorithm::SprAvs || s.algorithm == Algorithm::EprAvs);
}
}
Unit unit_of(const Step& s) {
    return s.group >= Group::Count ? Unit::Count : s.group != Group::Pd ? static_cast<Unit>(s.group) :
        low_programmable(s) ? Unit::PdLow : Unit::Pd;
}
unsigned scp_sweep_points(ctsweep::Depth d, unsigned cap_mv) {
    const auto r = ctsweep::point_range(kScpSweepFloorMv, unsigned(accp::kScpMaxMv), cap_mv);
    return r.empty() ? 0u : ctsweep::plan_points(ctsweep::make_plan(d, ctsweep::Kind::Scp, r, r.hi));
}
SweepSpan sweep_span(const Step& s) {
    if (is_fc_sweep(s)) return {s.pdo & 0xFFFFu, s.pdo >> 16};
    const auto p = pd::decode_pdo(s.pdo);
    return {p.min_mv, p.max_mv};
}
ctsweep::PointRange sweep_range(const Step& s, unsigned cap_mv) {
    const auto sp = sweep_span(s);
    if (is_fc_sweep(s)) return sp.hi ? ctsweep::point_range(sp.lo, sp.hi, cap_mv) : ctsweep::PointRange{1, 0};   // one row, no 5 V split
    return ctsweep::part_range(ctsweep::point_range(sp.lo, sp.hi, cap_mv), sweep_low(s));
}
ctsweep::Kind sweep_kind(const Step& s) {
    return is_scp_sweep(s) ? ctsweep::Kind::Scp : is_qc3_sweep(s) ? ctsweep::Kind::Qc3 : is_ufcs_sweep(s) ? ctsweep::Kind::Ufcs :
           s.algorithm == Algorithm::Pps ? ctsweep::Kind::Pps : ctsweep::Kind::Avs;
}
ctsweep::Plan sweep_plan(const Step& s, unsigned cap_mv, ctsweep::Depth d) {
    const auto kind = sweep_kind(s);
    return ctsweep::make_plan(d, kind, sweep_range(s, cap_mv), std::min<unsigned>(sweep_span(s).hi, cap_mv));
}
Verdict unit_outcome(std::span<const Step> steps, Unit u) {
    bool pass = false, fail = false;
    for (const auto& s : steps) {
        if (unit_of(s) != u) continue;
        if (s.verdict == Verdict::Pending || s.verdict == Verdict::Running) return Verdict::Pending;
        pass |= s.verdict == Verdict::Pass; fail |= s.verdict == Verdict::Fail;
    }
    return fail ? Verdict::Fail : pass ? Verdict::Pass : Verdict::Skip;
}
namespace {
// The K2-side EPR details, two wordings each: the log, the remote and the web keep the long form; explanation() feeds the Detail page's
// Reason row (16 cells of font 16, else 21 of font 12) and the Steps note, so it takes the short one (the verdict band names the item).
struct TwoTexts { const char *full, *brief; };
constexpr TwoTexts kEprTexts[] = {   // kDetailMonitor36..kDetailEprWithheld, then kDetailNoChain..kDetailSourceReset
    {K2_P("EPR: above K2's 36V monitor"), K2_P("over K2's 36V monitor")},
    {K2_P("EPR: above K2's 48V monitor"), K2_P("over K2's 48V monitor")},
    {K2_P("EPR: above the K2's monitor"), K2_P("over the K2's monitor")},
    {K2_P("EPR offered: needs EPR cable"), K2_P("offered, needs cable")},
    {K2_P("EPR list withheld: cable-gated"), K2_P("withheld: cable gate")},
    {K2_P("not unlocked (no OEM chain)"), K2_P("locked: no OEM chain")},
    {K2_P("not unlocked (chain unfinished)"), K2_P("locked: chain stopped")},
    {K2_P("not unlocked (3 A cable)"), K2_P("locked: 3A cable")},
    {K2_P("not unlocked (vendor not accepted)"), K2_P("vendor not accepted")},
    {K2_P("not unlocked (source reset)"), K2_P("locked: source reset")},
};
static_assert(kDetailEprWithheld == kDetailMonitor36 + 4 && kDetailSourceReset == kDetailNoChain + 4 && std::size(kEprTexts) == 10);
// The source's Enter_Failed data, refused outright or over a listed level, is Diag's decoder (one string set, it already fits); other = no text.
const char* epr_text(uint8_t d, bool brief, const char* other) {
    if (d >= kDetailEprFail && d <= kDetailEprFail + 7) return pd::epr_fail_name(uint8_t(d - kDetailEprFail));
    if (d >= kDetailEprOfferedRefused && d <= kDetailEprOfferedRefused + 5) return pd::epr_fail_name(uint8_t(d - kDetailEprOfferedRefused));
    if (d < kDetailMonitor36 || d > kDetailSourceReset) return other;
    const auto& t = kEprTexts[d >= kDetailNoChain ? d - kDetailNoChain + 5 : d - kDetailMonitor36];
    return brief ? t.brief : t.full;
}
// explanation()'s own words for a reason that needs nothing else from the row; the others read name(Reason). The Detail value column is 16 cells.
struct ReasonText { Reason reason; const char* text; };
constexpr ReasonText kBrief[] = {
    {Reason::PdActive, K2_P("PD on: use QC port")},
    {Reason::RevisionUntestable, K2_P("can't force revision")},
    {Reason::EmptySelection, K2_P("no test selected")},
    {Reason::UnsupportedOffer, K2_P("unknown PDO layout")},
    {Reason::RebootRequest, K2_P("reboot in request")},
    {Reason::RebootHandover, K2_P("reboot in handover")},
    {Reason::ShutOff, K2_P("source off: replug")},
    {Reason::CutRecovered, K2_P("VBUS cut, recovered")},
    {Reason::PdGaveUp, K2_P("PD gone before START")},
    {Reason::ClassAOnly, K2_P("Class A: no 20V")},
    {Reason::WrongVoltage, K2_P("wrong V, 5V contract")},
    {Reason::Loop, K2_P("HID loop: 5V lock")},
    {Reason::PortCuts, K2_P("port cuts at no load")},
    {Reason::CutNoReply, K2_P("VBUS lost, no reply")},
    {Reason::CableLimit, K2_P("cable limit")},        // a mode over the cable's current (a Xiaomi 6 A mode)
    {Reason::LinesOpen, kLinesOpenCell},
    {Reason::Capped, K2_P("output capped")},
    {Reason::Floored, K2_P("output floored")},        // the reached floor is the row's measured_mv
    {Reason::Folded, K2_P("folds back")},             // the fold note itself ("folds to 19.4V above 19.9V") is the row's note line
    {Reason::Dips, K2_P("dips")},                     // the note: "dips to 12.3V at 13.04V"
    {Reason::NoContract, K2_P("EPR: no PD contract")},
};
}  // namespace
const char* epr_detail_name(uint8_t d) { return epr_text(d, false, nullptr); }
const char* handover_warning(HandoverOutcome o) {
    return o == HandoverOutcome::Fault ? K2_P("Handover fault") : o == HandoverOutcome::Reboot ? K2_P("Rebooted in the handover")
         : o == HandoverOutcome::Dark ? K2_P("Charger dark: unplug 3min") : nullptr;
}
static unsigned over_spec_limit_mv(const Step& s) {
    const bool vooc_family = s.group >= Group::Vooc && s.group <= Group::SuperVooc65;
    return !s.mv || vooc_family ? 0u : pd::spec::over_spec_mv(s.mv, (bit(s.algorithm) & kPpsAlgorithms) != 0);   // 0: the row asks no level
}
bool over_spec(const Step& s) {
    const unsigned limit = over_spec_limit_mv(s);
    return s.verdict == Verdict::Fail && s.reason == Reason::Voltage && limit && s.measured_mv > limit;
}
const char* explanation(const Step& s) {
    if (over_spec(s)) return K2_P("over spec");   // the measured voltage is the row's value column

    if (s.reason == Reason::RevisionUntestable) {
        if (s.algorithm == Algorithm::Pd30Revision) return K2_P("no own PD3.0 test");
        if (s.algorithm == Algorithm::Pd31Revision) return K2_P("no own PD3.1 test");
        if (s.algorithm == Algorithm::Pd32Revision) return K2_P("no own PD3.2 test");
    }
    const bool epr_row = is_epr(s.algorithm);
    // Every EPR skip names its cause (results page, card): the row's `detail` says which monitor ceiling (OverCap) or which
    // Enter_Failed data the source sent (EprRefused), see kDetailEprFail.
    if (epr_row && s.reason == Reason::OverCap) return epr_text(s.detail, true, K2_P("over the K2's monitor"));
    if (s.reason == Reason::NoOffer && s.pos) return K2_P("no current at target");
    if (epr_row && s.reason == Reason::CableLimit)
        return epr_text(s.detail >= kDetailEprOffered ? s.detail : 0, true, K2_P("EPR: cable not 50V 5A"));
    if (epr_row && s.reason == Reason::NoOffer) return K2_P("EPR: not offered");
    if (s.reason == Reason::EprRefused) return epr_text(s.detail, true, K2_P("EPR: entry refused"));
    if (s.reason == Reason::StepResolution) return s.detail ? K2_P("step resolution") : K2_P("steps ignored");
    if (s.reason == Reason::ProgCheck && s.detail) return progcheck::flag_text(s.detail);   // the first finding; caution_text counts the rest
    if (s.reason == Reason::NotUnlocked) return epr_text(s.detail, true, name(s.reason));
    if (s.reason == Reason::MiChain) {   // the 16-cell value column; the Xiaomi detail page spells the step out (mi_unlock::chain_text)
        switch (mi_unlock::chain_of(s.detail)) {
        case mi_unlock::Chain::NoSvid: return K2_P("no 0x2717 SVID");
        case mi_unlock::Chain::NoAnswer: return K2_P("chain: no answer");
        case mi_unlock::Chain::Stalled: return K2_P("chain stalled");
        case mi_unlock::Chain::Verified: return K2_P("chain verified");
        case mi_unlock::Chain::Finished: return K2_P("chain done 020A");
        case mi_unlock::Chain::None: break;
        }
        return name(s.reason);
    }
    if (s.reason == Reason::NoOffer && s.algorithm == Algorithm::SprAvs) return K2_P("SPR AVS not offered");
    if (s.reason == Reason::NoOffer && s.algorithm == Algorithm::Pps) return K2_P("PPS not advertised");
    if (s.reason == Reason::UnsupportedOffer && s.avs)
        return s.pos < 8 ? K2_P("EPR AVS in SPR slot") : K2_P("SPR APDO in EPR slot");
    for (const auto& b : kBrief) if (b.reason == s.reason) return b.text;
    return name(s.reason);
}
const char* reason_words(const Step& s) {
    if (s.reason != Reason::Request) return explanation(s);
    // A legacy sweep row keeps its marker in detail (finish()), not the engine's fail: "?" in the [TEST] line and the Steps page.
    if (s.group != Group::Pd) return s.detail == kDetailSweep ? name(Reason::Request) : fc::name(static_cast<fc::Fail>(s.detail));
    if (s.detail >= 128) {   // the short forms of two long refusal names
        const auto e = static_cast<pd::Err>(s.detail - 128);
        return e == pd::Err::NoCaps ? K2_P("no source caps") : e == pd::Err::BadChoice ? K2_P("PDO has no current") : pd::err_name(e);
    }
    return pd::result_name(static_cast<pd::SinkResult>(s.detail));
}
size_t caution_text(const Step& s, std::span<char> out) {
    if (out.empty()) return 0;
    report_card::detail::Out o{out.data(), out.size()};
    out[0] = 0;   // the empty text when nothing below applies
    if (s.reason == Reason::StepResolution) {
        if (!s.detail) o.str(K2_P("steps ignored"));
        else {
            o.str(K2_P("steps "));
            o.u(s.detail >= 50 ? (s.detail + 5u) / 10u * 10u : s.detail);
            o.str(K2_P("mV, not "));
            o.u(walk_step_mv(s.algorithm));
            o.str("mV");
        }
    } else if (s.reason == Reason::QcFloor) {   // "floor 5.0V, min 3.6V" (QC3's own min): the row's lo is the floor (rebased to it)
        o.str(K2_P("floor "));
        o.u(s.mv / 1000u); o.ch('.'); o.u(s.mv / 100u % 10u);
        o.str(K2_P("V, min 3.6V"));
    } else if (s.reason == Reason::ScpFloor) {   // "floor 4.0V, min 3.4V": the range word's lo is the floor, mv the listed min (user 2026-12-17, c)
        const unsigned lo = s.pdo & 0xFFFFu;
        o.str(K2_P("floor "));
        o.u(lo / 1000u); o.ch('.'); o.u(lo / 100u % 10u);
        o.str(K2_P("V, min "));
        o.u(s.mv / 1000u); o.ch('.'); o.u(s.mv / 100u % 10u);
        o.ch('V');
    } else if (s.reason == Reason::Capped && s.verdict == Verdict::Pass) {   // "top 13.6V, max 20V": a QC3 sweep below its top
        const unsigned dv = (s.measured_mv + 50u) / 100u;
        o.str(K2_P("top "));
        o.u(dv / 10u); o.ch('.'); o.u(dv % 10u);
        o.str(K2_P("V, max "));
        o.u((s.pdo >> 16) > 12000u ? 20u : 12u);   // QC3 Class B / Class A
        o.ch('V');
    } else if (s.reason == Reason::MaxRefused) {   // "3A failed, 1A ok": the current first asked is in detail, 50 mA units
        const unsigned ma = s.detail * 50u, frac = ma % 1000u;
        o.u(ma / 1000u);
        if (frac) { o.ch('.'); o.u(frac / 100u); if (frac % 100u) o.u(frac % 100u / 10u); }
        o.str(K2_P("A failed, 1A ok"));
    } else if (s.reason == Reason::ProgCheck && s.detail) {
        o.str(progcheck::flag_text(s.detail));
        const unsigned more = unsigned(std::popcount(unsigned(s.detail))) - 1;
        if (more) { o.str(" +"); o.ch(char('0' + more)); }
    }
    return o.n;
}
const char* name(HuntCause c) {
    switch (c) {
    case HuntCause::None: return "none";
    case HuntCause::NoChain: return K2_P("no-chain");
    case HuntCause::ChainStalled: return K2_P("chain-stalled");
    case HuntCause::InsideChain: return K2_P("inside-chain");
    case HuntCause::RequestHeld: return K2_P("request-held");
    case HuntCause::FixedPdo: return K2_P("fixed-pdo");
    case HuntCause::CableCap: return K2_P("cable-cap");
    case HuntCause::ApdoStale: return K2_P("apdo-stale");
    case HuntCause::CableCapped5A: return K2_P("capped-5a");
    case HuntCause::RefusedDespiteOffer: return K2_P("refused-offer");
    case HuntCause::Unexplained: return K2_P("unexplained");
    case HuntCause::Count: break;
    }
    return "?";
}
namespace {
constexpr uint32_t kHoldMs = 1000;
constexpr uint32_t kHoldFloorMs = progcheck::kStableMs + progcheck::kPostMs + 100;   // below it the transition capture would outlive the hold (PD rows only)
constexpr uint32_t kHoldKnobMinMs = 300;   // the lab knob's own floor: a Legacy row judges after one stable band (or sooner, legacy_proven)
constexpr uint32_t kTuneMaxMs = 60000;
constexpr uint32_t kChainMaxLevel = 2;
constexpr std::array<uint32_t, size_t(LegacyKnob::Count)> kTuneDefault = {0, kLegacySteadyMs, kLegacyFirstWaitMs, kLegacyGapMs, kLegacyHoldMs, 2, 1, 1};
static_assert(kHoldFloorMs == kHoldMs, "a PD row's hold is its capture floor whatever the knob says");
std::array<uint32_t, size_t(LegacyKnob::Count)> g_tune = kTuneDefault;
uint32_t quiet_ms() { return g_tune[size_t(LegacyKnob::QuietMs)]; }
// The wait `want` ms after the Baseline's own 500 ms settle (stable_ms_ / pre_ms_ count the Baseline); a shorter want pulls the start back.
void baseline_wait(uint32_t want, uint32_t now, uint32_t& pre_ms, uint32_t& stable_ms) {
    pre_ms = want > 500 ? want - 500 : 0;
    stable_ms = want < 500 ? now - (500 - want) : now;
}
// The walk's move in the detail byte, nudged 1 mV off the two row markers (kDetailStepWalk, kDetailSweep) so a finished row never reads as a sweep.
constexpr uint8_t step_walk_detail(int mv) {
    const int v = std::clamp(mv, 0, 255);
    return uint8_t(v == kDetailStepWalk ? v - 1 : v == kDetailSweep ? v + 1 : v);
}
// The transition capture (Env::prog_begin) is triggered where the hold starts, kStableMs after the band's stable start, and freezes its
// post window later; the hold ends kHoldMs after that stable start, with one 50 ms tick of slack at each end (hold_ms() is the one tick).
static_assert(progcheck::kStableMs + progcheck::kPostMs + 100 <= kHoldMs, "the capture freezes before the hold ends");
static_assert(kPdFlatMs * 1000 >= 2 * pdspec::kTailUs, "a row closed on its evidence has the final level's tail in the capture already");
}  // namespace
uint32_t legacy_tune(LegacyKnob k) { return k < LegacyKnob::Count ? g_tune[size_t(k)] : 0; }
bool legacy_tune_set(uint8_t knob, uint32_t value) {
    if (knob >= size_t(LegacyKnob::Count) || value > (knob == uint8_t(LegacyKnob::Chain) ? kChainMaxLevel : knob >= uint8_t(LegacyKnob::AccpExit) ? 1u : kTuneMaxMs)) return false;
    if (knob == uint8_t(LegacyKnob::HoldMs) && value < kHoldKnobMinMs) return false;
    g_tune[knob] = value;
    if (knob == uint8_t(LegacyKnob::AccpExit)) fc::accp_exit_set(uint8_t(value));
    return true;
}
void legacy_tune_reset() { g_tune = kTuneDefault; fc::accp_exit_set(1); }
bool legacy_guard_override() { return quiet_ms() < link::kCapsStaleMs; }
namespace {
// "A Hard Reset happened on the link", whoever sent it: the sink counts the ones the K2 sent (hard_resets) and the ones the source
// sent (source_hard_resets) apart, and the runner only ever compares this sum with a value it took from the same sum.
uint32_t link_resets(const pd::SinkStatus& s) { return s.hard_resets + s.source_hard_resets; }

fc::Proto proto(Group g) {
    switch (g) {
    case Group::Qc2: return fc::Proto::Qc2;
    case Group::Qc3: return fc::Proto::Qc3;
    case Group::Qc3Plus: return fc::Proto::Qc3Plus;
    case Group::Afc: return fc::Proto::Afc;
    case Group::Fcp: return fc::Proto::Fcp;
    case Group::Scp: return fc::Proto::Scp;
    case Group::Vooc: return fc::Proto::Vooc;
    case Group::SuperVooc: return fc::Proto::SuperVooc;
    case Group::SuperVooc65: return fc::Proto::SuperVooc65;
    case Group::Ufcs: return fc::Proto::Ufcs;
    case Group::Vivo: return fc::Proto::Vivo;
    default: return fc::Proto::Count;
    }
}
[[gnu::noinline]] bool safe5(int mv) { return pd::is_vsafe5(mv); }
// A cable nobody read is taken as 20 V / 3 A, except while the source has us in EPR mode: it only accepts EPR_Mode Enter after it
// has checked the cable itself (Enter_Failed data 1 otherwise), so that contract proves a 50 V / 5 A cable.
bool epr_proven(const Input& in) { return !in.cable_observed && (in.pd.epr_mode || in.epr_proof); }
uint16_t cable_mv(const Input& in) { return epr_proven(in) ? 50000 : std::min<unsigned>(in.cable_mv, in.cable_observed ? 50000 : 20000); }
constexpr unsigned kScpLowMa = 2250;   // Huawei SCP 10 V 2.25 A (22.5 W)
constexpr unsigned kUfcs60wMa = 3000;   // UFCS 20 V row: 20 V 3 A = 60 W
constexpr int kUfcsLevelMa = 1000;      // the levels planned from Output_Capabilities ask 1 A (or the mode's smallest current)
uint16_t cable_ma(const Input& in) { return epr_proven(in) ? 5000 : std::min<unsigned>(in.cable_ma, in.cable_observed ? 5000 : 3000); }
// PDO1 of the SPR list carries "EPR Mode Capable" (bit 23): the source offers EPR PDOs only after EPR_Mode entry.
}  // namespace
uint16_t caps_fingerprint(const pd::SourceCaps& c) {
    uint32_t h = 2166136261u;
    for (size_t n = 0; c.valid && n < c.num_pdos && n < c.pdos.size(); ++n)
        for (unsigned b = 0; b < 32; b += 8) h = (h ^ ((c.pdos[n].raw >> b) & 0xFFu)) * 16777619u;
    return uint16_t(h ^ (h >> 16));
}
unsigned caps_top_ma(const pd::SourceCaps& c) {
    unsigned top = 0;
    for (size_t n = 0; c.valid && n < c.num_pdos && n < c.pdos.size(); ++n) top = std::max<unsigned>(top, c.pdos[n].max_ma);
    return top;
}
bool cable_cell_flagged(const CableReads& r, unsigned id, unsigned pdp_w) {
    if (id >= kCableIds || r[id].st != CableSkip::Ran) return false;
    if (CableId(id) == CableId::Cable5AEpr) return pdp_w > kCablePdpW && unsigned(r[id].top_50ma) * 50u <= kCable3AMa;
    return unsigned(r[id].top_50ma) * 50u > kCable3AMa || r[id].epr;
}
uint8_t cable_flags(const CableReads& r, unsigned pdp_w) {
    uint8_t f = 0;
    for (unsigned id = 0; id < kCableIds; ++id)
        if (cable_cell_flagged(r, id, pdp_w)) f |= CableId(id) == CableId::Cable5AEpr ? CableNo5A : CableOver3A;
    return f;
}
namespace {
bool epr_capable_caps(const pd::SourceCaps& c) {
    return c.valid && c.num_pdos && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw & (1u << 23));
}
// EPR rows need a 50 V / 5 A cable: one that was read as such, or one the source accepted EPR entry over (epr_proven).
bool epr_cable(const Input& in) { return (in.cable_observed || epr_proven(in)) && cable_mv(in) == 50000 && cable_ma(in) == 5000; }
// The cable limit a full-current or Xiaomi mode row is judged against (rule of e3cffbe3). Nothing physical read (and no EPR proof): a
// spoofed identity is the cable the source saw, so its VDO limits count; only a cable nobody presented falls back to 20 V / 3 A.
bool spoof_cable(const Input& in) { return !in.cable_observed && !epr_proven(in) && in.spoof_on && in.spoof_ma != 0; }
uint16_t used_cable_mv(const Input& in) { return spoof_cable(in) ? std::min<uint16_t>(in.spoof_mv ? in.spoof_mv : 20000, 50000) : cable_mv(in); }
uint16_t used_cable_ma(const Input& in) { return spoof_cable(in) ? std::min<uint16_t>(in.spoof_ma, 5000) : cable_ma(in); }
// What the cable is vouched for above 5 A (0 = nothing): a cable VDO tops out at 5 A, so only a read cable that says more, or the
// spoofed identity the run presents, lets a row ask beyond it (a PPS APDO of 6.25 A, e.g. Motorola TurboPower).
uint16_t over5_cable_ma(const Input& in) {
    return spoof_cable(in) ? std::max(in.spoof_ma, in.spoof_over5_ma) : in.cable_observed ? std::max(in.cable_ma, in.cable_over5_ma) : uint16_t(0);
}
// A fixed offer behind a cable identity that opens more than its VDO says (the Lenovo ones, ctcable::kLenovoOpens).
uint16_t fixed_ma(const Input& in) {
    return spoof_cable(in) ? in.spoof_fixed_ma : in.cable_observed ? in.cable_fixed_ma : uint16_t(0);
}
bool fixed_row(uint32_t pdo) { return pd::decode_pdo(pdo).type == pd::PdoType::Fixed; }
uint16_t row_cable_ma(const Input& in, const pd::Pdo& p) {
    return p.type == pd::PdoType::Fixed ? std::max(used_cable_ma(in), fixed_ma(in)) : used_cable_ma(in);
}
// A cable that was read and is not 50 V / 5 A: no EPR entry is attempted. An unread cable does not block the attempt (the START
// skips the SOP' scan while a source's Rp is on the line), the source's own cable check answers it.
bool epr_cable_unfit(const Input& in) { return in.cable_observed && !epr_cable(in); }
// A planned PD row asks the offer's maximum: when a re-announce changes the word after the plan (the Xiaomi 0x2717 chain lifts PPS
// 5-11 V 3 A to 5 A; a shared port re-splits its budget), its current is taken again from the word in hand. The above-5 A row, the
// Xiaomi mode rows, the step walk, the sweeps and a row fallen back to 1 A (detail set) keep their own current.
bool follows_offer(const Step& s) { return s.group == Group::Pd && !s.hunt && s.detail == 0 && s.ma && (s.ma <= 5000 || fixed_row(s.pdo)); }
// A row the source Rejects, or resets on, is worth one more ask at kFallbackRowMa. While it runs, the current first asked rides
// in detail (50 mA units); fell_back() reads it back.
bool asks_maximum(const Step& s) { return s.group == Group::Pd && !s.hunt && s.detail == 0 && s.ma > kFallbackRowMa; }
uint8_t fell_back(const Step& s) {   // kDetailStepWalk/kDetailSweep (160/161) belong to PPS rows only, never fixed 8.00/8.05 A
    if (s.group != Group::Pd || s.hunt || s.ma != kFallbackRowMa || s.detail <= kFallbackRowMa / 50) return 0;
    if ((kPpsAlgorithms & bit(s.algorithm)) && (s.detail == kDetailStepWalk || s.detail == kDetailSweep)) return 0;
    return s.detail;
}
// Place row `s` at slot `at` with offer word `raw`; a row's current follows the word (and the cable, row_cable_ma).
void take_offer(Step& s, int at, uint32_t raw, const Input& in) {
    if (follows_offer(s) && s.pdo != raw) {
        const pd::Pdo p = pd::decode_pdo(raw);
        s.ma = static_cast<uint16_t>(std::min<unsigned>(pd::current_limit_ma(p, s.mv), row_cable_ma(in, p)) / 50 * 50);
    }
    s.pos = static_cast<uint8_t>(at + 1); s.pdo = raw;
}
// FNV-1a over the list (valid, count, raw PDO words): tells "the same offer list" from a list that grew or changed.
uint32_t caps_sig(const pd::SourceCaps& c);
// The attach and its list as they are: a new session, a reset of either side or another list changes it.
static uint32_t attach_key(const Input& in, const pd::SourceCaps& c) { return caps_sig(c) + (in.session + link_resets(in.pd)) * 1000003u; }
uint32_t caps_sig(const pd::SourceCaps& c) {
    uint32_t h = 2166136261u;
    const auto mix = [&h](uint32_t v) { for (unsigned n = 0; n < 4; ++n) { h ^= (v >> (8 * n)) & 0xFF; h *= 16777619u; } };
    mix(c.valid); mix(c.num_pdos);
    for (size_t n = 0; c.valid && n < std::min<size_t>(c.num_pdos, c.pdos.size()); ++n) mix(c.pdos[n].raw);
    return h;
}
// Where the list in hand offers what a planned row asked for: the row's own slot first, then any slot on the same side of the
// SPR / EPR boundary, preferring the row's own offer (same word, or same type and voltage range) over a different one that
// merely carries it (a source that announces again after the cable discovery can insert an APDO ahead of the one we planned,
// so a row whose offer only moved slot is re-queued, not withdrawn). -1 when nothing offers it any more.
// What "offers it" means per row kind (review 2026-11-09):
//  - a FIXED row is offered while its voltage is still offered, at ANY current: a source that drops 15 V 3 A -> 15 V 1.5 A
//    keeps the row, which then runs at the new, lower current word (the card notes the reduced current); only a voltage
//    that is no longer offered withdraws it;
//  - a programmable (PPS / AVS) row is offered when the type matches, the row's target voltage is inside the new range
//    and its current fits the new limit (now.max_ma >= s.ma).
int find_offer(const pd::SourceCaps& caps, const Step& s) {
    if (!caps.valid || !s.pos || !s.pdo) return -1;
    const size_t n = std::min<size_t>(caps.num_pdos, caps.pdos.size());
    const pd::Pdo planned = pd::decode_pdo(s.pdo);
    // Tier 1: the same offer - the raw word equal, or the same type and voltage range (a fixed PDO's min == max == its
    // voltage, so for fixed this already is "the same voltage at any current"; for programmable the word's own current
    // limit must not have dropped, like the old pdo_covers).
    const auto same = [&](size_t i) {
        const pd::Pdo& now = caps.pdos[i];
        if (now.raw == s.pdo) return true;
        if (now.type != planned.type || planned.type == pd::PdoType::Unknown) return false;
        if (now.min_mv != planned.min_mv || now.max_mv != planned.max_mv) return false;
        return planned.type == pd::PdoType::Fixed || now.max_ma >= planned.max_ma;
    };
    // Tier 2: a different offer that still carries the row - a fixed row: the same voltage at any current; a programmable
    // row: the type matches, the target is inside the new range and the current fits the new limit.
    const auto covers = [&](size_t i) {
        const pd::Pdo& now = caps.pdos[i];
        if (planned.type == pd::PdoType::Fixed) return now.type == pd::PdoType::Fixed && now.max_mv == planned.max_mv;
        if (planned.type == pd::PdoType::Variable || planned.type == pd::PdoType::Battery)
            return now.type == planned.type && now.min_mv == planned.min_mv && now.max_mv == planned.max_mv;
        if (planned.type == pd::PdoType::Pps || planned.type == pd::PdoType::Avs)
            // A row that follows the offer survives a lowered current (take_offer lowers it), as long as 1 A still fits.
            return now.type == planned.type && s.mv >= now.min_mv && s.mv <= now.max_mv &&
                   now.max_ma >= (follows_offer(s) ? std::min<unsigned>(s.ma, kFallbackRowMa) : unsigned(s.ma));
        return false;
    };
    const bool epr = s.pos >= 8;
    const size_t lo = epr ? 7 : 0, hi = epr ? n : std::min<size_t>(n, 7);
    if (s.pos <= n && same(s.pos - 1u)) return s.pos - 1;   // the row's own slot, its own offer
    for (size_t i = lo; i < hi; ++i) if (same(i)) return static_cast<int>(i);   // the same offer moved to another slot
    if (s.pos <= n && covers(s.pos - 1u)) return s.pos - 1;
    for (size_t i = lo; i < hi; ++i) if (covers(i)) return static_cast<int>(i);
    return -1;
}
uint16_t cable_limit_mv(const Input& in, Algorithm algorithm) {
    const auto limit = cable_mv(in);
    // SPR PPS permits a 21 V request without promoting the physical cable to EPR.
    return algorithm == Algorithm::Pps && limit == 20000 ? 21000 : limit;
}
uint16_t measured_cable_limit_mv(const Input& in, Algorithm algorithm) {
    const auto limit = cable_limit_mv(in, algorithm);
    // The 20 V SPR cable class permits the 5% VBUS tolerance on a 20 V target, and on the 21 V PPS ceiling (22.05 V). The 50 V EPR
    // class permits it on the 48 V level up to the spec's own ceiling (1.05 x 48 + 0.5 = 50.9 V): without it the cable guard (50.0 V) would
    // trip on a source that is still in spec, before the over-spec finding (50.9 V) and the 55 V abort could be reached.
    return limit == 20000 ? 21000 : limit == 21000 ? 22050 : limit == 50000 ? kEprCableGuardMv : limit;
}
[[gnu::noinline]] Reason limit_reason(unsigned mv, const Input& in, Algorithm algorithm) {
    return !pd::fits_monitor(mv, in.cap_mv) ? Reason::OverCap : mv > cable_limit_mv(in, algorithm) ? Reason::CableLimit : Reason::None;
}
Reason refusal(const Options& o, const Input& in, bool busy, bool confirmed) {
    return busy || in.busy ? Reason::Busy : !(o.selected & kAllAlgorithms) ? Reason::EmptySelection :
        in.loop_lock ? Reason::Loop : !confirmed ? Reason::NeedConfirm : in.fake ? Reason::Fake : in.inline_load ? Reason::Inline :
        in.vbus_mv < 0 || in.cap_mv < 5000 ? Reason::NoMonitor : cable_mv(in) < 5000 ? Reason::CableLimit :
        in.vbus_mv < 1000 ? Reason::NoSource : Reason::None;
}
}  // namespace
// QC2: an unloaded charger reads 2-3 % high, -2 % / +3 % (a 5 V level: the vSafe5V window, a 5 V charger reads 5.1 V). QC3 / QC3+:
// the loop aims below the level and an overshoot is the risk, -300 / +150 mV. VOOC rows ask for nothing: the adapter raises VBUS
// itself, anywhere from 5 V up to the 12 V it is released at. PPS / AVS: +-5 % (100 mV at least); asked DOWN, an unloaded source
// cannot sink, so the ceiling is the wide unloaded one. A legacy row (AFC, FCP, SCP, UFCS, vivo; pattern legacy-row-wide-band):
// +-5 %, 150 mV at least, and below the level its rail starts from (prev_mv) the same unloaded ceiling.
PassBand pass_band(const Step& s, int from_mv, int prev_mv) {
    const int t = int(s.mv);
    const PassBand safe{pd::kVSafe5MinMv, pd::kVSafe5MaxMv};
    if (s.group == Group::Qc2) return t == 5000 ? safe : PassBand{t - 2 * t / 100, t + 3 * t / 100};
    if (s.group == Group::Qc3 || s.group == Group::Qc3Plus) return t == 5000 ? safe : PassBand{t - qc::kBandBelowMv, t + qc::kBandAboveMv};
    if (s.group == Group::Vooc || s.group == Group::SuperVooc || s.group == Group::SuperVooc65) return {4250, 12100, false};
    if (t == 5000 && (s.algorithm == Algorithm::Pd2Fixed || s.algorithm == Algorithm::Pd3Fixed)) return safe;
    if (s.algorithm == Algorithm::Pps || s.algorithm == Algorithm::SprAvs || s.algorithm == Algorithm::EprAvs) {
        const int margin = std::max(100, t / 20);
        const bool down = from_mv > t;
        return {t - margin, down || from_mv <= 0 ? int(pd::programmable_ceiling_mv(t)) : t + margin};
    }
    if (s.group == Group::Pd && s.pdo != 0) {
        const pd::Pdo p = pd::decode_pdo(s.pdo);
        if ((p.type == pd::PdoType::Variable || p.type == pd::PdoType::Battery) && p.min_mv > 0 && p.max_mv >= p.min_mv)
            return {int(p.min_mv) - std::max(100, int(p.min_mv) / 20), int(p.max_mv) + std::max(100, int(p.max_mv) / 20)};
    }
    if (s.group == Group::Pd) { const int m = std::max(100, t / 20); return {t - m, t + m}; }
    if (t == 5000) return safe;
    const int tol = std::max(150, t / 20);
    return {t - tol, t < prev_mv ? int(pd::programmable_ceiling_mv(t)) : t + tol};
}
bool in_pass_band(const Step& s, int mv, int from_mv, int prev_mv) {
    const PassBand b = pass_band(s, from_mv, prev_mv);
    return mv >= b.lo && mv <= b.hi;
}
namespace {
// A fixed PD row above 5 V (SPR or EPR): its band is judged on the VbusMean average (pattern burst-mode-ripple-at-20v).
// 5 V rows keep the per-sample vSafe5V window, PPS / AVS keep their own one-sided band, QC / legacy rows are untouched.
bool averages_band(const Step& s) {
    return s.group == Group::Pd && (bit(s.algorithm) & kPdFixedAlgorithms) && s.mv != 5000 && (s.pdo == 0 || fixed_row(s.pdo));
}
// The 20 V level of a QC Class B row. A Class A charger never gets there, so a request or timeout failure on this level
// is a neutral "Class A only" skip. The 5 V / 12 V levels of the QC3 Class B ramp stay real rows (a failure there is a failure).
bool is_class_b_peak(const Step& s) {
    return (s.algorithm == Algorithm::Qc2ClassB || s.algorithm == Algorithm::Qc3ClassB) && s.mv == 20000;
}
// pattern qc3-20v-without-qc2-20v (Baseus CJ11, 2026-11-07): a charger can reach 20 V by QC3 Class B pulses yet ignore the discrete
// QC2 Class B 20 V level. Once a QC3 Class B 20 V row passed, the charger is Class B: the QC2 Class B 20 V miss is a real fail.
bool qc3_class_b_peak_passed(std::span<const Step> steps) {
    for (const auto& x : steps) if (x.algorithm == Algorithm::Qc3ClassB && x.mv == 20000 && x.verdict == Verdict::Pass) return true;
    return false;
}
// This run's QC2 20 V row read Class A with the output at 12 V under the 20 V code (not one that fell back to 5 V: see above).
bool qc2_held_12v(std::span<const Step> steps) {
    for (const auto& x : steps) if (x.algorithm == Algorithm::Qc2ClassB && x.mv == 20000 && x.verdict == Verdict::Skip && x.reason == Reason::ClassAOnly &&
        x.measured_mv >= kClassAStuckLoMv && x.measured_mv <= kClassAStuckHiMv) return true;
    return false;
}
// JT-P18 USB-C (2026-11-07): the port speaks no QC and QC2 5/9/12 V all failed "no handshake", yet the QC2 Class B 20 V row read "Class A
// only". That reason says the charger does QC2 and stops at 12 V, which needs a QC2 handshake that worked: a Class A row of the run
// that failed in the engine (Reason::Request) with none passed is the evidence it never did, and the Class B row carries that failure.
// A run with no QC2 Class A row to learn from (Class B selected alone, rows skipped) has no such evidence: the neutral skip stays.
// The silent first handshake is a skip "no reply" (never_answered), the same evidence as the failure it replaced.
bool never_handshook(std::span<const Step> steps, Algorithm a) {
    bool failed = false;
    for (const auto& x : steps) {
        if (x.algorithm != a) continue;
        if (x.verdict == Verdict::Pass) return false;
        failed |= x.reason == Reason::Request && (x.verdict == Verdict::Fail || (x.verdict == Verdict::Skip && no_reply(x.group, fc::Fail(x.detail))));
    }
    return failed;
}
// The Class B 20 V row of a charger that did not follow it ends as a neutral skip only where "Class A only" is a claim the run can back.
// QC3 Class B opens with its 20 V row since 2026-12-08: "Class A" needs the run's QC3 rows to have reached 12 V (a QC3 row that failed at
// 5 or 9 V says nothing about 12 V; QC3B selected alone has no QC3 rows and keeps the neutral skip), and a 20 V row that got no handshake
// at all (its own session, detail NoHandshake) is the charger's silence, not a Class A top.
bool qc3_short_of_12v(std::span<const Step> steps) {
    bool any = false;
    for (const auto& x : steps) {
        if (x.algorithm != Algorithm::Qc3) continue;
        if (x.mv >= 12000 && x.verdict == Verdict::Pass) return false;
        any = true;
    }
    return any;
}
bool class_a_only(const Step& s, std::span<const Step> steps, uint8_t detail) {
    if (s.algorithm == Algorithm::Qc3ClassB && (detail == uint8_t(fc::Fail::NoHandshake) || qc3_short_of_12v(steps))) return false;
    return is_class_b_peak(s) && !(s.algorithm == Algorithm::Qc2ClassB && never_handshook(steps, Algorithm::Qc2));
}
// The default order is the company-family order of the wizard (docs/features/CHARGER_TEST_FLOW.md): the OEM vendor fast modes first
// (Huawei / Honor: FCP, SCP; Samsung: AFC; OPPO / OnePlus / vivo: VOOC, SVOOC, SVOOC65, VIVO), then USB PD (its rows end with the
// Xiaomi Mi 6A hunts), then the legacy / standard D+/D- protocols (UFCS, QC2, QC3, QC3+), and the risky low PPS/AVS rows last of
// all. The order within each family is kept.
constexpr Unit kDefaultUnits[] = {Unit::Fcp, Unit::Scp, Unit::Afc, Unit::Vooc, Unit::SuperVooc, Unit::SuperVooc65, Unit::Vivo,
                                  Unit::Pd, Unit::Ufcs, Unit::Qc2, Unit::Qc3, Unit::Qc3Plus, Unit::PdLow};
bool hvdcp_unit(Unit u) { return u == Unit::Fcp || u == Unit::Qc2 || u == Unit::Qc3 || u == Unit::Qc3Plus; }
bool bias_unit(Unit u) { return u == Unit::Afc || hvdcp_unit(u); }   // the units whose engine start takes an early D+ bias over
bool has_unit(const UnitList& l, Unit u) { for (size_t n = 0; n < l.n; ++n) if (l.u[n] == u) return true; return false; }
// The execution order: the list without duplicates (empty = the default order), PdLow never before Pd (its rows are the risky tail).
// A unit takes part when one of its algorithms is selected (Pd and PdLow both follow the PD algorithms).
bool unit_selected(Unit u, const Options& o) {
    const bool pd = u == Unit::Pd || u == Unit::PdLow;
    for (unsigned a = 0; a < unsigned(Algorithm::Count); ++a) {
        const auto algorithm = static_cast<Algorithm>(a);
        if (!o.contains(algorithm)) continue;
        const Group g = group(algorithm);
        if (pd ? g == Group::Pd : g == static_cast<Group>(u)) return true;
    }
    return false;
}
UnitList resolve(const Options& o) {
    const UnitList& in = o.units;
    UnitList out;
    // A Light run has no PdLow unit: its rows are the low edge of the APDOs (below 5 V), which Light lists, never asks.
    auto takes = [&](Unit u) { return unit_selected(u, o) && !(o.level == Level::Light && u == Unit::PdLow); };
    if (!in.n) { for (const Unit u : kDefaultUnits) if (takes(u)) out.add(u); return out; }
    for (size_t n = 0; n < in.n; ++n) if (!has_unit(out, in.u[n]) && takes(in.u[n])) out.add(in.u[n]);
    size_t pd = SIZE_MAX, low = SIZE_MAX;
    for (size_t n = 0; n < out.n; ++n) { if (out.u[n] == Unit::Pd) pd = n; if (out.u[n] == Unit::PdLow) low = n; }
    if (pd != SIZE_MAX && low != SIZE_MAX && low < pd) std::swap(out.u[pd], out.u[low]);
    return out;
}
// Where planned rows go. A function pointer plus a context instead of a template parameter: the planner is big, and one copy per
// caller (build, preview, replan_pd) cost about 4 KB of text. The callable must outlive the call (a temporary lambda does).
class AddRef {
public:
    template <class F, class = std::enable_if_t<!std::is_same_v<std::remove_cvref_t<F>, AddRef>>>
    AddRef(F&& f) : ctx_(const_cast<void*>(static_cast<const void*>(&f))),
                    fn_([](void* c, const Step& s) { (*static_cast<std::remove_reference_t<F>*>(c))(s); }) {}
    void operator()(const Step& s) const { fn_(ctx_, s); }
private:
    void* ctx_;
    void (*fn_)(void*, const Step&);
};
namespace {
struct PlanCtx {
    Unit unit;
    const Options& o;
    const Input& in;
    AddRef out;
    bool light;
    bool light_open = false;
    uint8_t light_pos = 0;
    Algorithm light_alg = Algorithm::Count;
    uint32_t light_pdo = 0;
    size_t n_low = 0;
    uint8_t low_pos = 0;
};

[[gnu::noinline]] void plan_add(PlanCtx& ctx, Step s) {
    if (!ctx.light) { ctx.out(s); return; }
    if (is_mi_chain(s)) { ctx.out(s); return; }   // nothing requested: the chain outcome is read at any level
    if (s.group == Group::Pd) {
        const bool same = s.pos && s.algorithm == ctx.light_alg && s.pos == ctx.light_pos;
        ctx.light_alg = s.algorithm; ctx.light_pos = s.pos;
        if (same) return;
        if (s.detail == kDetailEprOffered) { s.reason = Reason::Advertised; s.detail = 0; }   // listed in SPR mode, never entered
        else if (s.verdict == Verdict::Pending) {
            const auto p = pd::decode_pdo(s.pdo);
            s.verdict = Verdict::Skip; s.reason = Reason::Advertised; s.mv = p.max_mv; s.ma = p.max_ma;
            s.continuous = s.hunt = false; s.detail = 0;
        }
        ctx.out(s); return;
    }
    if (s.verdict != Verdict::Pending) { ctx.out(s); return; }
    const bool above_only = s.group == Group::Afc || s.group == Group::Qc3Plus ||
                            s.algorithm == Algorithm::Qc2ClassB || s.algorithm == Algorithm::Qc3ClassB;
    if (!above_only && s.mv == 5000) { if (!ctx.light_open) ctx.out(s); ctx.light_open = true; return; }   // a later 5 V row adds nothing
    if (s.group == Group::Ufcs && s.pdo) {   // a mode the adapter reported: one row, at its top
        if (s.pdo == ctx.light_pdo) return;
        ctx.light_pdo = s.pdo;
        if (UfcsMode m; ufcs_mode_of(s, m)) { s.mv = uint16_t(m.max_mv); s.ma = uint16_t(m.max_ma); }
        s.verdict = Verdict::Skip; s.reason = Reason::Advertised; s.continuous = false;
        ctx.out(s); return;
    }
    s.verdict = Verdict::Skip;
    s.reason = s.group == Group::Scp && ctx.in.fc_caps && ctx.in.fc_caps->scp.valid ? Reason::Advertised : Reason::LightLevel;
    ctx.out(s);
}

[[gnu::noinline]] void plan_emit(PlanCtx& ctx, const Step& s) {
    const bool low = low_programmable(s);
    if (ctx.unit == Unit::PdLow ? low : !low) plan_add(ctx, s);
}

[[gnu::noinline]] void plan_skip(PlanCtx& ctx, Step& s, Reason r) {
    s.verdict = Verdict::Skip; s.reason = r;
    if (r == Reason::OverCap && is_epr(s.algorithm)) s.detail = monitor_detail(ctx.in.cap_mv);
    plan_emit(ctx, s);
}

[[gnu::noinline]] void plan_level(PlanCtx& ctx, Step& s, unsigned mv, bool continuous = false, unsigned ma = 0, bool offered = true) {
    s.mv = static_cast<uint16_t>(mv); s.continuous = continuous; s.ma = static_cast<uint16_t>(ma);
    s.reason = limit_reason(mv, ctx.in, s.algorithm);
    if (s.reason == Reason::None && !offered) s.reason = Reason::NoOffer;   // outside what the charger reported
    s.verdict = s.reason == Reason::None ? Verdict::Pending : Verdict::Skip;
    plan_emit(ctx, s);
}
// User 2026-12-17 (Q3 b, Huawei 100W: limits 3.4-21 V, 0.3-6 A, label 10V4A / 11V6A / 20V5A): SCP rows at 10 V and 11 V asking the reported
// max current, capped by power. No register is tied to a power limit yet (0x90/0x91 read F8 00 here, 94..99 twice on 20-25 W ports), so
// the cap is the highest power the unit's own rows already ask: max(10 V, top) x the 2.25 A ask (45 W at a 20 V top). A row only where
// its capped ask is kScpHighStepMa or more above that 2.25 A, inside the reported range and the ceiling (cap).
constexpr unsigned kScpHighStepMa = 500;
[[gnu::noinline]] void plan_scp_high(PlanCtx& ctx, Step& s, const accp::ScpCaps& lim, unsigned top, unsigned low_ma, unsigned cap) {
    const auto inside = [&](unsigned mv) { return int(mv) <= lim.max_mv && mv <= cap; };
    const uint32_t ref_mw = std::max(inside(10000) ? 10000u : 0u, top > 5000 && inside(top) ? top : 0u) * low_ma / 1000u;
    for (const unsigned mv : {10000u, 11000u}) {
        if (!inside(mv)) continue;
        const unsigned ma = std::min<unsigned>(unsigned(std::max(lim.max_ma, 0)), unsigned(ref_mw * 1000u / mv)) / 50u * 50u;
        if (ma >= low_ma + kScpHighStepMa) plan_level(ctx, s, mv, false, ma);
    }
}

// A legacy unit's fixed levels in the order asked; `cont`: the levels after the first are retargets in its session.
struct Levels { uint8_t volts[5]; uint8_t n; bool cont; };
[[gnu::noinline]] void plan_levels(PlanCtx& ctx, Step& s, const Levels& l, bool cont_first = false) {
    for (size_t n = 0; n < l.n; ++n) plan_level(ctx, s, l.volts[n] * 1000u, n ? l.cont : cont_first);
}

[[gnu::noinline]] uint16_t pdo_current(const pd::Pdo& p, const Input& in, unsigned mv) {
    return static_cast<uint16_t>(std::min<unsigned>(pd::current_limit_ma(p, mv), row_cable_ma(in, p)) / 50 * 50);
}

// The SCP deep sweep row (ROADMAP "SCP deep sweep", user 2026-12-08): from 4.5 V, or the adapter's listed min when lower (never under the
// engine's kScpMinMv; a self-powered K2 stops at 4.5 V like the PdLow rows), up to the listed max capped by the monitor and the cable, at
// min(listed max, kScpSweepMa). No limits read yet: a placeholder (pdo 0) the unit's replan fills in, or skips at its turn.
[[gnu::noinline]] void plan_scp_sweep(PlanCtx& ctx, Step s, const accp::ScpCaps* lim, unsigned cap) {
    s.detail = kDetailSweep; s.continuous = false; s.verdict = Verdict::Pending; s.reason = Reason::None;
    s.mv = kScpSweepFloorMv; s.ma = kScpLowMa; s.pdo = 0;
    if (lim) {
        unsigned lo = std::max<unsigned>(unsigned(accp::kScpMinMv), std::min<unsigned>(kScpSweepFloorMv, unsigned(lim->min_mv)));
        if (ctx.in.self_powered) lo = kScpSweepFloorMv;
        auto r = ctsweep::point_range(lo, unsigned(lim->max_mv), cap);
        r.hi = std::min(r.hi, r.lo + (ctsweep::kScpPoints - 1) * ctsweep::kStepMv);   // its own cells of the record
        s.ma = uint16_t(std::min<unsigned>(kScpSweepMa, unsigned(lim->max_ma)));
        if (r.empty()) { plan_skip(ctx, s, limit_reason(unsigned(lim->max_mv), ctx.in, s.algorithm)); return; }
        s.mv = uint16_t(r.lo); s.pdo = scp_sweep_word(r.lo, r.hi);
    }
    plan_add(ctx, s);
}
// A legacy deep sweep row (QC3, UFCS; part C, Deep only): from lo up to min(top, cap) in the unit's own session, its range in Step::pdo
// (scp_sweep_word), the points by its kind's plan, asking `ma` (no load). An empty range is a skip with the limit's reason; lo = 0 a
// placeholder (the adapter's limits not read yet: the unit's replan fills it in, or it skips at its turn).
// The QC3 sweep's top (user 2026-12-15): the highest QC2 level that passed earlier in the same run (a Class B 20 V pass too), capped at the
// monitor. QC2 rows that passed nothing above 5 V give 5000 (the sweep skips, Reason::NoQc2Level); no QC2 row gives 0 (kQc3SweepTopMv stays).
[[gnu::noinline]] unsigned qc3_top_from(std::span<const Step> done) {
    unsigned top = 0;
    for (const auto& x : done)
        if (x.algorithm == Algorithm::Qc2 || x.algorithm == Algorithm::Qc2ClassB)
            top = std::max<unsigned>(top, x.verdict == Verdict::Pass ? std::max<unsigned>(x.mv, 5000u) : 5000u);
    return top;   // 0 = QC2 not in the run
}
[[gnu::noinline]] void plan_fc_sweep(PlanCtx& ctx, Step s, unsigned lo, unsigned top, unsigned cap, unsigned ma) {
    s.detail = kDetailSweep; s.continuous = true; s.verdict = Verdict::Pending; s.reason = Reason::None; s.ma = uint16_t(ma); s.pdo = 0;
    s.mv = uint16_t(lo ? lo : 5000);
    if (lo) {
        const auto r = ctsweep::point_range(lo, top, cap);
        if (r.empty()) { plan_skip(ctx, s, limit_reason(top, ctx.in, s.algorithm)); return; }
        s.mv = uint16_t(r.lo); s.pdo = scp_sweep_word(r.lo, r.hi);
    }
    plan_add(ctx, s);
}
[[gnu::noinline]] Reason base_fault_core(const Input& in) {
    return in.vbus_mv < 0 || in.cap_mv < 5000 ? Reason::NoMonitor
         : in.loop_lock ? Reason::Loop
         : in.inline_load ? Reason::Inline
         : Reason::None;
}
[[gnu::noinline]] Reason base_fault(const Input& in) {
    const Reason r = base_fault_core(in);
    return r != Reason::None ? r : in.fake ? Reason::Fake : Reason::None;
}
[[gnu::noinline]] bool pd_released(const pd::SinkStatus& pd) {
    return !pd::user_hold(pd) && !pd.epr_mode &&
           (pd.state == pd::SinkState::Idle || pd.state == pd::SinkState::Failed ||
            (pd.state == pd::SinkState::Ready && pd.mv == 5000));
}
// The sink still holds a contract above 5 V, whatever the runner's own bookkeeping says: a row given up for a lost source (one bad
// VBUS sample is enough, soak 2026-12-04) must still hand the contract back, or VBUS stays up and the run ends Unsafe.
// Only with VBUS present: on a real loss the sink reads held until the driver's detach (0.5-1 s), and a Request into a dark line
// would end in a Hard Reset of our own.
[[gnu::noinline]] bool sink_up(const Input& in) {
    const auto& pd = in.pd;
    return in.vbus_mv >= 1000 && (pd::user_hold(pd) || (pd.state == pd::SinkState::Ready && pd.mv > 5000));
}
// The sink is still in an exchange of its own (the release's Request in flight): not back at 5 V yet, whatever VBUS reads.
[[gnu::noinline]] bool sink_busy(const pd::SinkStatus& pd) {
    return pd.state == pd::SinkState::Requesting || pd.state == pd::SinkState::Transition || pd.state == pd::SinkState::Aborting;
}
}  // namespace

// The rows of one unit, in plan order. Pd and PdLow share the PD plan: the low programmable rows (below 5 V) are the PdLow unit.
// `caps_p` is read by the PD units only: a legacy unit may pass none (replan_fc_rows).
void plan_unit(Unit unit, const pd::SourceCaps* caps_p, const Options& o, const Input& in, AddRef out) {
    // Light (Options::level, with_level): VBUS stays at 5 V. The PD plan asks nothing: every PDO / APDO the source lists (the 5 V
    // one too) is one Advertised row naming the whole offer (by its top), read from the list in hand. Each legacy unit's first
    // 5 V row (its handshake) runs; every other offer is one Advertised row (a UFCS mode by its top, an SCP level inside the limits
    // the adapter reported); a legacy level nothing advertises, and a protocol only told apart above 5 V (AFC, QC3+, QC Class B),
    // is a LightLevel skip. No hunts, walks, sweeps or full-current rows (one row per offer). Rows that already carry a reason
    // (not offered, over the monitor, the cable) keep it.
    PlanCtx ctx{unit, o, in, out, o.level == Level::Light};
    const bool pd_unit = unit == Unit::Pd || unit == Unit::PdLow;
    for (const auto algorithm : kPlanOrder) {
        if (!o.contains(algorithm)) continue;
        Step s; s.algorithm = algorithm; s.group = group(algorithm);
        if (pd_unit ? s.group != Group::Pd : s.group != static_cast<Group>(unit)) continue;
        const unsigned cap = std::min<unsigned>(in.cap_mv, cable_limit_mv(in, algorithm));
        if (algorithm >= Algorithm::Pd30Revision && algorithm <= Algorithm::Pd32Revision) { plan_skip(ctx, s, Reason::RevisionUntestable); continue; }
        if (s.group != Group::Pd) {
            // User 2026-11-29: the VOOC family and VIVO are OPPO / OnePlus / vivo protocols. A source whose VID is known and is none of
            // them (and that never listed the OPPO SVID) gets its rows skipped, nothing asked; an unknown VID still runs them.
            const bool bbk_group = (s.group >= Group::Vooc && s.group <= Group::SuperVooc65) || s.group == Group::Vivo;
            if (bbk_group && in.src_vid && !bbk_vid(in.src_vid) && !in.pd.oppo_svid) { plan_skip(ctx, s, Reason::NotBbk); continue; }
            // pattern qc-redetect-after-reset (power strip USB-A, 2026-11-07): a QC row that opened its own session started 0.5-0.7 s
            // after the previous row's reset of D+/D- and got no handshake, right after the same charger passed the row before it
            // (QC2 12 V after 9 V, the QC3 Class B 5 V after the QC3 unit). So one HVDCP handshake per unit: the first QC2 row (5 V)
            // and the first QC3 row open the session, every later level is a retarget in it (QC2: the D+/D- levels, QC3: pulses), and
            // the Class B rows of the unit (default-selected, own algorithms) go on in the same session when their Class A rows are in the plan. A Class B row
            // selected alone opens its own. The engine takes 20 V in a session that started as QC2 / QC3 (qc2_levels, clamp_qc3_mv).
            // QC3 Class B: 20 V first (a Class A charger reads "Class A" from that one row), the 12 V and 5 V down leg only after it passed
            // (coordinator decision 2026-12-08, Q6 = C); the 5 / 12 V up leg was the QC3 unit's own levels again.
            static constexpr Levels kQc3b{{20, 12, 5}, 3, true};
            static constexpr Levels kLevels[] = {   // by Group, from Qc2; UFCS: the levels asked before its modes are read
                {{5, 9, 12}, 3, true}, {{5, 9, 12, 9, 5}, 5, true}, {{5, 9, 12, 9, 5}, 5, true},   // QC2, QC3, QC3+
                {{9, 12}, 2, true}, {{5, 9, 12}, 3, true}, {{5}, 1, false},   // AFC, FCP, SCP
                {{5}, 1, false}, {{5}, 1, false}, {{5}, 1, false},   // the VOOC family
                {{5, 9, 11, 5, 12}, 5, true}, {{5, 9, 11, 5}, 4, false},   // UFCS, VIVO
            };
            static_assert(std::size(kLevels) == unsigned(Group::Count) - unsigned(Group::Qc2));
            const Levels& levels = kLevels[unsigned(s.group) - unsigned(Group::Qc2)];
            if (algorithm == Algorithm::Qc2ClassB) { plan_level(ctx, s, 20000, o.contains(Algorithm::Qc2)); continue; }   // Class B (20 V) fixed level
            if (algorithm == Algorithm::Qc3ClassB) { plan_levels(ctx, s, kQc3b, o.contains(Algorithm::Qc3)); continue; }
            switch (s.group) {
            case Group::Qc3:
                if (kQc3Sweep && o.level == Level::Deep) {   // the levels, the sweep, then back to 5 V
                    Levels up = levels; --up.n;
                    plan_levels(ctx, s, up);
                    plan_fc_sweep(ctx, s, in.self_powered ? 5000u : kQc3SweepLoMv, kQc3SweepTopMv, cap, 0);
                    plan_level(ctx, s, 5000, true);
                    break;
                }
                plan_levels(ctx, s, levels); break;
            case Group::Ufcs: {
                const size_t modes = in.fc_caps ? std::min<size_t>(in.fc_caps->ufcs_n, in.fc_caps->ufcs.size()) : 0;
                const bool ufcs_sweep = kUfcsSweep && o.level == Level::Deep;
                if (!modes) {
                    plan_levels(ctx, s, levels);
                    plan_level(ctx, s, 20000, true, kUfcs60wMa);
                    if (ufcs_sweep) plan_fc_sweep(ctx, s, 0, 0, cap, 0);   // the placeholder: the modes are read by the unit's first row
                    break;
                }
                const ufcs::Cap* by_min[ufcs::kMaxCaps];
                for (size_t n = 0; n < modes; ++n) {   // lowest mode first (a handful of entries: insertion sort)
                    const ufcs::Cap* c = &in.fc_caps->ufcs[n];
                    size_t j = n;
                    for (; j > 0 && by_min[j - 1]->min_mv > c->min_mv; --j) by_min[j] = by_min[j - 1];
                    by_min[j] = c;
                }
                unsigned last = 5000;
                auto ma_of = [](const ufcs::Cap& c) { return static_cast<unsigned>(std::clamp(kUfcsLevelMa, c.min_ma, std::max(c.min_ma, c.max_ma))); };
                auto tag = [&](const ufcs::Cap& c) { s.pdo = pack_ufcs_mode(c.min_mv, c.max_mv, c.min_ma, c.max_ma); };
                auto next_mv = [&](unsigned mv, const ufcs::Cap& c) { if (mv != last) { last = mv; tag(c); plan_level(ctx, s, mv, true, ma_of(c)); } };
                const ufcs::Cap* home = by_min[0];
                for (size_t n = 0; n < modes; ++n)
                    if (by_min[n]->min_mv <= 5000 && 5000 <= by_min[n]->max_mv) home = by_min[n];
                tag(*home); plan_level(ctx, s, 5000);
                for (size_t n = 0; n < modes; ++n) {
                    const ufcs::Cap& c = *by_min[n];
                    const unsigned bottom = static_cast<unsigned>(std::max(c.min_mv, 0));
                    const unsigned top = std::min<unsigned>(static_cast<unsigned>(std::max(c.max_mv, 0)), cap);
                    next_mv(bottom, c);
                    if (bottom >= cap || top <= bottom) continue;
                    const unsigned mid = (bottom + top) / 2 / 100 * 100;
                    if (mid > bottom && mid < top) next_mv(mid, c);
                    next_mv(top, c);
                }
                if (ufcs_sweep) {   // one sweep over the mode that reaches highest (a 5 V floor on a self-powered K2)
                    const ufcs::Cap* hi = by_min[0];
                    for (size_t n = 1; n < modes; ++n)
                        if (by_min[n]->max_mv > hi->max_mv || (by_min[n]->max_mv == hi->max_mv && by_min[n]->min_mv < hi->min_mv)) hi = by_min[n];
                    const unsigned lo = std::max<unsigned>(unsigned(std::max(hi->min_mv, 0)), in.self_powered ? 5000u : 0u);
                    tag(*hi);
                    plan_fc_sweep(ctx, s, std::max(lo, 1u), unsigned(std::max(hi->max_mv, 0)), cap, ma_of(*hi));
                }
                next_mv(5000, *home);
                break;
            }
            case Group::Scp: {
                if (!in.fc_caps || !in.fc_caps->scp.valid) {
                    plan_level(ctx, s, 5000); plan_level(ctx, s, 10000, false, kScpLowMa);
                    plan_level(ctx, s, 4500, false, 5000);
                    if (o.scp_sweep && o.level == Level::Deep) plan_scp_sweep(ctx, s, nullptr, cap);
                    plan_level(ctx, s, 5000, false, 4500);
                    break;
                }
                const auto& lim = in.fc_caps->scp;
                auto inside = [&](unsigned mv) { return int(mv) <= lim.max_mv; };
                const auto ask = [&](unsigned ma) { return std::min<unsigned>(ma, static_cast<unsigned>(lim.max_ma)); };
                const unsigned low_ma = ask(kScpLowMa);
                const unsigned top = std::min<unsigned>(static_cast<unsigned>(lim.max_mv), cap);
                plan_level(ctx, s, 5000);
                plan_level(ctx, s, 10000, false, low_ma, inside(10000));
                if (top > 5000 && top != 10000) plan_level(ctx, s, top, false, low_ma, inside(top));
                plan_scp_high(ctx, s, lim, top, low_ma, cap);
                plan_level(ctx, s, 4500, false, ask(5000), inside(4500));
                if (o.scp_sweep && o.level == Level::Deep) plan_scp_sweep(ctx, s, &lim, cap);
                plan_level(ctx, s, 5000, false, ask(4500), inside(5000));
                break;
            }
            default: plan_levels(ctx, s, levels); break;
            }
            continue;
        }
        const pd::SourceCaps& caps = *caps_p;   // a PD row: its unit was given the list
        // No source list: a self-powered K2 that heard PD in this attach knows the source gave it up (its caps went unanswered
        // while the K2 was PD-silent), which is a different finding from a charger that never advertised PD.
        if (!caps.valid) { plan_skip(ctx, s, in.self_powered && in.pd_seen_attach ? Reason::PdGaveUp : Reason::NoOffer); continue; }
        const unsigned wire = algorithm == Algorithm::Pd2Fixed ? 1 : 2;
        if (caps.spec_rev != wire) {
            if ((algorithm == Algorithm::Pd2Fixed || algorithm == Algorithm::Pd3Fixed) &&
                o.contains(Algorithm::Pd2Fixed) && o.contains(Algorithm::Pd3Fixed) &&
                (caps.spec_rev == 1 || caps.spec_rev == 2)) continue;
            plan_skip(ctx, s, Reason::RevisionUntestable); continue;
        }
        const bool epr_row = is_epr(algorithm);
        const pd::PdoType kind = algorithm == Algorithm::Pps ? pd::PdoType::Pps :
            algorithm == Algorithm::SprAvs || algorithm == Algorithm::EprAvs ? pd::PdoType::Avs : pd::PdoType::Fixed;
        if (epr_row && !caps.epr) {
            // The charger listed its EPR levels without an entry (EPR_Get_Source_Cap in SPR mode): one row per level, named, never run.
            const pd::SourceCaps* info = in.epr_info;
            bool listed = false;
            for (size_t i = 7; info && epr_capable_caps(caps) && i < std::min<size_t>(info->num_pdos, info->pdos.size()); ++i) {
                const auto& p = info->pdos[i];
                if (!p.raw || p.type != kind) continue;
                listed = true;
                s.pos = static_cast<uint8_t>(i + 1); s.pdo = p.raw; s.mv = p.max_mv; s.ma = 0; s.continuous = false;
                s.avs = p.type == pd::PdoType::Avs; s.detail = kDetailEprOffered;
                plan_skip(ctx, s, Reason::CableLimit);
            }
            if (listed) continue;
            // An answer with no EPR PDO at all (positions 8+ all zero; zero words are padding, USB PD R3.2 EPR_Source_Capabilities) from a source whose PDO 1 has the EPR
            // bit: the list exists but the port holds it back without an EPR cable. The row says that instead of "not offered".
            bool any_epr = false;
            for (size_t i = 7; info && i < std::min<size_t>(info->num_pdos, info->pdos.size()); ++i) any_epr |= info->pdos[i].raw != 0;
            const bool withheld = info && epr_capable_caps(caps) && !any_epr && !epr_cable_unfit(in);
            if (withheld) s.detail = kDetailEprWithheld;
            plan_skip(ctx, s, epr_capable_caps(caps) && (withheld || epr_cable_unfit(in)) ? Reason::CableLimit : Reason::NoOffer); continue;
        }
        bool found = false;
        // The fixed rows (SPR fixed, and the EPR fixed ones in their own section) run from the top voltage down (2026-11-17: a shared-port
        // splitter re-splits its budget a few seconds after it announces and withdraws the high levels, so those are asked first; the 5 V
        // row, the attach contract's own level, comes last). Each row still starts from the released 5 V contract, so every request is an
        // up-step from 5 V. The Results grid keeps ascending voltages (result_layout fixed_row); ranges and sweeps keep their order.
        const size_t n_pdo = std::min<size_t>(caps.num_pdos, caps.pdos.size());
        const bool top_down = kind == pd::PdoType::Fixed;
        for (size_t k = 0; k < n_pdo; ++k) {
            const size_t i = top_down ? n_pdo - 1 - k : k;
            const auto& p = caps.pdos[i];
            if (!p.raw) continue;
            const bool epr = i >= 7;
            // An SPR supply that is no APDO (battery, variable) is listed with the fixed rows, which name it unsupported.
            if (epr != epr_row || (p.type != kind && (epr_row || kind != pd::PdoType::Fixed || p.type == pd::PdoType::Pps || p.type == pd::PdoType::Avs))) continue;
            found = true;
            s.pos = static_cast<uint8_t>(i + 1);
            s.pdo = p.raw;
            s.mv = p.max_mv;
            s.ma = 0;
            s.continuous = false; s.verdict = Verdict::Pending; s.reason = Reason::None; s.detail = 0;
            s.avs = p.type == pd::PdoType::Avs;
            if (epr_row && !epr_cable(in)) { plan_skip(ctx, s, Reason::CableLimit); continue; }
            if ((s.avs && (p.raw >> 28) != (epr ? 0xD : 0xE)) ||
                (epr && p.type != pd::PdoType::Fixed && !s.avs)) {
                plan_skip(ctx, s, Reason::UnsupportedOffer); continue;
            }
            if (p.type == pd::PdoType::Unknown) {
                plan_skip(ctx, s, Reason::NotImplemented); continue;
            }
            if (!p.min_mv || p.max_mv < p.min_mv) { plan_skip(ctx, s, Reason::UnsupportedOffer); continue; }
            s.ma = pdo_current(p, in, s.mv);
            if (p.min_mv > cap || ((p.type == pd::PdoType::Fixed || p.type == pd::PdoType::Variable || p.type == pd::PdoType::Battery) && p.max_mv > cap)) {
                plan_skip(ctx, s, limit_reason(p.max_mv, in, algorithm)); continue;
            }
            if (p.type == pd::PdoType::Fixed || p.type == pd::PdoType::Variable || p.type == pd::PdoType::Battery) {
                if (!s.ma) plan_skip(ctx, s, Reason::NoOffer); else plan_emit(ctx, s);
                continue;
            }
            const unsigned quantum = s.avs ? 100 : 20;
            const unsigned lo = (p.min_mv + quantum - 1) / quantum * quantum;
            const unsigned hi = std::min<unsigned>(p.max_mv, cap) / quantum * quantum;
            if (lo > hi) { plan_skip(ctx, s, limit_reason(p.max_mv, in, algorithm)); continue; }
            const unsigned mid0 = ((lo + hi) / 2) / quantum * quantum;
            const unsigned mid = std::max(mid0, std::min<unsigned>(5000 / quantum * quantum, hi));
            const unsigned low_mid = std::max(lo, ((lo + mid) / 2) / quantum * quantum);
            const unsigned targets[] = {mid, hi, mid, low_mid, lo};
            for (unsigned n = 0; n < 5; ++n) {
                const unsigned ma = pdo_current(p, in, targets[n]);
                bool cont = n != 0;
                if (ma && targets[n] < 5000) {
                    if (!ctx.n_low || ctx.low_pos != s.pos) cont = false;   // the first one starts from a released 5 V contract
                    ++ctx.n_low; ctx.low_pos = s.pos;
                }
                plan_level(ctx, s, targets[n], cont, ma, ma != 0);
            }
            if (p.max_mv > cap) {
                s.mv = p.max_mv; s.ma = pdo_current(p, in, s.mv); s.continuous = false;
                plan_skip(ctx, s, limit_reason(p.max_mv, in, algorithm));
            }
            if (p.type == pd::PdoType::Pps) {
                const unsigned advertised = pd::current_limit_ma(p, static_cast<uint16_t>(hi)) / 50 * 50;
                const bool over5 = advertised > 5000;
                if (over5 && over5_cable_ma(in) > 5000) {
                    plan_level(ctx, s, hi, false, advertised);
                    continue;
                }
                if (over5) {
                    s.mv = static_cast<uint16_t>(hi); s.ma = static_cast<uint16_t>(advertised); s.hunt = false; s.continuous = false;
                    plan_skip(ctx, s, Reason::CableLimit);
                }
            }
        }
        if (!found) {
            s = {}; s.algorithm = algorithm; s.group = Group::Pd;
            plan_skip(ctx, s, Reason::NoOffer);
        }
    }
    // The Xiaomi unit's chain row, last of the Pd unit: the modes it finds run in the same attach (the source keeps the unlocked list
    // only until the next detach). Without SVID 0x2717 it reads "no 0x2717 SVID" when its turn comes.
    // It rides the fixed or the PPS selection (the modes it finds are fixed or PPS levels) and carries the first one selected.
    if (unit == Unit::Pd && (o.contains(Algorithm::Pd3Fixed) || o.contains(Algorithm::Pps))) {
        Step m; m.group = Group::Pd; m.algorithm = o.contains(Algorithm::Pd3Fixed) ? Algorithm::Pd3Fixed : Algorithm::Pps; m.hunt = true;
        plan_add(ctx, m);
    }
}
// Row layout: the units in execution order, each with its own rows. The PD rows (Pd, PdLow) can be re-planned when the source list
// arrives late (replan_pd); `placeholders` stands one unplanned row in for each PD unit until then.
void plan_pd_unit(Unit u, const pd::SourceCaps& caps, const Options& o, const Input& in, AddRef add, bool placeholders) {
    if (!placeholders) { plan_unit(u, &caps, o, in, add); return; }
    Step s; s.group = Group::Pd; s.algorithm = u == Unit::Pd ? Algorithm::Pd3Fixed : Algorithm::Pps; s.mv = u == Unit::Pd ? 5000 : 3300;
    add(s);
}
void plan_units(const pd::SourceCaps& caps, const Options& o, const Input& in, const UnitList& units, AddRef add, bool placeholders = false) {
    for (size_t n = 0; n < units.n; ++n) {
        if (mode(units.u[n]) == Mode::Pd) plan_pd_unit(units.u[n], caps, o, in, add, placeholders);
        else plan_unit(units.u[n], &caps, o, in, add);
    }
}
// A cheap fingerprint of the row layout (what each row is, not how it went), to tell an identical re-plan from a changed one.
uint32_t layout_sig(std::span<const Step> rows) {
    uint32_t h = 2166136261u;
    auto mix = [&](uint32_t v) { h = (h ^ v) * 16777619u; };
    mix(uint32_t(rows.size()));
    for (const auto& s : rows) { mix(uint32_t(s.algorithm)); mix(uint32_t(s.group)); mix(s.mv); mix(uint32_t(unit_of(s))); }
    return h;
}
}
UnitList unit_order(const Options& o) { return resolve(o); }
constexpr uint32_t kLegacyRowMs = 400, kPdRowMs = 550;   // beside the hold: request, rise and the way back to 5 V
bool never_offered(const Step& s) {
    if (s.verdict != Verdict::Skip) return false;
    if (s.reason == Reason::ClassAOnly) return true;   // a Class A charger offers no 20 V: never a skip or a caution
    return s.reason == Reason::NoOffer && !s.pos && !s.hunt && group(s.algorithm) == Group::Pd;
}
bool counts_as_skip(const Step& s) {
    return s.verdict == Verdict::Skip && !(s.reason == Reason::Advertised && s.group == Group::Pd) && !never_offered(s);
}
Summary Runner::preview(const pd::SourceCaps& caps, const Options& o, const Input& now) {
    Summary out;
    Input in = now;
    in.epr_info = nullptr;   // a preview plans from the source list alone
    in.fc_caps = nullptr;
    out.refusal = refusal(o, in, false, true);
    if (out.refusal == Reason::None && !safe5(in.vbus_mv)) {
        // VBUS outside vSafe5V: under a live PDO 1 contract (PS_RDY at position 1) that is the wrong-voltage case
        // (pattern shared-bus-split) and is recorded with the measured level - not a plain unsafe VBUS.
        out.refusal = pdo1_contract(in.pd) ? Reason::WrongVoltage : Reason::Release;
        out.refusal_mv = uint16_t(std::clamp(in.vbus_mv, 0, 65535));
    }
    const UnitList units = resolve(o);
    uint32_t seen = 0;
    uint8_t idle = 0;       // the rows that run nothing, counted as skips or not: the first to go when the table is full
    bool chained = false;   // the previous unit was Legacy and the next one rides its attach (continue_legacy)
    auto count = [&](const Step& s) {
        if (out.total >= kMaxSteps) {   // the Runner's add() drops past kMaxSteps: a skip row first, else the newest (the count is the same)
            if (out.dropped < 255) ++out.dropped;
            if (s.verdict != Verdict::Skip && idle) { --idle; ++out.runnable; out.skipped = std::min(out.skipped, idle); }
            return;
        }
        // The Xiaomi chain row sends nothing: it counts as a test only on a source that lists SVID 0x2717 (its modes are found at
        // run time, so the preview cannot count them).
        const bool no_chain = is_mi_chain(s) && !in.pd.xiaomi_svid;
        ++out.total;
        if (s.verdict == Verdict::Skip || no_chain) {
            ++idle;
            if (no_chain || counts_as_skip(s)) ++out.skipped;
        } else {
            ++out.runnable; out.max_mv = std::max(out.max_mv, s.mv);
            const bool legacy = mode(unit_of(s)) == Mode::Legacy;
            // a D+/D- row: its hold plus kLegacyRowMs of request, rise and the settle back at 5 V (half as much again for a raised one)
            if (legacy && s.mv != 5000) out.estimate_ms += kLegacyRowMs / 2;
            if (!is_mi_chain(s)) out.estimate_ms += legacy ? std::min(legacy_tune(LegacyKnob::HoldMs), s.mv == 5000 ? kLegacyHold5vMs : kLegacyHoldRaisedMs) + kLegacyRowMs : kPdFlatMs + kPdRowMs;
            if (is_sweep(s)) {   // a sweep row is long by design: kSweepPointMs per measured point
                const unsigned cap = std::min<unsigned>(in.cap_mv, cable_limit_mv(in, s.algorithm));
                out.estimate_ms += (is_scp_sweep(s) && !s.pdo ? scp_sweep_points(o.sweep_depth, cap)   // before the limits are read
                                    : is_ufcs_sweep(s) && !s.pdo ? kEstUfcsPoints
                                    : ctsweep::plan_points(sweep_plan(s, cap, o.sweep_depth))) * kSweepPointMs;
            }
            const unsigned u = static_cast<unsigned>(unit_of(s));
            if (!(seen & (1u << u))) {   // one detach + attach per unit; a Legacy unit after a Legacy unit only waits its gap
                seen |= 1u << u;
                // Chain 2 joins (SCP on FCP's session and QC3 on QC2's after a 5 V baseline, QC3+ on the QC3 session) wait no unit gap
                const bool joins = legacy_tune(LegacyKnob::Chain) >= 2 && ((unit_of(s) == Unit::Scp && (seen & (1u << unsigned(Unit::Fcp)))) ||
                                                                        (unit_of(s) == Unit::Qc3 && (seen & (1u << unsigned(Unit::Qc2)))) ||
                                                                        (unit_of(s) == Unit::Qc3Plus && (seen & (1u << unsigned(Unit::Qc3)))));
                if (legacy && chained) out.estimate_ms += joins ? (unit_of(s) != Unit::Qc3Plus ? kLegacyBaselineMinMs : 0) : std::max(kLegacyBaselineMinMs, legacy_tune(LegacyKnob::GapMs));
                else out.estimate_ms += legacy ? kEstLegacyUnitMs + (unit_of(s) == Unit::Ufcs ? 0 : legacy_tune(LegacyKnob::FirstWaitMs)) : kEstPdUnitMs;   // UFCS answers inside the wait (early_ufcs)
                if (legacy && !joins) out.estimate_ms += kEstHandshakeMs;
                chained = legacy && legacy_tune(LegacyKnob::Chain);
            }
        }
    };
    plan_units(caps, o, in, units, count);
    if (o.level == Level::Light && has_unit(units, Unit::Pd) && out.total < kMaxSteps) {
        // Light asks the PD source nothing but its capabilities: the list in hand (and the EPR levels of an EPR-capable PDO 1, asked
        // once in SPR mode) is one test, riding the Pd unit's attach (the Xiaomi chain row's, which sends nothing).
        ++out.runnable; ++out.total;
        if (!(seen & (1u << unsigned(Unit::Pd)))) out.estimate_ms += kEstPdUnitMs;
    }
    if (kCableCheck && o.level == Level::Deep && (seen & (1u << unsigned(Unit::Pd)))) out.estimate_ms += kCableIds * kEstCableReadMs;
    return out;
}
pd::SourceCaps nominal_caps() {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 7;
    constexpr unsigned kVolts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) c.pdos[n] = pd::decode_pdo(((kVolts[n] / 50) << 10) | (n == 4 ? 500 : 300));
    c.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (50u << 8) | 60);   // PPS 3.3-11 V 3 A
    c.pdos[6] = pd::decode_pdo(0xc0000000 | (200u << 17) | (50u << 8) | 60);   // PPS 3.3-20 V 3 A
    return c;
}
unsigned planned_tests(const pd::SourceCaps& caps, const Options& o, const Input& in) {
    const auto s = Runner::preview(caps.valid ? caps : nominal_caps(), o, in);
    return unsigned(s.runnable);
}
// The table holds kMaxSteps rows (one journal block). A plan that wants more drops rows on purpose, in this order: a row planned as a
// skip (it runs nothing), then a Deep QC3 / UFCS sweep row, then the newest row. Only rows of this plan pass (from add_floor_) go; each
// drop is counted (Evidence::plan_dropped) and logged, never silent.
namespace {
int drop_rank(const Step& s) { return s.verdict == Verdict::Skip ? 0 : is_qc3_sweep(s) || is_ufcs_sweep(s) ? 1 : 2; }
}
void Runner::dropped(const Step& s) {
    uint8_t& n = mode(unit_of(s)) == Mode::Pd ? drop_pd_ : drop_other_;
    if (n < 255) ++n;
    evidence_.plan_dropped = static_cast<uint8_t>(std::min(255, drop_pd_ + drop_other_));
    K2LOG("[CT] plan full: row dropped (unit %u, %u mV, verdict %u), %u so far\n", unsigned(unit_of(s)), unsigned(s.mv), unsigned(s.verdict),
          unsigned(evidence_.plan_dropped));
}
void Runner::add(const Step& s) {
    if (count_ < steps_.size()) { steps_[count_++] = s; return; }
    size_t victim = SIZE_MAX;
    int low = drop_rank(s);
    for (size_t n = add_floor_; n < count_; ++n)
        if (const int k = drop_rank(steps_[n]); k < low || (victim != SIZE_MAX && k == low && k < drop_rank(s))) { low = k; victim = n; }
    if (victim == SIZE_MAX) { dropped(s); return; }
    dropped(steps_[victim]);
    std::copy(steps_.begin() + std::ptrdiff_t(victim) + 1, steps_.begin() + std::ptrdiff_t(count_), steps_.begin() + std::ptrdiff_t(victim));
    steps_[count_ - 1] = s;
}
// The entry's own answer lands on every EPR row. A level the charger listed (kDetailEprOffered) keeps what it was heard to offer:
// it stays a CableLimit row and the Enter_Failed data joins its detail (kDetailEprOfferedRefused + data); any other answer
// (no contract, ...) leaves it alone.
void Runner::epr_skips(Reason r, uint8_t detail) {
    epr_shrink();
    for (auto& s : std::span<Step>(steps_.data(), count_)) {
        if (!is_epr(s.algorithm)) continue;
        if (s.verdict == Verdict::Skip && s.detail == kDetailEprOffered) {
            if (r == Reason::EprRefused && detail >= kDetailEprFail && detail <= kDetailEprFail + 5)
                s.detail = uint8_t(kDetailEprOfferedRefused + (detail - kDetailEprFail));
            continue;
        }
        s.verdict = Verdict::Skip; s.reason = r; s.detail = detail;
    }
    for (const auto& s : steps()) if (s.verdict == Verdict::Skip) env_.record(s);
    pd_skips_recorded_ = true;
}
bool Runner::info_ready(const Input& in) const {
    return in.pd.epr_info == pd::EprInfo::Got && in.epr_info && in.epr_info->num_pdos > 7;
}
// Ask the charger for its EPR list without entering EPR mode (once per Pd attach). The answer (a list, a refusal, silence) changes
// no verdict by itself: it only names the levels the EPR rows stand for.
bool Runner::ask_info(const Input& in) {
    if (info_ == 3) return true;
    if (info_ == 0) { info_ = 1; info_ms_ = in.now; }
    if (info_ == 1) {
        const auto err = env_.epr_info_ask();
        if (err == pd::Err::Ok) { info_ = 2; info_ms_ = in.now; return false; }
        if (err == pd::Err::Busy && in.now - info_ms_ < kEprInfoBusyMs) return false;
        info_ = 3; return true;   // the sink cannot ask (or kept the line busy): no list, the old rows
    }
    if (in.pd.epr_info == pd::EprInfo::Pending && in.now - info_ms_ < pd::kEprInfoMs + 500) return false;
    info_ = 3; return true;
}
// With the informational list in hand the EPR rows stand for the levels the charger offers; without it nothing changes.
void Runner::epr_info_rows(const pd::SourceCaps& caps, const Input& in) {
    if (info_ != 3 || !info_ready(in) || !epr_capable_caps(caps)) return;
    info_rows_ = true;
    evidence_.epr_list = pd_version::epr_list_seen(in.epr_info->epr, in.epr_info->num_pdos);
    replan_pd(caps, in, false);
}
// The entry is asked for, the levels are known already (the informational list) and the journal still owes the plan: the EPR rows
// come now, so that one write holds them all and the row behind the first one does not wait for a second. They are a guess until the
// entry answers with the same list: anything else (another list, a refusal, a reset, the run's end) goes through epr_shrink() first.
[[gnu::noinline]] void Runner::epr_grow(const Input& now) {
    constexpr size_t kRoom = 16;   // more rows than an EPR list plans: nothing is ever dropped for a guess
    if (info_ != 3 || !info_ready(now) || !now.epr_info->epr || now.epr_info->epr_partial || now.epr_info->spec_rev != evidence_.wire_rev ||
        plan_frozen_ || count_ + kRoom > kMaxSteps || env_.journal_ready()) return;
    Input in = now;
    in.epr_proof = true;
    const auto selected = opts_.selected;
    for (const auto a : {Algorithm::Epr, Algorithm::EprAvs}) {
        size_t at = 0;
        while (at < count_ && steps_[at].algorithm != a) ++at;
        if (at == count_) continue;
        bool first = true;
        opts_.selected = bit(a);
        plan_pd_unit(Unit::Pd, *in.epr_info, opts_, in, [&](const Step& s) {
            if (!first) {   // no insert_row(): the page and the journal hear of the rows once, below, not from inside the planner
                ++at;
                std::copy_backward(steps_.begin() + std::ptrdiff_t(at), steps_.begin() + std::ptrdiff_t(count_), steps_.begin() + std::ptrdiff_t(count_) + 1);
                ++count_;
            }
            steps_[at] = s; first = false;
        }, false);
    }
    opts_.selected = selected;
    epr_grown_ = true;
    index_ = std::min(pick(), count_);
    plan_moved_on();
}
// Back to the one placeholder per EPR algorithm that a list in SPR mode plans.
[[gnu::noinline]] void Runner::epr_shrink() {
    if (!epr_grown_) return;
    epr_grown_ = false;
    for (const auto a : {Algorithm::Epr, Algorithm::EprAvs}) {
        bool first = true;
        for (size_t n = 0; n < count_;) {
            if (steps_[n].algorithm != a) { ++n; continue; }
            if (!first) { drop_row(n); continue; }
            Step& s = steps_[n++];
            s = {}; s.group = Group::Pd; s.algorithm = a; s.verdict = Verdict::Skip; s.reason = Reason::NoOffer;
            first = false;
        }
    }
    index_ = std::min(pick(), count_);
    plan_moved_on();
}
// An EPR row of an SPR list whose PDO 1 carries the EPR bit is skipped NoOffer by the plan only as a placeholder: the entry (or the
// informational list, or a refusal) rewrites it. The journal gets it only when the run ends with it still standing (final), never
// while the entry is open: a card read after a power loss would otherwise say "EPR: not offered" about a charger that offers EPR
// (Baseus 140 W on its own cable, 2026-11-17).
void Runner::record_pd_skips(bool final) {
    pd_skips_held_ = false;
    for (size_t n = 0; n < count_; ++n) {
        const Step& s = steps_[n];
        if (s.verdict != Verdict::Skip || mode(unit_of(s)) != Mode::Pd) continue;
        if (!final && s.reason == Reason::NoOffer && is_epr(s.algorithm) &&
            (evidence_.flags & EprCapable) && !(evidence_.flags & EprTable)) { pd_skips_held_ = true; continue; }
        env_.record(s);
    }
    pd_skips_recorded_ = true;
}
void Runner::build(const pd::SourceCaps& caps, const Options& o, Input in) {
    in.epr_info = nullptr;
    in.fc_caps = nullptr;   // nothing is known of this charger's SCP / UFCS limits until a row of the unit ran (replan_fc)
    fc_replanned_ = 0;
    count_ = index_ = 0;
    drop_other_ = drop_pd_ = add_floor_ = 0;
    sweep_used_ = 0; n_sweep_rows_ = 0; sweep_n_ = 0; sweep_mv_ = sweep_lo_ = sweep_hi_ = 0;   // a fresh plan re-sweeps from scratch
    plan_units(caps, o, in, o.units, [this](const Step& s) { add(s); }, !caps.valid);
}
void Runner::caps_evidence(const pd::SourceCaps& caps) {
    evidence_.wire_rev = caps.valid ? caps.spec_rev : 0;
    evidence_.raw_header = caps.raw_header; evidence_.num_pdos = caps.valid ? caps.num_pdos : 0;
    evidence_.flags &= static_cast<uint8_t>(~(PpsOffer | EprTable | SprAvsOffer | EprCapable | PartialEpr));
    evidence_.flags |= (caps.epr ? EprTable : 0) | (caps.epr_partial ? PartialEpr : 0);
    if (caps.valid && pd_version::epr_list_seen(caps.epr, caps.num_pdos)) evidence_.epr_list = true;
    for (size_t n = 0; caps.valid && n < std::min<size_t>(caps.num_pdos, caps.pdos.size()); ++n) {
        const auto& p = caps.pdos[n];
        if (n < 7 && p.type == pd::PdoType::Pps) evidence_.flags |= PpsOffer;
        if (n < 7 && p.type == pd::PdoType::Avs && (p.raw >> 28) == 0xE) evidence_.flags |= SprAvsOffer;
        if (n == 0 && p.type == pd::PdoType::Fixed && (p.raw & (1u << 23))) evidence_.flags |= EprCapable;
        // A cable nobody read: a source offering more than 3 A has seen a 5 A e-marker (it caps a 3 A cable at 3 A), so that is
        // the cable's current limit, not the 3 A default (CUKTECH 120W through its 6 A cable, far-end sink, 2026-11-06).
        if (n < 7 && !(evidence_.flags & PhysicalCable) && (p.type == pd::PdoType::Fixed || p.type == pd::PdoType::Pps) &&
            pd::current_limit_ma(p, p.max_mv) > 3000) evidence_.cable_ma = std::max<uint16_t>(evidence_.cable_ma, 5000);
    }
}
// The PD rows (Pd, PdLow) are planned from the caps of the first attach that hears a list: START's list is provisional (it
// came from a contract the first unit throws away) and an EPR entry rebuilds the tail from the EPR list.
void Runner::replan_pd(const pd::SourceCaps& caps, const Input& now, bool refresh_evidence) {
    if (plan_frozen_) return;
    Input in = now;
    if (!info_rows_) in.epr_info = nullptr;   // the informational EPR list shapes the rows only once it was asked for and heard
    // The PD rows sit between the other units' rows (the vendor modes ahead of them may be final already): those stay as they are,
    // the PD rows are planned again and sorted back into the unit order (stable: each unit keeps its plan order).
    const uint32_t before = layout_sig({steps_.data(), count_});
    size_t kept = 0;
    for (size_t n = 0; n < count_; ++n) if (mode(unit_of(steps_[n])) != Mode::Pd) steps_[kept++] = steps_[n];
    count_ = kept;
    add_floor_ = static_cast<uint8_t>(kept); drop_pd_ = 0;   // the PD rows are this pass: the kept rows stay, the PD drops count anew
    evidence_.plan_dropped = drop_other_;
    for (size_t n = 0; n < n_order_; ++n)
        if (mode(order_[n]) == Mode::Pd) plan_pd_unit(order_[n], caps, opts_, in, [this](const Step& s) { add(s); }, false);
    add_floor_ = 0;
    auto rank = [this](const Step& s) {
        const Unit u = unit_of(s);
        for (size_t k = 0; k < n_order_; ++k) if (order_[k] == u) return k;
        return size_t(n_order_);
    };
    for (size_t i = 1; i < count_; ++i) {
        const Step s = steps_[i];
        const size_t r = rank(s);
        size_t j = i;
        while (j > 0 && rank(steps_[j - 1]) > r) { steps_[j] = steps_[j - 1]; --j; }
        steps_[j] = s;
    }
    if (refresh_evidence) caps_evidence(caps);
    late_pd_ = false; plan_sig_ = caps_sig(caps); epr_grown_ = false;
    const size_t first = pick();
    index_ = first == SIZE_MAX ? count_ : first;   // the rows moved: the cursor follows
    if (layout_sig({steps_.data(), count_}) != before) plan_moved_on();
    record_pd_skips();
}
// The SCP / UFCS rows after the unit's first row (its 5 V handshake, which read the adapter's limits / the source's modes) follow
// those: planned again, once per unit. The first row is the same row either way, and the rows ahead of it keep their place, so the
// cursor stays; only the unit's own block grows or shrinks and the units behind it move. Nothing changes when nothing was read.
// The planning half of replan_fc() (the fresh rows' array, ~460 B), out of line so its frame is gone before the Env calls.
size_t Runner::replan_fc_rows(const Input& in, size_t& first_out) {
    if (plan_frozen_ || !in.fc_caps) return 0;
    const Step& done = steps_[index_];
    if (done.group != Group::Scp && done.group != Group::Ufcs) return 0;
    const Unit u = unit_of(done);
    const uint8_t bit = done.group == Group::Scp ? 1 : 2;
    size_t first = 0;
    while (first < count_ && unit_of(steps_[first]) != u) ++first;
    if (first != index_ || (fc_replanned_ & bit)) return 0;   // only the unit's first row reads the limits
    fc_replanned_ |= bit;
    if (done.group == Group::Scp && in.fc_caps->scp.valid) evidence_.scp_ma = uint16_t(in.fc_caps->scp.max_ma);
    constexpr size_t kMaxFresh = 2 + 3 * ufcs::kMaxCaps;   // 5 V, three levels per mode, the step back to 5 V
    Step fresh[kMaxFresh];
    size_t nf = 0;
    plan_unit(u, nullptr, opts_, in, [&](const Step& s) { if (nf < kMaxFresh) fresh[nf++] = s; });
    size_t end = first;
    while (end < count_ && unit_of(steps_[end]) == u) ++end;
    const size_t tail = count_ - end, new_end = first + nf;
    if (nf == 0) return 0;
    if (new_end + tail > steps_.size()) {   // the table is full: the unit keeps its first plan, and the rows it could not take are counted
        for (size_t n = steps_.size() - tail - first; n < nf; ++n) dropped(fresh[n]);
        return 0;
    }
    // The first row is the same row either way except for the UFCS mode it now names (the baseline is judged in the mode that reaches 5 V).
    bool changed = nf != end - first || fresh[0].pdo != steps_[first].pdo;
    for (size_t n = 1; !changed && n < nf; ++n)
        changed = std::memcmp(&fresh[n], &steps_[first + n], sizeof(Step)) != 0;
    if (!changed) return 0;
    steps_[first].pdo = fresh[0].pdo;
    if (new_end < end) std::copy(steps_.begin() + end, steps_.begin() + count_, steps_.begin() + new_end);
    else std::copy_backward(steps_.begin() + end, steps_.begin() + count_, steps_.begin() + new_end + tail);
    for (size_t n = 1; n < nf; ++n) steps_[first + n] = fresh[n];
    count_ = new_end + tail;
    first_out = first;
    return nf;
}
void Runner::replan_fc(const Input& in) {
    size_t first = 0;
    const size_t nf = replan_fc_rows(in, first);
    if (nf == 0) return;
    plan_moved_on();
    for (size_t n = 1; n < nf; ++n) if (steps_[first + n].verdict == Verdict::Skip) env_.record(steps_[first + n]);
}
// A source can list more PDOs within the attach (UGREEN X865: the SPR AVS APDO comes with the list re-sent after our
// Sink_Capabilities_Extended, ~360-390 ms after the first one, i.e. after the 5 V contract is Ready and inside the baseline):
// the rows follow the list in hand until a PD row has run.
void Runner::regrow_plan(const pd::SourceCaps& caps, const Input& in) {
    if (late_pd_ || !caps.valid || caps_sig(caps) == plan_sig_) return;
    if (count_rows(kPdUnits, kRan)) return;
    replan_pd(caps, in, true);
}
// A source that announces its list again mid-run (pattern budget-reannounce-mid-run: a shared-port splitter re-splitting its budget,
// Anker 2-way behind a Baseus 140 W, 20 V dropped while 15 V stayed at a higher current; also reannounce-after-cable-discovery, Baseus
// 70 W after the SOP' cable query, CUKTECH C1 after the Xiaomi auth with an APDO inserted ahead of ours; or the splitter's re-split
// delivered as a COMPLETE EPR_Source_Capabilities, 2026-11-09 run A6). Same wire revision and none of the excluded cases (VBUS dark,
// no list back within kCapsReturnMs, the preauth_tail window, the K2's own EPR entry (epr_stage_ == 2) or a partial EPR chunk): the
// list is re-planned PER ROW instead of the unit ending as "offers changed":
//  - no PD row has run yet: the PD rows are planned again from the new list (replan_pd, extra APDOs get rows);
//  - a Pending row the new list still offers takes its new slot and PDO word; a row it no longer offers (type or voltage range gone,
//    a lower current, a dropped PDO, EPR without the EPR bit in PDO1) is skipped as Withdrawn ("withdrawn by source"), not
//    CapsChanged, and the unit goes on against the new list; a row a withdrawn PDO comes back for is Pending again ("back"), as long
//    as its unit has not ended;
//  - the row in flight: if its voltage (fixed) or target (PPS/AVS range) is still offered, it is RESTARTED at the new slot and
//    current word once the list has settled (rule 1/2: no Request until kListSettleMs unchanged; the restart is not a try -
//    flight_restart_, sent by poll_impl); if not offered, it ends as withdrawn and is released to 5 V (the sink's single-Request
//    gate serialises that release).
// A list that places no PD row of the RUNNING unit at all (pending or in flight) is a re-split like the others (2026-11-17,
// Anker 2-way splitter: every pending row gone after the 9 V row): every such row is withdrawn, the re-split is counted, and the
// unit stays open - next() holds it for kWithdrawnWaitMs for the offer to return, then closes it with the rows Withdrawn. Another
// wire revision and no list back within kCapsReturnMs stay CapsChanged (the caller's check below), as before.
// Only rows of the running unit (unit_of(s) == unit_) may be withdrawn here or counted as placeable (review 2026-11-09):
// a re-announce during the Pd unit must not withdraw the PdLow rows for good. Their pending rows are re-queued silently
// when the list still offers them, so they are not stale when their unit starts; the running unit's own rows are re-placed
// at their unit's start by this same pass (the sig guard below only skips the full re-plan, not the per-row pass).
// The re-plan is COUNTED (revision_, plan_changed(), Evidence::rebalanced, the replan log) only when a row was withdrawn,
// came back or moved slot - never on a re-announce that changes nothing for the plan (cable discovery before the first
// row, a current-only raise such as the Xiaomi post-auth 5 -> 6 A, the pre-auth short list): a word-only change still
// refreshes the row's PDO word (a fixed offer whose current dropped runs at the new, lower word).
// A list the source gave again because the K2 left (or entered) EPR mode, equal to the one it held for kListSettleMs in this attach, to
// the EPR list it had just given in SPR mode, or to the SPR list it gave both before its Xiaomi chain and as the answer behind it (attach_ask). A list
// that changed by itself (a splitter alternates two), one that differs, one after a reset and one of an unfinished Xiaomi chain settle
// in full, and a differing list forgets the one held before it on that side.
bool Runner::known_return(const Input& in, const pd::SourceCaps& caps) {
    if (state_ == State::Detach) { forget_lists(); return false; }
    if (!caps.valid) { hand_sig_ = 0; return false; }
    if (caps.epr_partial) return false;
    const uint32_t sig = caps_sig(caps);
    const bool preauth = in.pd.xiaomi_svid && !in.pd.xiaomi_authed;
    uint32_t& held = known_sig_[caps.epr];
    if (sig == hand_sig_) {
        if (in.now - hand_ms_ >= kListSettleMs && !preauth) held = sig;
        return false;
    }
    const bool ours = caps.epr != hand_epr_ && (caps.epr ? in.pd.epr_mode : in.pd.epr_left);
    // the entry's list is, word for word, the answer to the EPR_Get_Source_Cap this attach sent right before it
    const bool answered = caps.epr && epr_stage_ == 2 && info_ == 3 && info_ready(in) && in.epr_info->epr && !in.epr_info->epr_partial && caps_sig(*in.epr_info) == sig;
    const bool known = ours && (sig == held || answered) && !preauth;
    held = known ? sig : 0;   // the answered list came twice, word for word: it need not be held for kListSettleMs to be known at the next entry
    hand_sig_ = sig; hand_ms_ = in.now; hand_epr_ = caps.epr;
    return known;
}
void Runner::follow_list(const pd::SourceCaps& caps, const Input& in) {
    // A COMPLETE EPR_Source_Capabilities outside the K2's own EPR entry/exit (epr_stage_ == 2) is a re-announce like any
    // other (2026-11-09, run A6); only a partial chunk stays excluded.
    if (mode_ != Mode::Pd || late_pd_ || !caps.valid || caps.epr_partial || epr_stage_ == 2 ||
        caps.spec_rev != evidence_.wire_rev) return;
    if (in.vbus_mv >= 0 && in.vbus_mv < 1000) return;   // VBUS dark: excluded, the source is not announcing a budget
    // Where the list in hand offers a row: on an EPR list the EPR rows (pos >= 8) are placed on its positions 8+ like any
    // other row; on an SPR list an EPR row stays valid while PDO 1 still carries the EPR bit (the entry is made when the
    // row asks), else it is withdrawn.
    const auto offer_at = [&](const Step& s) -> int {
        return s.pos >= 8 ? (caps.epr ? find_offer(caps, s) : (epr_capable_caps(caps) ? 0 : -1)) : find_offer(caps, s);
    };
    bool started = false;
    for (const auto& s : steps()) {
        if (mode(unit_of(s)) != Mode::Pd) continue;
        if (s.verdict != Verdict::Pending && s.verdict != Verdict::Skip) started = true;
    }
    // An SPR list that still offers EPR, after the K2 entered EPR and heard the EPR list (epr_proof_), is the source's re-announce
    // after a Hard Reset that dropped EPR mode (Baseus 140 W on its own cable, 2026-11-17: no EPR_Request in time, the row went back to
    // pending): the plan built from the EPR list stays - planned from this list it would lose every EPR row as "not offered".
    if (!started && !plan_frozen_ && epr_stage_ == 0 && !(epr_proof_ && !caps.epr && epr_capable_caps(caps))) {
        if (caps_sig(caps) != plan_sig_) replan_pd(caps, in, true);   // no PD row has run yet: plan again from the new list
        return;
    }
    if (caps_sig(caps) == plan_sig_) {
        // The same list as the last re-plan: still run the per-row pass when a pending row of the RUNNING unit is
        // misplaced - its unit just started after a re-announce during another unit, and only the running unit's rows
        // are re-planned (review 2026-11-09). Otherwise nothing can change: leave the rows to the caller's check.
        bool stale = false;
        for (const auto& s : steps()) {
            if (s.verdict != Verdict::Pending || unit_of(s) != unit_ || mode(unit_of(s)) != Mode::Pd || is_mi_chain(s)) continue;
            const int at = offer_at(s);
            if (at < 0 || (s.pos < 8 && (size_t(at) != s.pos - 1u || caps.pdos[static_cast<size_t>(at)].raw != s.pdo))) { stale = true; break; }
        }
        if (!stale) return;
    }
    // The preauth_tail window (pattern preauth-list-after-reset): rows above a cut-short list are tolerated, not withdrawn, while
    // the source's chain re-runs.
    bool tail_wait = false;
    preauth_tail(in, tail_wait);
    // A list that places no row of the running unit at all is a re-split like any other (2026-11-17, Anker 2-way splitter: every
    // pending row gone after the 9 V row): its rows are withdrawn below, the unit stays open and next() waits for the offer.
    Step* flight0 = index_ < count_ && steps_[index_].verdict == Verdict::Running && mode(unit_of(steps_[index_])) == Mode::Pd
                       ? &steps_[index_] : nullptr;
    unsigned follow = 0, withdrawn = 0, back = 0;
    bool moved = false;       // any change, a refreshed PDO word included: the evidence follows the list
    bool plan_moved = false;  // a row was withdrawn, came back or moved slot: the plan itself changed
    const auto withdraw = [this](Step& s) { record_skip(s, Reason::Withdrawn); };
    // The row in flight first: its offer is looked up by voltage / range anywhere on its side of the SPR / EPR boundary,
    // not at the slot it asked - an offer that only moved slot re-queues the row (it finishes at the new slot), only an
    // offer that is gone ends it as withdrawn and releases to 5 V (the sink's single-Request gate serialises that release).
    Step* flight = flight0;
    if (flight) {
        Step& s = *flight;
        const int at = offer_at(s);
        if (at < 0) { finish(in, Verdict::Skip, Reason::Withdrawn); ++withdrawn; moved = plan_moved = true; flight = nullptr; }
        else if (s.pos >= 8 && !caps.epr) {
            ++follow;   // an EPR row of an SPR list that still offers EPR: the entry is made when the row asks
        } else {
            const uint32_t raw = caps.pdos[static_cast<size_t>(at)].raw;
            if (s.pos != at + 1) plan_moved = true;   // only a slot move changes the plan
            if (s.pos != at + 1 || s.pdo != raw) {
                take_offer(s, at, raw, in); moved = true;
                flight_restart_ = true;   // rule 2: restart the row in flight at the new slot / current word (not a try)
            }
            ++follow;
        }
    }
    const Step* flight_row = index_ < count_ ? &steps_[index_] : nullptr;   // index_ may be count_: no &steps_[count_]
    for (auto& s : std::span<Step>(steps_.data(), count_)) {
        if (mode(unit_of(s)) != Mode::Pd || &s == flight || is_mi_chain(s)) continue;   // the chain row has no offer to follow
        if (s.verdict == Verdict::Pending || s.verdict == Verdict::Running) {
            if (unit_of(s) != unit_) {
                // Another PD unit's row: never withdrawn here and never counted. Re-queue it silently when the list
                // still offers it, so it is not stale when its own unit starts.
                if (s.pos < 8) {
                    const int at = find_offer(caps, s);
                    if (at >= 0 && (s.pos != at + 1 || s.pdo != caps.pdos[static_cast<size_t>(at)].raw))
                        take_offer(s, at, caps.pdos[static_cast<size_t>(at)].raw, in);
                }
                continue;
            }
            if (s.pos >= 8) {
                if (!caps.epr) {
                    if (epr_capable_caps(caps)) continue;   // an EPR row of an SPR list that still offers EPR: the entry is made when the row asks
                    withdraw(s); ++withdrawn; moved = plan_moved = true; continue;
                }
                const int at8 = find_offer(caps, s);
                if (at8 >= 0) {
                    const uint32_t raw = caps.pdos[static_cast<size_t>(at8)].raw;
                    if (s.pos != at8 + 1) plan_moved = true;
                    if (s.pos != at8 + 1 || s.pdo != raw) { take_offer(s, at8, raw, in); moved = true; }
                    ++follow;
                } else { withdraw(s); ++withdrawn; moved = plan_moved = true; }
                continue;
            }
            const int at = find_offer(caps, s);
            if (at >= 0) {
                const uint32_t raw = caps.pdos[static_cast<size_t>(at)].raw;
                if (s.pos != at + 1) plan_moved = true;   // a slot move is a plan change
                if (s.pos != at + 1 || s.pdo != raw) { take_offer(s, at, raw, in); moved = true; }
                ++follow;
            } else if (s.pos > caps.num_pdos && tail_wait) {
                continue;   // the preauth tail: tolerated while the chain re-runs
            } else {
                withdraw(s); ++withdrawn; moved = plan_moved = true;
            }
        } else if (s.verdict == Verdict::Skip && s.reason == Reason::Withdrawn && &s != flight_row && unit_of(s) == unit_) {
            // A PDO that came back: the row is pending again (its unit has not ended).
            if (revive_withdrawn_row(s, caps, in)) { ++back; moved = plan_moved = true; }
        }
    }
    plan_sig_ = caps_sig(caps);
    if (back) wd_wait_ = false;   // an offer came back: a later re-split gets its own wait
    if (moved) caps_evidence(caps);   // the evidence follows the list only when a row actually moved (an EPR exit keeps EprTable)
    if (plan_moved) note_replan(follow, withdrawn, back);
}
Reason Runner::start(const pd::SourceCaps& caps, Options o, Input in, bool confirmed) {
    o.selected &= kAllAlgorithms;
    epr_proof_ = in.epr_proof = false;
    const Reason denied = refusal(o, in, busy(), confirmed);
    if (denied != Reason::None) {
        if (!run_id_) {
            if (reason_ != denied) ++revision_;
            reason_ = denied;
            refusal_mv_ = uint16_t(std::clamp(in.vbus_mv, 0, 65535));
        }
        return denied;
    }
    ++run_id_; ++revision_;
    info_ = 0; info_rows_ = false;
    o.units = resolve(o);
    opts_ = o;
    K2LOG("[CT] legacy tune quiet=%ums steady=%ums first=%ums gap=%ums hold=%ums chain=%u accp=%u\n", unsigned(legacy_tune(LegacyKnob::QuietMs)),
          unsigned(legacy_tune(LegacyKnob::SteadyMs)), unsigned(legacy_tune(LegacyKnob::FirstWaitMs)), unsigned(legacy_tune(LegacyKnob::GapMs)),
          unsigned(legacy_tune(LegacyKnob::HoldMs)), unsigned(legacy_tune(LegacyKnob::Chain)), unsigned(legacy_tune(LegacyKnob::AccpExit)));
    n_order_ = o.units.n; order_ = o.units.u;
    build(caps, o, in);
    evidence_ = {};
    evidence_.plan_dropped = static_cast<uint8_t>(std::min(255, drop_pd_ + drop_other_));
    evidence_.selected = o.selected; evidence_.session = in.session; evidence_.dpdm = in.lines;
    evidence_.monitor_mv = std::min<uint32_t>(in.cap_mv, 65535); evidence_.cable_mv = used_cable_mv(in);
    evidence_.cable_ma = used_cable_ma(in);
    evidence_.reported = in.reported;
    evidence_.flags = (in.reported.valid ? Rmdo : 0) | (in.cable_observed ? PhysicalCable : 0) | (in.spoof_on ? SpoofOn : 0);
    caps_evidence(caps);
    // The PD tail is provisional (replan_pd) and the EPR rows need an entry first: their skips are journaled when the plan is final.
    late_pd_ = has_unit(o.units, Unit::Pd) || has_unit(o.units, Unit::PdLow);
    // EPR entry is wanted when the source may offer EPR rows it has not announced yet: no list at START, or an EPR-capable SPR list.
    // The Pd attach decides between the entry (a cable that can carry it) and the informational list only (a cable that cannot).
    epr_stage_ = (o.selected & (bit(Algorithm::Epr) | bit(Algorithm::EprAvs))) && late_pd_ &&
                 (!caps.valid || (!caps.epr && epr_capable_caps(caps))) ? 3 : 0;
    pd_skips_recorded_ = !late_pd_; pd_skips_held_ = false;
    for (size_t n = 0; n < count_; ++n) if (steps_[n].verdict == Verdict::Skip && (mode(unit_of(steps_[n])) != Mode::Pd || pd_skips_recorded_)) env_.record(steps_[n]);
    resumed_ = 0; reattach_ = 0; reattach_planned_ = false; loaded_ = false; plan_frozen_ = false;
    reset_run_state();
    selfpwr_ = in.self_powered; held_ = false; jwait_ms_ = 0;
    mark_link(in);
    ceiling_done_ = false; ceil_ms_ = ceil_stop_ms_ = ceil_low_ms_ = 0; ceil_why_ = 0;
    unit_time_.fill(0); time_ms_ = 0; time_pending_ = true;
    dark_wait_.reset(in.no_cc);   // a port with no CC does not go dark: the first detach is the short one too
    no_cc_ = in.no_cc; port_free_ = in.no_cc && in.rd_off; first_detach_ = true;
    rough_ = !in.start_ms; up5_ = false; rough_hr_ = link_resets(in.pd);   // START's attach: only one the page followed from its beginning is known to be plain
    own_rel_ = false; reann_ = 0;
    pre_ms_ = 0; retries_ = epr_tries_ = 0; settle_ms_ = settle_until_ = 0; auth_open_ = false;
    xiaomi_seen_ = xiaomi_reset_ = x_svid_ = x_authed_ = false; tail_at_ = 0; hr_count_ = link_resets(in.pd);
    last_ms_ = phase_ms_ = in.now; sag_cut_ = sag_open_ = false; busy_retry_at_ = 0;
    if (in.start_ms && !selfpwr_ && !in.one_wire) { keep_ms_ = in.now - in.start_ms; attach_key_ = attach_key(in, caps); }
    stable_ = in.safe5_ms != 0 && !selfpwr_; stable_ms_ = in.now - in.safe5_ms;   // the steady 5 V START saw before the run
    reason_ = Reason::None; refusal_mv_ = 0;
    probe_ = (has_unit(o.units, Unit::Pd) || has_unit(o.units, Unit::PdLow)) ? Probe::Pending : Probe::Off;
    state_ = State::Baseline;
    // An already elevated source is not safe to take over blindly. A reading inside a dip is the fall of a port cut: the Baseline waits for
    // the comeback (bounded, see kDipMinMv) instead of ending the run before it began.
    dip_open_ = dip_reading(in.vbus_mv); dip_ms_ = in.now; dip_back_ = false; dips_ = 0;   // a START inside the dark has its clock from now
    if (!safe5(in.vbus_mv) && !dip_reading(in.vbus_mv)) { unsafe(Reason::Release, false); return reason_; }
    return Reason::None;
}
// The level the rail starts the row from: a row in the live session of the one before it (a retarget) starts at the last passed row of
// its group; any other row opens its own session, which begins at the 5 V default.
static int rail_start_mv(std::span<const Step> steps, size_t index) {
    if (index >= steps.size() || !steps[index].continuous) return 5000;
    for (size_t n = index; n-- > 0;) {
        if (steps[n].group != steps[index].group) break;
        if (steps[n].verdict == Verdict::Pass) return int(steps[n].mv);
    }
    return 5000;
}
PassBand step_band(std::span<const Step> steps, size_t index) {
    return index < steps.size() ? pass_band(steps[index], 0, rail_start_mv(steps, index)) : PassBand{};
}
PassBand Runner::band_now() const {
    if (index_ >= count_) return {};
    Step s = steps_[index_];
    return pass_band(s, from_mv_, rail_start_mv({steps_.data(), count_}, index_));
}
bool Runner::band_ok(const Step& s, const Input& in, uint32_t gap) {
    if (!averages_band(s)) {
        // The SCP 4.5 V row sits below the 5 V an unloaded output stays at, so VBUS alone cannot prove it: the adapter's own readback
        // must agree with the request whenever the session has read it.
        if (s.group == Group::Scp && s.mv == 4500 && in.fc_adapter_mv > 0 && std::abs(in.fc_adapter_mv - 4500) > 150) return false;
        return in_pass_band(s, in.vbus_mv, from_mv_, rail_start_mv({steps_.data(), count_}, index_));
    }
    if (gap > 250) band_.clear();   // missing samples cannot be averaged across
    const int level = int(s.mv);
    if (in.vbus_mv < 0 || std::abs(in.vbus_mv - level) * 100 > level * int(kBandGrossPct)) { if (!between_) band_.clear(); return false; }
    if (!between_) band_.add(in.vbus_mv, gap);   // the mean stays one of the ticks' samples
    return in_pass_band(s, band_.mean());
}
// pattern output-capped-below-advertised: follow the output of a programmable row whose contract is live (see kPlateauMs).
// The steady level is tracked whatever it is: capped() reads it only above kCappedFloorMv, floored() only for a low row.
// renewing: the sink re-requests the row's own level (the PPS keep-alive, every kPpsKeepAliveMs): `ready` drops between its Request
// and PS_RDY, and that window keeps the plateau while VBUS stays on it, for at most kPlateauRenewMs (a Request that stays unanswered
// longer restarts it, and ends the row through the paths of its own). A gap, a VBUS excursion or a level change still restart it.
void Runner::track_plateau(const Input& in, bool ready, bool renewing, uint32_t gap) {
    const int tol = std::max(100, int(plat_mv_) / 100);
    if (gap > 250 || in.vbus_mv < 0) { plat_mv_ = 0; plat_nr_ms_ = 0; return; }
    if (!ready) {
        if (renewing && plat_mv_ && std::abs(in.vbus_mv - int(plat_mv_)) <= tol && plat_nr_ms_ + gap <= kPlateauRenewMs) {
            plat_nr_ms_ = static_cast<uint16_t>(plat_nr_ms_ + gap);
            return;
        }
        plat_mv_ = 0; plat_nr_ms_ = 0; return;
    }
    plat_nr_ms_ = 0;
    if (!plat_mv_ || std::abs(in.vbus_mv - int(plat_mv_)) > tol) {
        plat_mv_ = static_cast<uint16_t>(std::min(in.vbus_mv, 65535)); plat_ms_ = in.now;
    }
}
bool Runner::capped(const Step& s, const Input& in, bool ready) const {
    if (!ready || s.group != Group::Pd || s.hunt || !(bit(s.algorithm) & kPpsAlgorithms)) return false;
    const int v = in.vbus_mv;
    if (v < kCappedFloorMv || v >= int(s.mv)) return false;
    if (plat_mv_ && in.now - plat_ms_ >= kPlateauMs) return true;
    int top = 0;   // the highest level a passed PD row of the run measured: a stall at it is that converter's ceiling
    for (size_t n = 0; n < count_; ++n) {
        const auto& o = steps_[n];
        if (o.group == Group::Pd && o.verdict == Verdict::Pass && o.measured_mv < s.mv) top = std::max<int>(top, o.measured_mv);
    }
    return top >= kCappedFloorMv && std::abs(v - top) * 100 <= top;
}
// The mirror of capped(), for the low edge (PdLow): a low programmable row whose contract is live but whose output
// sits steady ABOVE the band ceiling - the source cannot regulate below its floor (it advertises 3.3 V, holds 5 V).
bool Runner::floored(const Step& s, const Input& in, bool ready) const {
    if (!ready || !low_programmable(s) || s.hunt) return false;
    const int v = in.vbus_mv;
    if (v < 0 || v <= pd::programmable_ceiling_mv(int(s.mv))) return false;
    return plat_mv_ && std::abs(v - int(plat_mv_)) <= std::max(100, int(plat_mv_) / 100) && in.now - plat_ms_ >= kPlateauMs;
}
// The Request a PD row sends now: the sweep row its current point, every other row its own target.
pd::Choice Runner::pd_choice(const Step& s) const {
    return {s.pos, is_sweep(s) ? sweep_mv_ : s.mv, s.ma, false};   // never an over-ask
}
void Runner::request(const Input& in) {
    auto& s = steps_[index_];
    // The Xiaomi chain row requests nothing: it waits (at 5 V, asked again at the next poll) while the chain is still running, then
    // reads its outcome and plans the modes it unlocked.
    if (is_mi_chain(s)) {
        if (mi_chain_wait(in)) { state_ = State::Baseline; stable_ = true; stable_ms_ = in.now - 500; pre_ms_ = 0; return; }
        mi_latch(in); return;
    }
    cut_start_ms_ = cut_back_ms_ = 0; row_hi_ = 0;   // the cut clocks of a row start with its request (track_cut)
    const bool no_qc2 = is_qc3_sweep(s) && s.pdo && qc3_sweep_top(in, s);
    const auto limit = limit_reason(s.mv, in, s.algorithm);
    // A PD row above 5 A (a 6.25 A APDO's full-current row, a Xiaomi 6 A mode) needs a cable vouched for above 5 A.
    const bool over5 = s.group == Group::Pd && s.ma > 5000 && over5_cable_ma(in) <= 5000 && !(in.one_wire && is_mi_mode(s)) &&
                       !(s.ma <= fixed_ma(in) && fixed_row(s.pdo));
    // Light: the backstop behind the planner. Whatever a replan left in the plan, no PD Request goes out and a legacy row asks at 5 V only.
    const bool light = opts_.level == Level::Light && (s.group == Group::Pd || s.mv != 5000);
    const bool blind = is_fc_sweep(s) && !s.pdo;   // a legacy sweep's placeholder: the adapter's limits were never read, nothing to sweep
    if (light || blind || no_qc2 || limit != Reason::None || over5 || (is_epr(s.algorithm) && !epr_cable(in))) {
        s.verdict = Verdict::Skip;
        s.reason = light ? (s.group == Group::Pd ? Reason::Advertised : Reason::LightLevel) : blind ? Reason::NoOffer : no_qc2 ? Reason::NoQc2Level :
                   limit == Reason::None ? Reason::CableLimit : limit;
        s.detail = is_fc_sweep(s) ? kDetailSweep :
                   s.reason == Reason::OverCap && is_epr(s.algorithm) ? monitor_detail(in.cap_mv) : uint8_t(0);
        env_.record(s);
        // A skipped step must not leave a contract held: hand it back and wait for vSafe5V.
        if (pd_owned_ || fc_owned_) { release(in, false); return; }
        next(in); return;
    }
    // No row passes on VBUS alone. 5 V is what every source gives by default, so a 5 V row proves nothing until the
    // engine has the charger's own answer (QC: the D+/D- short opening; VOOC/UFCS/VIVO/FCP/SCP: frames back).
    // The marker below names this row by its place in the journal's section files: with the plan's shape not yet on flash (a replan
    // is being written one file per tick) the row waits in the Baseline, the contract at 5 V. Only a request that starts a contract
    // waits: a chained retarget is already in one and has its marker covered by the file written before it.
    if (s.mv > 5000 && !pd_owned_ && !fc_owned_ && !env_.journal_ready()) {
        if (!jwait_ms_) jwait_ms_ = in.now | 1u;
        state_ = State::Baseline; stable_ = true; stable_ms_ = in.now - 500; pre_ms_ = 0;   // asked again at the next poll
        return;
    }
    if (jwait_ms_) { env_.journal_waited(in.now - jwait_ms_); jwait_ms_ = 0; }
    hot_ = false; busy_retry_at_ = 0; early_ = Early::Off;
    s.verdict = Verdict::Running;
    if (is_sweep(s)) sweep_begin(s, in);   // the sweep starts at the APDO's first point
    if (s.mv > 5000) env_.phase(Phase::Request, index_);   // journal marker BEFORE anything above 5 V
    phase_ms_ = in.now; stable_ = false; resets_ = link_resets(in.pd); band_.clear(); plat_mv_ = 0; plat_nr_ms_ = 0; from_mv_ = std::max(in.vbus_mv, 0);
    a_band_ms_ = top_ms_ = 0;
    climb_mv_ = 0;
    row_accepted_ = row_ps_rdy_ = false; row_max_ma_ = 0;   // the needs-load latch is per Request (a retry starts it again)
    row_timing_ = 0; row_ps_rdy_ms_ = 0;
    state_ = State::Requesting;
    if (s.group == Group::Pd) {
        pd_owned_ = true;
        // Restart rules, rule 1 (settle first): no Request until the list in hand has been unchanged for kListSettleMs.
        // The park rides the Busy-retry path below (busy_retry_at_); the row's own timeout bounds the wait, and the
        // restart is not a try (tries is set only in finish(), from source failures).
        if (!list_settled(in.now)) { busy_retry_at_ = list_ms_ + kListSettleMs; return; }
        send_pd_request(in, s, false);
    } else {
        // An SCP row joins the kept or live session of the row before it (scp_next picked it): same session, no release in between.
        const bool chained = s.group == Group::Scp && s.ma > 0 && legacy_tune(LegacyKnob::Chain) >= 1 && (in.fc_held || in.fc_state == fc::State::Active);
        const bool retarget = fc_owned_ && (s.continuous || chained);
        if (!race_seen_ && mode_ == Mode::Legacy) { race_seen_ = true; race_fast_ = silent_ && in.pd_quiet_ms < kLegacyQuietMs; race_idx_ = index_; }
        fc_owned_ = true;
        if ((s.group == Group::Scp || s.group == Group::Fcp) && s.mv != 5000) accp_level_ = rough_ = lx_long_ = true;
        const bool join = fc_join_;
        fc_join_ = false;
        auto err = join ? env_.join_fc(proto(s.group), s.mv, s.ma) : env_.request_fc(proto(s.group), s.mv, retarget, s.ma);
        if (join && err != fc::Fail::None) err = env_.request_fc(proto(s.group), s.mv, false, s.ma);   // not joinable: its own session
        if (err != fc::Fail::None) finish(in, Verdict::Fail, Reason::Request, static_cast<uint8_t>(err));
        else if (s.group == Group::Scp && legacy_tune(LegacyKnob::Chain) >= 1) {
            bool more = false;   // a later SCP row of the unit still wants the session
            for (size_t n = index_ + 1; n < count_; ++n) more = more || (steps_[n].group == Group::Scp && steps_[n].verdict == Verdict::Pending);
            more = more || is_scp_sweep(s);   // a point the adapter does not take must leave the session held for the next point
            env_.fc_keep(more);
        } else if (s.group == Group::Qc3Plus && legacy_tune(LegacyKnob::Chain) >= 2) {
            env_.fc_keep(qc3b_waits());   // a "no QC3+" end keeps the lines for the Class B rows
        }
    }
}
// The row leaves the plan (the rows after it move up; the cursor is picked again by the caller).
void Runner::drop_row(size_t i) {
    if (i >= count_) return;
    for (size_t n = i + 1; n < count_; ++n) steps_[n - 1] = steps_[n];
    steps_[--count_] = {};
    plan_moved_on();
}
// Room for one more row at `at`: the rows from there move down one place (the inverse of drop_row).
bool Runner::insert_row(size_t at, const Step& s) {
    if (at > count_) return false;
    if (count_ >= kMaxSteps) { dropped(s); return false; }
    for (size_t n = count_; n > at; --n) steps_[n] = steps_[n - 1];
    steps_[at] = s; ++count_;
    plan_moved_on();
    return true;
}
// The Xiaomi chain row's turn (request()): how the chain ended, and the modes it unlocked, each as a row right behind this one. The
// list before is the one the sink kept when the chain finished (XiaomiTrace::pre), the list after is the one in hand (caps_now_,
// re-announced after the chain: mi_chain_wait gave it kXiaomiReannounceMs). A mode row asks its PDO at the new level
// (mi_unlock::test_point) through the ordinary request machinery: the cable rule of the full-current rows (used_cable_ma, a spoofed
// identity counts; above 5 A over5_cable_ma) and the voltage limits decide whether it can go out, else it is a skip that says why.
void Runner::mi_latch(const Input& in) {
    const pd::XiaomiTrace* t = in.xm;
    // The sink forgets the chain with a Hard Reset: the run's own record from before it stands in for the SVID.
    const bool svid = in.pd.xiaomi_svid || x_svid_ || xiaomi_seen_;
    const bool authed = in.pd.xiaomi_authed && t && t->authed;
    const uint8_t code = mi_unlock::chain_code(svid, authed, t ? t->last_step : uint8_t(0), authed ? t->finish : uint8_t(0));
    evidence_.mi_chain = code; evidence_.mi_n = 0;
    {
        auto& s = steps_[index_];
        s.verdict = mi_unlock::chain_done(code) ? Verdict::Pass : Verdict::Skip;
        s.reason = Reason::MiChain; s.detail = code;
        env_.record(s);
    }
    if (authed && t->n_pre && caps_now_.valid && !caps_now_.epr) {
        std::array<uint32_t, mi_unlock::kSprSlots> now{};
        const size_t n = std::min<size_t>({caps_now_.num_pdos, caps_now_.pdos.size(), now.size()});
        for (size_t i = 0; i < n; ++i) now[i] = caps_now_.pdos[i].raw;
        const auto d = mi_unlock::diff({t->pre.data(), std::min<size_t>(t->n_pre, t->pre.size())}, {now.data(), n});
        size_t at = index_ + 1;
        for (const auto& m : d.view()) {
            const pd::Pdo p = pd::decode_pdo(m.after);
            const auto pt = mi_unlock::test_point(m.after);
            Step r; r.group = Group::Pd; r.hunt = true; r.pos = m.pos; r.pdo = m.after; r.mv = pt.mv; r.ma = pt.ma;
            r.algorithm = p.type == pd::PdoType::Pps ? Algorithm::Pps : p.type == pd::PdoType::Avs ? Algorithm::SprAvs : Algorithm::Pd3Fixed;
            r.avs = p.type == pd::PdoType::Avs;
            const Reason limit = limit_reason(r.mv, in, r.algorithm);
            // A one-wire cable nobody can read (user 2026-12-17, Q3): the unlocked mode runs at its offered level (no load).
            const unsigned cable = in.one_wire ? r.ma : r.ma > 5000 ? over5_cable_ma(in) : used_cable_ma(in);
            if (opts_.level == Level::Light) { r.verdict = Verdict::Skip; r.reason = Reason::Advertised; }
            else if (limit != Reason::None) { r.verdict = Verdict::Skip; r.reason = limit; }
            else if (!r.ma || r.ma > cable) { r.verdict = Verdict::Skip; r.reason = Reason::CableLimit; }
            if (!insert_row(at, r)) break;
            evidence_.mi[evidence_.mi_n++] = m;
            if (r.verdict == Verdict::Skip) env_.record(steps_[at]);
            ++at;
        }
    }
    if (pd_owned_ || fc_owned_) { release(in, false); return; }
    next(in);
}
const mi_unlock::Mode* Runner::mi_mode(const Step& s) const {
    if (!is_mi_mode(s)) return nullptr;
    for (size_t n = 0; n < evidence_.mi_n; ++n) if (evidence_.mi[n].pos == s.pos && evidence_.mi[n].after == s.pdo) return &evidence_.mi[n];
    for (size_t n = 0; n < evidence_.mi_n; ++n) if (evidence_.mi[n].pos == s.pos) return &evidence_.mi[n];
    return nullptr;
}
uint32_t Runner::hold_ms() const {
    const uint32_t h = legacy_tune(LegacyKnob::HoldMs);
    if (index_ >= count_ || steps_[index_].group != Group::Pd) return h;
    return std::max(h, kHoldFloorMs);   // the capture of a PD row needs its floor
}
// A D+/D- row's evidence before its full hold is over. A 5 V row proves the handshake (the engine is Active), not a level: kLegacyHold5vMs
// once VBUS never left the 5 V it started from; a QC3 row, or a UFCS / SCP row asked outside vSafe5V, that came back to 5 V is a level like
// the raised ones. A raised row: kLegacyHoldRaisedMs in the band, the last 100 ms of it flat (the engine calls a
// rail active while it still climbs, 10.4 V on the way to 12 V). A port that cut its output in this run keeps the whole hold
// (port_cut_: the restart an SCP / FCP session's own exit brings is not such a cut).
bool Runner::legacy_proven(const Step& s, const Input& in) const {
    if (s.group == Group::Pd || is_sweep(s) || !stable_ || port_cut_ || cut_dark_ || cut_start_ms_ || legacy_tune(LegacyKnob::HoldMs) > kLegacyHoldMs) return false;
    const uint32_t held = in.now - stable_ms_;
    if (s.mv == 5000 && held >= kLegacyHold5vMs && plat_mv_ && std::abs(int(plat_mv_) - from_mv_) <= 100 && row_hi_ - from_mv_ <= 100) return true;
    if (s.mv == 5000 && s.group != Group::Qc3 && ((s.group != Group::Ufcs && s.group != Group::Scp) || pd::is_vsafe5(from_mv_))) return false;
    return held >= kLegacyHoldRaisedMs && walk_steady_.tail_steady(in.now, 100, kLegacyFlatMv, in.vbus_mv);
}
// In front of another PD row: is the 5 V a contract the source said PS_RDY for? Then kPdBackMs of steady vSafe5V is enough, else 500 ms.
// Spr: behind an SPR row, the release's own PS_RDY (SinkStatus::back_at; ps_rdy_at is the row's own). A 5 V PPS row is no exception: the stamp is
// PDO 1's contract and VBUS never moved.
// Exit: the release left EPR mode. Its own PS_RDY came before the Exit and proves nothing here; the source gave its SPR list again (hand_ms_), the sink
// answered it with a second 5 V Request, and that one's PS_RDY counts.
// Own: behind the fixed 5 V row the release asks for nothing, the contract is the row's. Its PS_RDY counts, in front of an EPR entry only.
// A dip after the first 5 V sample, a reset of either side, a list that changed by itself and an EPR list still in hand keep the 500 ms.
Runner::Back5v Runner::back_at_5v(const Input& in) const {
    const auto& pd = in.pd;
    if (!pd_owned_ || fc_owned_ || rel_dip_ || index_ >= count_ || link_resets(pd) != resets_ || !list_settled(in.now) ||
        pd.state != pd::SinkState::Ready || pd.mv != 5000 || pd.epr_mode || hand_epr_) return Back5v::No;
    const auto since = [](uint32_t at, uint32_t from) { return at && int32_t(at - from) >= 0; };
    if (int32_t(hand_ms_ - phase_ms_) >= 0) return pd.epr_left && since(pd.ps_rdy_at, hand_ms_) ? Back5v::Exit : Back5v::No;
    const Step& s = steps_[index_];
    if (!is_epr(s.algorithm) && since(pd.back_at, phase_ms_)) return Back5v::Spr;   // not release_ms_: that one moves when the release is asked again
    return s.pos == 1 && s.mv == 5000 && s.verdict == Verdict::Pass && row_ps_rdy_ && pd.pos == 1 && pd.ps_rdy_at && !pd.ps_rdy_inferred ? Back5v::Own : Back5v::No;
}
// The release of the run's last QC session: no unit follows that needs the 500 ms at 5 V as its D+/D- gap, only the exit and the detach (the
// switching check's Pd attach comes behind those). An attach that set an FCP or SCP level (its exit may restart the port), a cut and a dip keep the 500 ms.
bool Runner::last_qc_back() const {
    return fc_owned_ && !pd_owned_ && !stopping_ && (unit_ == Unit::Qc2 || unit_ == Unit::Qc3 || unit_ == Unit::Qc3Plus) && !lx_long_ && !rel_dip_ && !port_cut_ &&
           !cut_wait_ && !ceiling_pending_ && epr_stage_ != 3 && pick() == SIZE_MAX;
}
// A PD row (not a sweep point) closes on its evidence: its PS_RDY arrived, then VBUS stayed in the band for kPdFlatMs, all of it within
// kPdFlatMv, at a mean within 40 mV or 0.3 % of the request. That leaves out an output that still slews behind an early PS_RDY, one that
// ripples and one that sits on a plateau beside its level: they take the whole way (500 ms stable, then the hold). So do a row asked again,
// a list that has not settled, a HoldMs knob above its default, and a level under 5 V, where a source may latch off up to a second in.
bool Runner::pd_proven(const Step& s, const Input& in) {
    if (s.group != Group::Pd || is_sweep(s) || s.mv < 5000 || !stable_) { flat_.clear(); return false; }
    if (stable_ms_ == in.now) flat_.clear();
    if (between_) return false;   // its samples and its verdict are the ticks'
    flat_.add(in.now, in.vbus_mv, kPdFlatMv);
    const int mean = flat_.mean();
    if (in.now - flat_.since < kPdFlatMs || std::abs(mean - int(s.mv)) > std::max(40, int(s.mv) * 3 / 1000) || !row_ps_rdy_ ||
        (row_timing_ & PsRdyInferred) || pd_retry_ == index_ || !list_settled(in.now) || legacy_tune(LegacyKnob::HoldMs) > kLegacyHoldMs)
        return false;
    band_.clear(); band_.add(mean, 0);   // the row records this level: the band's own mean still trails the ramp
    return true;
}
uint32_t Runner::hold_left_ms(uint32_t now) const {
    return state_ == State::Holding ? hold_ms() - std::min(hold_ms(), now - phase_ms_) : 0;
}
// The SCP rows a row's end rules out, as the level they lie above (-1: none). Acked and flat: every raise. Set not taken above the
// 8-bit set's top: the other rows on the 16-bit set (the FH22 stores it and never applies it); the 8-bit rows still run.
int Runner::scp_rows_ruled_out(const Step& s, Verdict v, uint8_t detail) {
    if (v == Verdict::Fail && s.mv > 5000 && detail == uint8_t(fc::Fail::NoChange)) return 5000;
    if (v == Verdict::Skip && s.mv > accp::kScpMaxMv8 && detail == uint8_t(fc::Fail::SetIgnored)) return accp::kScpMaxMv8;
    return -1;
}
void Runner::skip_group_rows(Group g, int above_mv, uint8_t detail, Reason r) {
    for (size_t n = 0; n < count_; ++n) {
        auto& o = steps_[n];
        if (o.verdict != Verdict::Pending || o.group != g) continue;
        if (is_fc_sweep(o) && o.pdo && above_mv >= 0) {   // the sweep keeps its points up to the ruled-out level
            const unsigned lo = o.pdo & 0xFFFFu, hi = std::min<unsigned>(o.pdo >> 16, unsigned(above_mv) / ctsweep::kStepMv * ctsweep::kStepMv);
            if (hi >= lo) { o.pdo = scp_sweep_word(lo, hi); env_.amend(o); continue; }
        }
        if (o.mv <= above_mv && !is_fc_sweep(o)) continue;
        record_skip(o, r, detail);
    }
}
// pattern usb-a-dpdm-open: the DCP check read D+/D- open and the source never spoke PD, so a D+/D- unit that got no reply says nothing about
// the charger. Not while any D+/D- row has passed or failed (the lines carried data), nor on a PD source (the check does not run there).
bool Runner::lines_open_cause(const Input& in) const {
    if (evidence_.dpdm != Lines::Open || evidence_.num_pdos || caps_now_.valid || in.pd_seen_attach) return false;
    return !legacy_row_ran();
}
void Runner::lines_open_sweep() {
    for (size_t n = 0; n < count_; ++n) {
        auto& o = steps_[n];
        if (o.group == Group::Pd || o.group >= Group::Count) continue;
        const bool silent = o.verdict == Verdict::Skip && o.reason == Reason::Request && no_reply(o.group, fc::Fail(o.detail));
        if (o.verdict != Verdict::Pending && !silent) continue;
        record_skip(o, Reason::LinesOpen, static_cast<int>(silent_code(o.group)));
    }
}
void Runner::release(const Input& in, bool stop) {
    stopping_ = stop; early_ = Early::Off;
    if (stop) skip_pending(reason_);
    // Our own D+/D- release of a PD-quiet silent attach: the source's announcement that may follow is its answer to it (own_rel_).
    // Only when the next row rides this attach: before a detach or the run's end an announcement changes nothing (1.5 s saved).
    // A port with no CC at START that never spoke PD has nothing to announce, unless the session wrote an FCP or SCP level (its exit may restart the port).
    own_rel_ = !stop && fc_owned_ && mode_ == Mode::Legacy && silent_ && attached_ && reann_ != 1 && in.pd_quiet_ms >= quiet_ms() && next_rides_attach() &&
               !(no_cc_ && !pd_heard_ && !accp_level_);
    if (own_rel_) own_rel_ms_ = in.now;
    if (fc_owned_) {
        fc_rel_ms_ = in.now ? in.now : 1;
        accp_rel_ms_ = accp_level_ ? fc_rel_ms_ : 0; accp_level_ = false;
    }
    reissue_release(in);
    // Nothing is held and VBUS never left vSafe5V: there is nothing to wait for.
    if (!stop && !pd_owned_ && !fc_owned_ && !hot_ && !recover_ && safe5(in.vbus_mv)) { next(in); return; }   // the sink may refuse and is asked again by poll(); the legacy engine always lets go
    state_ = State::Releasing; phase_ms_ = release_ms_ = in.now; stable_ = false; rel_hr_ = in.pd.hard_resets; dark_ms_ = 0; rel_dip_ = false;
}
void Runner::reissue_release(const Input& in) {
    if (pd_owned_ || sink_up(in)) env_.release(true);
    if (fc_owned_) env_.release(false);
}
// UFCS opens the attach: its handshake is sent once inside the first wait, on a steady and quiet 5 V. An answer (a frame) makes it the unit's
// session, about 1 s sooner. Without one the lines are let go early enough for the engine's 500 ms at 0 V, and the row is asked at the time and
// with the tries it has without this. Only on a port that spoke PD or has the DCP short: elsewhere the DCP check may still need the lines.
void Runner::early_ufcs(const Input& in) {
    const size_t i = pick();
    const bool port = in.lines == Lines::Short || evidence_.num_pdos || in.pd_seen_attach;
    if (int32_t(first_due_ms_ - in.now) < int32_t(kUfcsEarlyMs + kUfcsRedetectMs) || !port || link_resets(in.pd) != resets_ ||
        i == SIZE_MAX || steps_[i].group != Group::Ufcs || steps_[i].mv != 5000) { ufcs_ = Early::Off; return; }
    if (in.pd_fresh_ms < kEarlyBiasMs || in.inline_load) return;
    ufcs_ = Early::On; index_ = i;
    request(in);
}
// The early try's row ends unanswered (On -> Wait): nothing is recorded.
bool Runner::ufcs_again(const Input& in) {
    if (ufcs_ != Early::On) return false;
    ufcs_ = Early::Wait;
    K2LOG("[CT] early UFCS: no reply, asked again in %dms\n", int(first_due_ms_ - in.now));
    steps_[index_].verdict = Verdict::Pending; steps_[index_].reason = Reason::None;
    race_reset();
    release(in, false);
    own_rel_ = false;   // the usual handshake keeps its time
    return true;
}
void Runner::finish(const Input& in, Verdict v, Reason r, uint8_t detail) {
    if (top_undo(in, v, r) || cut_hold(in, v, r, detail) || (r == Reason::Request && ufcs_again(in)) || race_hold(in, v, r, detail) ||
        ready_hold(in, r, detail)) return;
    finish_row(in, v, r, detail);
}
// A UFCS charger that accepted the Request and never sent Power_Ready (fc::Fail::NoReady; Anker A120M 2026-12-31, 1 of 639 runs) is asked once
// more, in a session of its own from a steady 5 V. The engine's hardware reset cuts such a charger's output, which Releasing waits out like
// any port restart. A self-powered K2 would die in that cut with the row not yet written, and ask it again at every boot: no retry there.
bool Runner::ready_hold(const Input& in, Reason r, uint8_t detail) {
    auto& s = steps_[index_];
    if (r != Reason::Request || detail != uint8_t(fc::Fail::NoReady) || s.group != Group::Ufcs || s.tries || selfpwr_ || stopping_) return false;
    s.verdict = Verdict::Pending; s.reason = Reason::None; s.tries = 2;
    K2LOG("[CT] UFCS retry row=%u: no ready answer, vbus=%dmV\n", unsigned(index_), int(in.vbus_mv));
    release(in, false);
    hot_ = true;   // 5 V stands its 500 ms: the output falls tens of ms behind the reset
    return true;
}
// A unit that started inside the source's announcement (quiet under kLegacyQuietMs) and whose first step the link guard refused (Inline)
// is asked once more after real quiet; the row goes back to Pending and waits in Releasing (race_wait_), where a load behind the K2 still
// ends the run. A handshake that got nothing back (NoHandshake) is the charger's own answer: 14 of 14 such retries failed again on the
// soak and cost 8-11 s on a DCP-short PD port (coordinator decision 2026-12-08). "Unsupported" / "no response" alike.
// So is a row asked again after a port cut whose handshake a PD frame landed in: the restarted port announced later than
// kRestartCapsMs (Baseus 140W 2026-12-30: 3.0 s after VBUS, in the middle of the AFC pings).
bool Runner::race_hold(const Input& in, Verdict v, Reason r, uint8_t detail) {
    if (lines_open_cause(in)) return false;   // open lines: the retry cannot hear anything either
    const bool late = cut_tries_ && cut_retry_idx_ == index_ && in.pd_quiet_ms < in.now - phase_ms_ && in.vbus_mv < kCutNoAboveMv;
    if (v != Verdict::Fail || (r != Reason::Request && !(late && r == Reason::Voltage)) || race_tried_ || race_wait_ || cut_wait_ ||
        !(late || (race_fast_ && index_ == race_idx_)) || index_ >= count_ ||
        mode_ != Mode::Legacy || pd_owned_ || stopping_ || !silent_ || in.inline_load || steps_[index_].group == Group::Pd) return false;
    const auto why = static_cast<fc::Fail>(detail);
    if (why != fc::Fail::Inline && !late) return false;
    race_tried_ = true; race_wait_ = true; race_ms_ = in.now;
    K2LOG("[CT] legacy retry %s after %s\n", name(unit_), fc::name(why));
    steps_[index_].verdict = Verdict::Pending; steps_[index_].reason = Reason::None;
    release(in, false);
    return true;
}
// kDipMinMv: the clocks of a dip, every poll. A dip opens at the first reading in the dip range and ends at the first vSafe5V reading
// (a comeback: counted, its tail session is adopted for kDipTailMs); a reading above vSafe5V or under kDipMinMv ends it uncounted (those
// keep their own verdicts). Dips are counted per stretch between two rows: a row that runs clears the count.
void Runner::track_dip(const Input& in) {
    const int v = in.vbus_mv;
    if (state_ == State::Requesting || state_ == State::Holding) dips_ = 0;
    if (dip_back_ && in.now - dip_back_ms_ >= kDipTailMs) dip_back_ = false;
    if (dip_reading(v)) {
        if (!dip_open_) { dip_open_ = true; dip_ms_ = in.now; dip_back_ = false; }
    } else if (dip_open_) {
        dip_open_ = false;
        if (safe5(v)) { dip_back_ = true; dip_back_ms_ = in.now; if (dips_ < 255) ++dips_; }
    }
}
// The 5 V check waits while VBUS is in a dip that has lasted less than kCutWindowMs and fewer than kCutRetries dips came back before it.
bool Runner::dip_wait(const Input& in) const {
    return dip_open_ && dip_reading(in.vbus_mv) && in.now - dip_ms_ < kCutWindowMs && dips_ < kCutRetries;
}
bool Runner::dip_adopts(const Input& in) const {
    return (dip_open_ && in.now - dip_ms_ < kCutWindowMs) || (dip_back_ && in.now - dip_back_ms_ < kDipTailMs);
}
// pattern usb-a-no-load-auto-off. Called at every poll of a Legacy attach: follows the falls of VBUS under kCutMv that start at the 5 V
// level (the sample before is not above kCutNoAboveMv), closes one when VBUS is back at vSafe5V and keeps the onsets of the ones that
// lasted kCutMinMs..kCutWindowMs (the cut period is read from them, see Evidence::cut_period_ds).
void Runner::track_cut(const Input& in) {
    const bool live = mode_ == Mode::Legacy && attached_ && in.vbus_mv >= 0 &&
        (state_ == State::Baseline || state_ == State::Requesting || state_ == State::Holding || state_ == State::Releasing);
    if (!live) { cut_dark_ = false; cut_last_mv_ = -1; return; }
    const int v = in.vbus_mv;
    if (state_ == State::Requesting || state_ == State::Holding) row_hi_ = std::max(row_hi_, v);
    if (v < kCutMv) {
        if (!cut_dark_ && cut_last_mv_ >= 0 && cut_last_mv_ <= kCutNoAboveMv) {
            cut_dark_ = true; cut_dark_ms_ = in.now ? in.now : 1;
            cut_ours_ = accp_rel_ms_ && in.now - accp_rel_ms_ <= kAccpRestartMs && (state_ == State::Releasing || state_ == State::Baseline);
            accp_rel_ms_ = 0;   // one restart per exit
        }
    } else if (cut_dark_ && safe5(v)) {
        cut_dark_ = false;
        cut_start_ms_ = cut_dark_ms_; cut_back_ms_ = in.now ? in.now : 1;
        const uint32_t dip = cut_back_ms_ - cut_start_ms_;
        if (dip >= kCutMinMs && dip <= kCutWindowMs) {
            if (n_cut_onsets_ == kCutOnsets) { std::copy(cut_onsets_.begin() + 1, cut_onsets_.end(), cut_onsets_.begin()); --n_cut_onsets_; }
            cut_onsets_[n_cut_onsets_++] = cut_start_ms_;
            port_cut_ |= !cut_ours_;
            // The period: the median gap between the onsets kept (the port does not cut a raised output, so a gap may be longer than
            // the period and a cut hidden in a handshake leaves none; the middle gap is the period the port keeps at 5 V).
            if (n_cut_onsets_ >= 2) {
                std::array<uint32_t, kCutOnsets> gap{};
                for (unsigned n = 1; n < n_cut_onsets_; ++n) gap[n - 1] = cut_onsets_[n] - cut_onsets_[n - 1];
                // Insertion sort: at most kCutOnsets - 1 gaps, and std::sort would link its introsort and heap code (about 470 B) for this one use.
                for (unsigned i = 1; i + 1 < n_cut_onsets_; ++i) {
                    const uint32_t x = gap[i];
                    unsigned j = i;
                    for (; j > 0 && gap[j - 1] > x; --j) gap[j] = gap[j - 1];
                    gap[j] = x;
                }
                const uint32_t mid = gap[(n_cut_onsets_ - 2) / 2];
                evidence_.cut_period_ds = mid / 100u <= 255u ? uint8_t((mid + 50u) / 100u) : uint8_t(0);
                K2LOG("[CT] cut period=%ums n=%u\n", unsigned(mid), unsigned(n_cut_onsets_));
            }
        }
    }
    cut_last_mv_ = v;
}
// finish() for a legacy row that fails (Lost, Timeout, Request, Voltage) while it sat at 5 V and a fall of VBUS under kCutMv is in
// progress or has come back since the row's request: the verdict is kept, the row goes back to Pending and waits in Releasing for
// the output (cut_resolve decides). A Lost always waits: its fall may not have shown in VBUS yet.
bool Runner::cut_hold(const Input& in, Verdict v, Reason r, uint8_t detail) {
    // A silent family (VOOC no answer, a unit that never answered) is a skip, but a port that cut its output mid-session explains the silence the same way a failure's does.
    const bool silent_family = v == Verdict::Skip && r == Reason::Request && index_ < count_ && no_reply(steps_[index_].group, fc::Fail(detail));
    if ((v != Verdict::Fail && !silent_family) || cut_wait_ || index_ >= count_ || mode_ != Mode::Legacy || pd_owned_ || steps_[index_].group == Group::Pd) return false;
    if (r != Reason::Lost && r != Reason::Timeout && r != Reason::Request && r != Reason::Voltage) return false;
    if (std::max(row_hi_, in.vbus_mv) > kCutNoAboveMv) return false;
    // The engine's failure may land on the very poll that reads the fall's first sample (4.65 V, not yet under kCutMv): a dip that has
    // just opened (track_dip) holds the row too, and cut_resolve keeps the verdict when the fall never reached the dark.
    const bool falling = dip_open_ && dip_reading(in.vbus_mv) && in.now - dip_ms_ < kCutWindowMs;
    if (r != Reason::Lost && !cut_dark_ && !cut_start_ms_ && !falling) return false;
    cut_wait_ = true; cut_final_ = cut_retry_idx_ == index_ && cut_tries_ >= kCutRetries;
    cut_v_ = v; cut_why_ = r; cut_detail_ = detail; cut_mv_ = in.vbus_mv;
    steps_[index_].verdict = Verdict::Pending; steps_[index_].reason = Reason::None;
    recover_ = true; sag_cut_ = true; session_ = in.session;
    release(in, false);
    return true;
}
// The held casualty's output is back and steady (Releasing), or the recovery window ran out. A fall of VBUS that lasted
// kCutMinMs..kCutWindowMs is the port's cut: the row is asked again (cut_retry_idx_, up to kCutRetries times), or, when
// its last retry was cut too, it reads "port cuts without load". Anything else keeps the verdict it would have had: VBUS not back in the window, or no fall at all.
void Runner::cut_resolve(const Input& now) {
    cut_wait_ = false;
    if (index_ >= count_ || steps_[index_].verdict != Verdict::Pending) return;
    const uint32_t dip = cut_start_ms_ && cut_back_ms_ ? cut_back_ms_ - cut_start_ms_ : 0;
    const bool cut = dip >= kCutMinMs && dip <= kCutWindowMs;
    if (cut && !cut_final_) {
        cut_tries_ = cut_retry_idx_ == index_ ? uint8_t(cut_tries_ + 1) : uint8_t(1);
        cut_retry_idx_ = index_;
        if (evidence_.cut_retries < 255) ++evidence_.cut_retries;
        K2LOG("[CT] cut retry row=%u dip=%ums try=%u\n", unsigned(index_), unsigned(dip), unsigned(cut_tries_));
        return;   // the row stays Pending: next() asks it again from a steady 5 V
    }
    Input in = now;
    in.vbus_mv = cut_mv_;
    if (cut) K2LOG("[CT] cut retry row=%u cut again after %u: skip\n", unsigned(index_), unsigned(cut_tries_));
    finish_row(in, cut ? Verdict::Skip : cut_v_, cut ? Reason::PortCuts : cut_why_, cut ? uint8_t(0) : cut_detail_);
}
void Runner::finish_row(const Input& in, Verdict v, Reason r, uint8_t detail) {
    auto& s = steps_[index_];
    // The first D+/D- unit's "no reply" under open lines is the confirming attempt: it and every other D+/D- row take the one cause.
    const bool unanswered = v == Verdict::Skip && r == Reason::Request && s.group != Group::Pd;
    const bool open_cause = unanswered && no_reply(s.group, fc::Fail(detail)) && lines_open_cause(in);
    if (open_cause) { r = Reason::LinesOpen; detail = uint8_t(silent_code(s.group)); }
    // A row whose output was cut (cut_resolve asked it again) and whose retry got no reply: the silence may be the cut's, not the
    // charger's answer. The skip says both (the soak's UFCS start: VBUS gone 50 ms after the handshake, the retry found D+ held high).
    // A silent VOOC family keeps its own "no answer": its detection fits one clean window (test_a_silent_vooc_family_on_a_7s_cut_port_ends_no_answer).
    else if (unanswered && cut_retry_idx_ == index_ && cut_tries_ && never_answered(s.group, fc::Fail(detail))) {
        r = Reason::CutNoReply;
        K2LOG("[CT] cut retry row=%u no reply after %u: skip\n", unsigned(index_), unsigned(cut_tries_));
    }
    const bool sweep_row = is_sweep(s);   // read before detail is overwritten: the marker survives on sweep rows
    const bool stopped_short = qc3_stopped_short(v, r, detail);
    if (stopped_short) { v = Verdict::Pass; r = Reason::None; }
    const uint8_t asked = fell_back(s);
    s.verdict = v; s.reason = r; s.detail = detail;
    if (asked && v == Verdict::Pass && r == Reason::None) { s.reason = Reason::MaxRefused; s.detail = asked; }
    if (sweep_row) { s.detail = kDetailSweep; sweep_close(s, stopped_short); }
    if (s.algorithm == Algorithm::Qc3Plus && in.fc_plus_coarse_mv > 0) plus_coarse_grade(in.fc_plus_coarse_mv);
    const auto why = static_cast<fc::Fail>(detail);
    const auto family = [](Group g) { return g >= Group::Vooc && g <= Group::SuperVooc65; };
    const bool vooc_family = family(s.group);
    const bool vooc_found = vooc_family && v == Verdict::Pass && why == fc::Fail::Detected;
    if (s.group == Group::Ufcs && s.tries && v == Verdict::Pass) K2LOG("[CT] UFCS row=%u passed on the second try\n", unsigned(index_));
    s.tries = 0;
    if (vooc_family) {
        s.tries = in.fc_tries;
        if (vooc_found && in.fc_ident) evidence_.vooc_ident = in.fc_ident;
    }
    if (s.group == Group::Pd) {
        // Item G: the row's PS_RDY quirks go to the run's evidence and the log (no verdict reads them, the card does not show them yet).
        evidence_.ps_rdy_max = std::max<uint8_t>(evidence_.ps_rdy_max, uint8_t(std::min<unsigned>(row_ps_rdy_ms_ / 20u, 255u)));
        if (row_timing_) {
            evidence_.timing |= row_timing_;
            K2LOG("[CT] ps_rdy row=%u flags=%u ms=%u\n", unsigned(index_), unsigned(row_timing_), unsigned(row_ps_rdy_ms_));
        }
        row_timing_ = 0; row_ps_rdy_ms_ = 0;
        // Attempts after a retry, the first one included. The first EPR row also carries the retries of the baseline entry
        // that made its list available (epr_tries_, consumed here).
        unsigned retried = pd_retry_ == index_ ? retries_ : 0u;
        if (is_epr(s.algorithm)) { retried += epr_tries_; epr_tries_ = 0; }
        if (retried) s.tries = uint8_t(std::min(retried + 1u, 7u));
        // pattern reject-then-reduced-list: a source that has just Rejected is still settling; the next EPR entry waits for it.
        if (v == Verdict::Fail && r == Reason::Request && detail == static_cast<uint8_t>(pd::SinkResult::Rejected))
            settle_until_ = in.now + kRejectSettleMs;
    }
    // A fixed PD row that was judged on the window mean records that mean (a Pass, the Timeout of a level that never came in band,
    // a Voltage drift). A gross excursion cleared the window: the raw sample is the evidence there, as for every other ending.
    int measured = in.vbus_mv;
    if ((v == Verdict::Pass || r == Reason::Timeout || r == Reason::Voltage) && averages_band(s))
        if (const int mean = band_.mean(); mean >= 0) measured = mean;
    // The engine releases D+/D- as it gives the climb up: the charger's top is the reading before that.
    if (r == Reason::ClassAOnly && climb_mv_) measured = climb_mv_;
    s.measured_mv = static_cast<uint16_t>(std::clamp(measured, 0, 65535));
    // A row that never settled and ended above the spec's own ceiling (not a down-step: an unloaded source cannot discharge to a lower
    // level) is the over-spec finding, not a plain timeout.
    if (v == Verdict::Fail && r == Reason::Timeout && !sweep_row && from_mv_ <= int(s.mv)) {
        s.reason = Reason::Voltage;
        if (!over_spec(s)) s.reason = Reason::Timeout;
    }
    // A deep-sweep row reports the sweep, not the last sample: target = the setpoint of the peak, measured = the
    // peak itself (the row's range label still comes from the APDO; points and fold-back stay in the summary).
    if (sweep_row) {
        if (const auto* rw = sweep_view().find(uint8_t(s.algorithm), s.pos, sweep_low(s)); rw && rw->sum.points) {
            s.mv = rw->sum.peak_at_mv;
            s.measured_mv = rw->sum.peak_mv;
            if (s.reason == Reason::ScpFloor && sweep_scp_min_) s.mv = sweep_scp_min_;   // the listed min its caution names (the peak: measured)
        } else if (!sweep_records(s) && sweep_off_.points && (v != Verdict::Pass || stopped_short)) {   // QC3 / UFCS stopped short: where it got to (a pass keeps its range start, the floor's caution reads it)
            s.mv = sweep_off_.peak_at_mv;
            s.measured_mv = sweep_off_.peak_mv;
        }
    }
    env_.record(s);
    if (open_cause) lines_open_sweep();
    // pattern vooc-family-same-wake: VOOC, SVOOC and SVOOC65 open with the same wake and the K2 stops at the shared ident
    // (it answers nothing), so the first family session that ended on the ident ("detected"), on nothing heard ("no
    // answer") or on frames without an ident ("no response") decides the family's other rows: a pass for "detected", a skip
    // with that reason otherwise. They keep their names and run no session of their own.
    if (vooc_family && (r == Reason::Request || (v == Verdict::Pass && r == Reason::None)) &&
        (why == fc::Fail::Detected || why == fc::Fail::NoAnswer || why == fc::Fail::NoResponse))
        for (size_t n = 0; n < count_; ++n) {
            auto& o = steps_[n];
            if (o.verdict != Verdict::Pending || !family(o.group) || o.group == s.group) continue;
            o.verdict = v == Verdict::Pass ? Verdict::Pass : Verdict::Skip;
            o.reason = v == Verdict::Pass ? Reason::None : Reason::Request;
            o.detail = detail; o.tries = s.tries; o.measured_mv = s.measured_mv;
            env_.record(o);
        }
    // The SVOOC ceiling stage (svooc_ceiling.hpp) follows a detected family once, after its session is released.
    if (vooc_found && ceiling_wanted()) ceiling_pending_ = true;
    if (v == Verdict::Pass) replan_fc(in);
    // pattern qc3-20v-without-qc2-20v: QC3 Class B just reached 20 V, so an earlier "Class A only" QC2 Class B 20 V row was a real miss.
    if (v == Verdict::Pass && s.algorithm == Algorithm::Qc3ClassB && s.mv == 20000)
        for (size_t n = 0; n < count_; ++n) {
            auto& o = steps_[n];
            if (o.algorithm != Algorithm::Qc2ClassB || o.mv != 20000 || o.reason != Reason::ClassAOnly) continue;
            o.verdict = Verdict::Fail; o.reason = Reason::Qc3Only20V; env_.record(o);
        }
    // A Capped row is a ceiling the source accepted the contract up to: the levels after it prove their own things, so the chain
    // goes on like after a pass (and never skips them, below).
    if (v == Verdict::Pass && asks_top(in)) {
        while (!is_class_b_peak(steps_[index_])) ++index_;
        top_ = Top::Asked;
        request(in);
        return;
    }
    // The early 20 V ask is over at its top, or behind the 12 V row that follows a pass (20 V to 12 V is one way down).
    const bool back = top_ == Top::Asked && !(v == Verdict::Pass && is_class_b_peak(s));
    if (back || top_ == Top::Back) top_ = Top::None;
    const size_t to_plus = v == Verdict::Pass && unit_ == Unit::Qc3 ? qc3_mode_switch(in, true) : SIZE_MAX;
    // A passed row may still have ended its session (a QC3 sweep that stopped short: the engine gave up and let the lines go). A retarget
    // there is refused (Engine::set_target), so the next row goes through the release and opens a session of its own.
    const bool live = s.group == Group::Pd || in.fc_held || in.fc_state == fc::State::Negotiating || in.fc_state == fc::State::Active;
    if (to_plus != SIZE_MAX) {
        ride_session(to_plus, Unit::Qc3Plus, in);
    } else if (!back && live && (v == Verdict::Pass || r == Reason::Capped) && index_ + 1 < count_ && steps_[index_ + 1].continuous &&
        steps_[index_ + 1].verdict == Verdict::Pending) {
        ++index_; request(in);
    } else {
        // A row lost to a source drop (Reason::Lost) is no verdict on the levels after it: the source is recovered and they get their
        // turn, each in a session of its own (a bank that resets on one level, test_source_drop_recovers_on_a_non_pd_source).
        if ((v == Verdict::Fail || v == Verdict::Skip) && r != Reason::Lost && r != Reason::Capped &&
            r != Reason::NeedsLoad && r != Reason::PortCuts) {
            // Later retargets cannot prove anything after the initial handshake/contract failed (or the charger gave no response).
            // They are the levels of the same algorithm: the Class B rows that follow a QC2 / QC3 row in its session are rows of their
            // own algorithm and keep their verdict logic (a failed 12 V still leaves "Class A only" / the handshake failure to the
            // 20 V row); once the session is released they open a fresh one.
            for (size_t n = index_ + 1; n < count_ && steps_[n].continuous && steps_[n].algorithm == s.algorithm; ++n) {
                record_skip(steps_[n], r, detail);
            }
        }
        if (back && live && (v == Verdict::Pass || r == Reason::ClassAOnly)) {   // the QC3 rows it jumped over, on the same session
            index_ = pick(); top_ = Top::Back;
            request(in);
            return;
        }
        // The held session hops to the next row inside this call, so the raise rows a no-change end rules out are skipped here, before it
        // (the failure path's own skip comes after finish() returns).
        if (s.group == Group::Scp && !cut_wait_) {
            if (const int above = scp_rows_ruled_out(s, v, detail); above >= 0) skip_group_rows(Group::Scp, above, detail);
        }
        if (scp_next(in, v == Verdict::Pass) != SIZE_MAX) { next(in); return; }
        if (v == Verdict::Pass) {
            if (const size_t j = fcp_hands_over(in); j != SIZE_MAX) { join_scp_unit(j, in); return; }
        }
        if (const size_t j = qc3_mode_switch(in, v == Verdict::Pass); j != SIZE_MAX) { ride_session(j, unit_of(steps_[j]), in); return; }
        release(in, false);
    }
}
// The deep-sweep row starts (request()): the point plan comes from the row's own PDO word, clamped like the planner did (monitor
// ceiling and cable voltage limit), and the row's slice of the record is reset to holes. A resumed row re-sweeps from its first
// point: a power loss mid-sweep ends cleanly that way (the journal re-runs the row).
void Runner::sweep_begin(const Step& s, const Input& in) {
    const unsigned cap = std::min<unsigned>(in.cap_mv, cable_limit_mv(in, s.algorithm));
    sweep_plan_ = sweep_plan(s, cap, opts_.sweep_depth);
    sweep_lo_ = sweep_plan_.lo;
    sweep_hi_ = sweep_plan_.hi;
    sweep_mv_ = sweep_plan_.first();
    sw_early_.ask(0, 65535 * 2);   // the row's first point comes from any level: never early
    sweep_first_ = sweep_records(s) ? sweep_used_ : uint16_t(ctsweep::kMaxPoints);   // QC3 / UFCS: no cells, the summary only
    sweep_n_ = sweep_pts_ = sweep_prev_mv_ = sweep_prev_lv_ = sweep_untaken_ = sweep_refused_mv_ = 0;
    sweep_refining_ = sweep_refined_ = sweep_floor_ = sweep_scp_floor_ = false;
    sweep_scp_min_ = 0;
    sweep_scan_.clear();
    sweep_ref_ = {};
    sweep_off_ = {};
    const unsigned first = std::min<unsigned>(sweep_first_, ctsweep::kMaxPoints);
    std::fill_n(sweep_.err.data() + first, std::min(ctsweep::point_count({sweep_lo_, sweep_hi_}), ctsweep::kMaxPoints - first), ctsweep::kHole);
    stable_ = false;
    walk_steady_.clear();
}
// The Request of one sweep point (or step-back point) through the sink's single gate; the point is its own Accept / PS_RDY exchange (latch_row).
void Runner::sweep_ask(const Input& in, const Step& s, unsigned mv) {
    sw_early_.ask(in.vbus_mv, std::abs(int(mv) - int(sweep_mv_)));
    sweep_mv_ = uint16_t(mv);
    stable_ = false;
    phase_ms_ = in.now;
    from_mv_ = std::max(in.vbus_mv, 0);
    row_accepted_ = row_ps_rdy_ = false;
    if (is_fc_sweep(s)) {   // a retarget in the unit's session (the row's own current, no load)
        const auto p = is_qc3_sweep(s) ? fc::Proto::Qc3 : is_ufcs_sweep(s) ? fc::Proto::Ufcs : fc::Proto::Scp;
        const auto f = env_.request_fc(p, int(mv), true, s.ma);
        if (f != fc::Fail::None) finish(in, Verdict::Fail, Reason::Request, static_cast<uint8_t>(f));
        return;
    }
    const auto ma = ctsweep::point_ma(pd::decode_pdo(s.pdo), mv, cable_ma(in));
    const auto err = env_.request_pd({s.pos, sweep_mv_, uint16_t(ma), false});
    if (err == pd::Err::Busy) busy_retry_at_ = in.now + 200;
    else if (err != pd::Err::Ok) finish(in, Verdict::Fail, Reason::Request, 128 + static_cast<uint8_t>(err));
}
bool Runner::qc3_sweep_top(const Input& in, Step& s) {
    const unsigned top = qc3_top_from(std::span<const Step>(steps_.data(), index_));
    if (!top) return false;
    if (top <= 5000) return true;
    const auto r = ctsweep::point_range(s.pdo & 0xFFFFu, top, in.cap_mv);
    if (!r.empty()) s.pdo = scp_sweep_word(r.lo, r.hi);
    return false;
}
bool Runner::sweep_settled(const Input& in) const {
    // The poll a QC3 level is reported at: the samples since the last pulse and the last move already span the settle.
    const bool engine = in.fc_still && is_qc3_sweep(steps_[index_]) && stable_ms_ == in.now && in.now - phase_ms_ >= kSweepSettleMs;
    return (engine || in.now - stable_ms_ >= kSweepSettleMs) && walk_steady_.tail_steady(in.now, kSweepSettleMs, kWalkSteadyMv, in.vbus_mv);
}
bool Runner::early_on(const Step& s) { return legacy_tune(LegacyKnob::SweepEarly) && !is_qc3_sweep(s); }
// Its samples are the polls between two ticks from the ask on (between_evidence), each a register read of its own (ChargerTestSession::pass
// paces them a conversion apart); a tick's sample is up to a loop pass old, so it only has to agree.
bool Runner::sweep_early(const Input& in, bool ready) {
    if (!early_on(steps_[index_])) return false;
    if (!between_ && !sw_early_.holds(in.vbus_mv)) sw_early_.n = 0;
    if (!ready) return false;
    // The grant: a window begun before it stays only when the output already is where the point before says it goes (kEarlyErrMv).
    if (stable_ms_ == in.now && std::abs(sw_early_.base - int(sweep_mv_) - (int(sweep_prev_lv_) - int(sweep_prev_mv_))) > kEarlyErrMv) sw_early_.n = 0;
    return between_ && sw_early_.add(in.now, in.vbus_mv) && sw_early_.done();
}
// One granted sweep point (Accept + PS_RDY at sweep_mv_, VBUS steady): record measured - setpoint (a point off the 100 mV cell grid is
// only judged), then ask the next point of the depth's plan through the sink's single Request gate. A steady OUT-OF-BAND point is
// recorded too, not a stop - the sweep stops only on a lost source (the row's failure paths in poll_impl: no PS_RDY, Reject, Hard
// Reset, VBUS drop, withdrawn). The sink's own PPS keep-alive (kPpsKeepAliveMs, 5 s < 10 s) re-requests a held level between points.
// The row's finding (fold or break, the live pd::TrackScan) is stepped back from once: the Refiner asks 100 mV then 20 mV
// points up from the last point that tracked, then the sweep goes on after the finding. A finding the output recovers from is
// withdrawn by the scan (and its located result with it, sweep_refined_ drops); a later one is located again.
void Runner::sweep_point(const Input& in, const Step&) {
    auto& s = steps_[index_];
    const unsigned mv = sweep_mv_;
    // The point's level is the mean of the last kWalkSteadyWindowMs of samples (fed by poll_impl), not the one sample that closes it
    // (review item D: a source in burst mode swings every sample by tens of mV around a level it holds).
    const bool early = sw_early_.done(), settled = sweep_settled(in);
    const int level = early ? sw_early_.mean() : settled ? walk_steady_.tail_mean(in.now, kSweepSettleMs, in.vbus_mv) : walk_steady_.mean(in.vbus_mv);
    uint32_t reach = sw_early_.last - sw_early_.since;
    const unsigned samples = early ? sw_early_.n : walk_steady_.tail_count(in.now, settled ? kSweepSettleMs : kWalkSteadyWindowMs, reach);
    K2LOG("[CT] point %u mV: %d mV, window %u ms, %u samples, early %u, %u ms after the ask\n", mv, level, unsigned(reach), samples,
          unsigned(early), unsigned(in.now - phase_ms_));
    walk_steady_.clear();
    if (sweep_refining_) {
        sweep_ref_.feed(level);
        if (!sweep_ref_.done()) { sweep_ask(in, s, sweep_ref_.next()); return; }
        sweep_refining_ = false;
        if (!sweep_resume_mv_) finish(in, Verdict::Pass, Reason::None);
        else sweep_ask(in, s, sweep_resume_mv_);
        return;
    }
    // User 2026-12-17 (Q2 b): the points under the first one taken held at the adapter's floor (sweep_untaken). The range starts at the
    // level that point read, to 100 mV (Huawei 100W: 3.7 V taken at 3.99 V reads 4.0 V; the points under it are judged, off the grid),
    // before its cell is written (the row's key, sweep_low, moves with it); the pass carries Reason::ScpFloor. With nothing
    // refused from the listed min up it is no floor: the K2 asks from 4.5 V under a higher min (FH22: 4.5-4.9 V held, 5.0 V listed), and a
    // 200 mV grid steps over that min.
    if (const int listed = in.fc_caps ? int(in.fc_caps->scp.min_mv) : int(sweep_lo_);
        is_scp_sweep(s) && !sweep_pts_ && sweep_untaken_ && !sweep_scp_floor_ && int(sweep_refused_mv_) >= std::max(listed, int(sweep_lo_))) {
        const unsigned lo = std::clamp((unsigned(std::max(level, 0)) + ctsweep::kStepMv / 2) / ctsweep::kStepMv * ctsweep::kStepMv, mv, unsigned(sweep_hi_));
        sweep_scp_floor_ = true;
        sweep_scp_min_ = uint16_t(std::max(listed, 0));
        sweep_lo_ = sweep_plan_.lo = uint16_t(lo);
        s.pdo = scp_sweep_word(lo, sweep_hi_);
    }
    const int err = std::clamp(level - int(mv), -32767, 32767);
    const int c = ctsweep::plan_cell(sweep_plan_, mv);
    const bool cell = c >= 0 && sweep_records(s);
    const bool off_grid = !cell && !(sweep_scp_floor_ && mv < sweep_lo_);   // points under an SCP floor: the caution says it
    if (cell && sweep_first_ + unsigned(c) < ctsweep::kMaxPoints) {
        sweep_.err[sweep_first_ + unsigned(c)] = int16_t(err);
        sweep_n_ = uint16_t(std::max<unsigned>(sweep_n_, unsigned(c) + 1u));
    } else if (off_grid) {
        ctsweep::Summary pt;
        pt.points = 1;
        pt.min_err = pt.max_err = pt.worst_err = int16_t(err);
        pt.worst_mv = uint16_t(mv);
        pt.peak_mv = uint16_t(std::clamp(level, 0, 65535));
        pt.peak_at_mv = uint16_t(mv);
        pt.out_of_band = ctsweep::out_of_band(mv, level);
        ctsweep::merge_extrema(sweep_off_, pt);
        ++sweep_off_.points;
    }
    sweep_scan_.feed(int(mv), level);
    if (!sweep_scan_.found()) sweep_refined_ = false;   // a finding the output recovered from is withdrawn: a later one is located again
    if (sweep_scan_.dipped()) {   // keep the deepest dip of the row (level - request), on- or off-grid
        auto& d = sweep_off_;
        const int lv = std::clamp(sweep_scan_.to_mv(), 0, 65535), at = sweep_scan_.req_mv();
        if (!d.dip_mv || lv - at < int(d.dip_mv) - int(d.dip_at_mv)) { d.dip_mv = uint16_t(lv); d.dip_at_mv = uint16_t(at); }
    }
    if (off_grid && !sweep_scan_.found()) sweep_off_.track_err_mv = std::max(sweep_off_.track_err_mv, uint16_t(err < 0 ? -err : err));
    sweep_prev_mv_ = uint16_t(mv);
    sweep_prev_lv_ = uint16_t(std::clamp(level, 0, 65535));
    ++sweep_pts_;
    const unsigned next = sweep_plan_.next(mv);
    if (!sweep_refined_ && sweep_scan_.found()) {
        sweep_refined_ = true;
        sweep_resume_mv_ = uint16_t(next);
        sweep_ref_.begin(sweep_kind(s), sweep_scan_.kind(), sweep_scan_.req_mv() - sweep_scan_.step_mv(),
                         sweep_scan_.from_mv(), sweep_scan_.req_mv(), sweep_scan_.to_mv());
        if (!sweep_ref_.done()) { sweep_refining_ = true; sweep_ask(in, s, sweep_ref_.next()); return; }
    }
    if (!next) finish(in, Verdict::Pass, Reason::None);   // the last point of the APDO: the row is done
    else sweep_ask(in, s, next);
}
// An SCP sweep point the adapter did not take (held at its floor: "set not taken", the session kept): counted, no cell, no finding;
// the sweep goes on with the next point. A row with no point taken at all ends as the fixed rows do: a skip.
void Runner::sweep_untaken(const Input& in) {
    auto& s = steps_[index_];
    ++sweep_untaken_;
    sweep_refused_mv_ = uint16_t(sweep_mv_);
    if (sweep_refining_) { sweep_refining_ = false; if (sweep_resume_mv_) { sweep_ask(in, s, sweep_resume_mv_); return; } }
    if (const unsigned next = sweep_plan_.next(sweep_mv_)) { sweep_ask(in, s, next); return; }
    if (sweep_pts_) finish(in, Verdict::Pass, Reason::None);
    else finish(in, Verdict::Skip, Reason::Request, uint8_t(fc::Fail::SetIgnored));
}
// User 2026-12-15: a QC3 charger may stop above 3.6 V (OnePlus 120W at 5.025 V). The engine names that floor and holds the session there;
// before any point was measured the row's range moves up to it (the floor to 100 mV), the sweep runs from there, and its pass carries
// Reason::QcFloor. A floor above the row's top ends it as before (Floored, a fail).
bool Runner::sweep_to_floor(const Input& in) {
    auto& s = steps_[index_];
    if (!is_qc3_sweep(s) || sweep_floor_ || sweep_pts_ || sweep_refining_ || in.fc_floor_mv <= 0 ||
        int(sweep_mv_) >= in.fc_floor_mv - qc::kBandBelowMv)
        return false;
    const unsigned lo = (unsigned(in.fc_floor_mv) + ctsweep::kStepMv / 2) / ctsweep::kStepMv * ctsweep::kStepMv;
    if (lo > sweep_hi_) { finish(in, Verdict::Fail, Reason::Floored); return true; }
    sweep_floor_ = true;
    sweep_lo_ = sweep_plan_.lo = uint16_t(lo);
    s.mv = uint16_t(lo);
    s.pdo = scp_sweep_word(lo, sweep_hi_);
    sweep_scan_.clear();
    sweep_ask(in, s, lo);
    return true;
}
// A QC3 sweep whose charger stops below the sweep's top is a caution like the floor, not a fail: the point was not
// reached after the output had moved, and no 9 / 12 V row of the run failed (those judge the Class A levels). An output that never
// moved, was lost or reset stays a fail.
bool Runner::qc3_stopped_short(Verdict v, Reason r, uint8_t detail) const {
    if (v != Verdict::Fail || !is_qc3_sweep(steps_[index_])) return false;
    if (r != Reason::Timeout && r != Reason::Capped && !(r == Reason::Request && detail == uint8_t(fc::Fail::NoBand))) return false;
    if (sweep_off_.points < 2 || sweep_off_.peak_mv < sweep_lo_ + ctsweep::kStepMv) return false;
    for (size_t n = 0; n < index_; ++n) {
        const auto& x = steps_[n];
        if (x.algorithm == Algorithm::Qc3 && x.mv >= 9000 && x.verdict == Verdict::Fail) return false;
    }
    return true;
}
// The sweep row closed (finish()): summarize its cells into the row table (keyed by algorithm + PDO slot), so the
// results strip and the card read one summary per APDO. Cells past the kMaxPoints budget were never recorded.
void Runner::sweep_close(Step& s, bool stopped_short) {
    const unsigned first = std::min<unsigned>(sweep_first_, ctsweep::kMaxPoints);
    const unsigned n = std::min<unsigned>(sweep_n_, ctsweep::kMaxPoints - first);
    auto sum = ctsweep::summarize({sweep_.err.data() + first, n}, sweep_lo_);
    ctsweep::merge_extrema(sum, sweep_off_);
    sum.untaken = sweep_untaken_;
    sum.dip_mv = sweep_off_.dip_mv; sum.dip_at_mv = sweep_off_.dip_at_mv;
    const auto& l = sweep_ref_.result();
    const bool located = sweep_refined_ && l.found && (sum.fold_mv || l.kind == pd::Track::Fold);
    if (located) { sum.fold_located = true; sum.fold_ok_mv = l.ok_mv; sum.fold_from_mv = l.bad_mv; }
    const auto track = [&sum](int e) { sum.track_err_mv = std::max(sum.track_err_mv, uint16_t(e < 0 ? -e : e)); };
    if (sum.fold_mv) {
        track(sweep_off_.track_err_mv);
    } else if (located) {   // the fold sits between two cells: the error up to it, from the cells below and the points off the grid
        sum.fold_mv = l.bad_level_mv;
        sum.track_err_mv = sweep_off_.track_err_mv;
        for (unsigned j = 0; j < n && sweep_lo_ + j * ctsweep::kStepMv < l.bad_mv; ++j)
            if (const int e = sweep_.err[first + j]; e != ctsweep::kHole) track(e);
    } else if (sweep_off_.points) {
        track(sum.worst_err);
    }
    if (sweep_records(s)) {
        sweep_used_ = std::max(sweep_used_, uint16_t(first + n));
        const auto rows = std::span(sweep_.rows.data(), n_sweep_rows_);
        const auto same = std::ranges::find_if(rows, [&](const auto& r) {
            return r.alg == uint8_t(s.algorithm) && r.pos == s.pos && (r.lo_mv < ctsweep::kSplitMv) == (sweep_lo_ < ctsweep::kSplitMv);
        });
        const bool again = same != rows.end();   // a re-run of the same part
        if (again || n_sweep_rows_ < sweep_.rows.size()) {
            auto& r = again ? *same : sweep_.rows[n_sweep_rows_++];
            if (!again) { r.pos = s.pos; r.alg = uint8_t(s.algorithm); r.first = sweep_first_; }
            r.n = uint16_t(n); r.lo_mv = sweep_lo_; r.hi_mv = sweep_hi_; r.sum = sum;
        }
        if (again) return;
    }
    if (s.verdict != Verdict::Pass || s.reason != Reason::None) return;
    if (sum.fold_mv) fold_caution(s, sum);   // a fold that stands wins over the dips
    else if (stopped_short) s.reason = Reason::Capped;   // wins over the floor: the floor shows in the row's range
    else if (sweep_floor_) s.reason = Reason::QcFloor;
    else if (sweep_scp_floor_) s.reason = Reason::ScpFloor;
    else if (sum.dip_mv) s.reason = Reason::Dips;
}
// User decision 2026-11-16: a voltage fold is a CAUTION. The sweep row that found it reads Reason::Folded on its Pass; so do the
// PASSED fixed/range rows of the same APDO (algorithm + slot) whose level is at or above the first folded setpoint and whose reading
// sits below the peak - the fixed 20 V row of the FH22 reads 19.43 V, inside its band, on the folded side. The planner runs an APDO's
// sweep after its own rows, so those rows are marked now, at the end of the APDO's rows (amend() lets the journal follow). A capped,
// failed, skipped, hunt or step-walk row keeps its own finding: it is no pass.
void Runner::fold_caution(Step& sweep, const ctsweep::Summary& sum) {
    sweep.reason = Reason::Folded;
    for (size_t n = 0; n < count_; ++n) {
        auto& o = steps_[n];
        if (&o == &sweep || is_sweep(o) || o.group != sweep.group || o.algorithm != sweep.algorithm || o.pos != sweep.pos) continue;
        if (o.verdict != Verdict::Pass || o.reason != Reason::None || o.hunt || o.detail == kDetailStepWalk) continue;
        if (o.mv < sum.fold_from_mv || o.measured_mv + pd::kTrackFoldMv >= sum.peak_mv) continue;
        o.reason = Reason::Folded;
        env_.amend(o);
    }
}
// kPlusCoarseVerdict (charger_test.hpp): every QC3+ row that reached its level by pulses (all but the unit's 5 V entry) on a charger
// that moves in ~200 mV steps reads "steps NNNmV, not 20mV"; a row that ended otherwise keeps its own verdict.
void Runner::plus_coarse_grade(int step_mv) {
    bool first = true;
    for (size_t n = 0; n < count_; ++n) {
        auto& o = steps_[n];
        if (o.algorithm != Algorithm::Qc3Plus || o.verdict == Verdict::Pending || o.verdict == Verdict::Running) continue;
        const bool handshake = first && o.mv == 5000;   // the unit's 5 V entry (plan_levels kQc3), reached without a pulse
        first = false;
        if (handshake || o.verdict != Verdict::Pass || o.reason != Reason::None) continue;
        o.verdict = kPlusCoarseVerdict; o.reason = Reason::StepResolution; o.detail = step_walk_detail(step_mv);
        if (n != index_) env_.amend(o);
    }
}
// The first pending row in execution order (the unit order, then the plan order inside a unit).
size_t Runner::pick() const {
    for (size_t k = 0; k < n_order_; ++k)
        for (size_t n = 0; n < count_; ++n)
            if (steps_[n].verdict == Verdict::Pending && unit_of(steps_[n]) == order_[k]) return n;
    return SIZE_MAX;
}
// The next SCP row of the unit when the session of the row that just ended can take it: kept after a detect / "no change" end (held),
// or live after a pass. Every release of a legacy session makes some sources announce their list again (pattern
// reannounce-after-own-release) and the next row would open with a new detection, so the rows ride one session.
size_t Runner::scp_next(const Input& in, bool passed) const {
    if (legacy_tune(LegacyKnob::Chain) < 1 || steps_[index_].group != Group::Scp || !fc_owned_ || !attached_ || ending_ || stopping_ || cut_wait_) return SIZE_MAX;
    if (!in.fc_held && !(passed && in.fc_state == fc::State::Active)) return SIZE_MAX;
    const size_t i = pick();
    return i != SIZE_MAX && unit_of(steps_[i]) == unit_ && steps_[i].group == Group::Scp && steps_[i].ma > 0 ? i : SIZE_MAX;
}
// A USB-A port with no PD (user 2026-12-08): the next unit is a Pd unit, no PD message or list was heard in any attach of the run,
// a PD-silent attach settled, and a detach kept the output up (no CC-switched VBUS). Its rows skip "no PD" as a Pd attach that
// heard nothing ends (fail_unit), without that attach; the legacy units around it keep their session.
[[gnu::noinline]] bool Runner::skip_absent_pd(const Input& in) {
    const size_t i = pick();
    if (i == SIZE_MAX || mode(unit_of(steps_[i])) != Mode::Pd || unit_of(steps_[i]) == unit_ || selfpwr_ || !late_pd_ ||
        evidence_.num_pdos || caps_now_.valid || in.pd_seen_attach || !dark_wait_.never_dark() ||
        handover_.outcome != HandoverOutcome::FellBack) return false;
    K2LOG("[CT] Pd unit skipped: no PD heard on an always-on port\n");
    replan_pd(caps_now_, in, true);   // no PD source at all: the plan says NoOffer
    epr_stage_ = 0;
    end_rows(kPdUnits, Verdict::Skip, Reason::NoOffer, in.vbus_mv);
    return true;
}
// The SCP unit's first row when the FCP unit just ended on a live session that can take it (Chain level 2): FCP and SCP are one
// ACCP slave, so the SCP reads go out on FCP's session instead of a release, the unit gap and SCP's own strict handshake.
size_t Runner::fcp_hands_over(const Input& in) const {
    if (legacy_tune(LegacyKnob::Chain) < 2 || unit_ != Unit::Fcp || !fc_owned_ || pd_owned_ || !attached_ || ending_ || stopping_ ||
        cut_wait_ || race_wait_ || in.fc_held || in.fc_state != fc::State::Active || in.pd_quiet_ms < quiet_ms()) return SIZE_MAX;
    const size_t i = pick();
    if (i == SIZE_MAX || unit_of(steps_[i]) != Unit::Scp || steps_[i].group != Group::Scp || !legacy_continues(Unit::Scp)) return SIZE_MAX;
    // Every FCP row is judged: nothing of the SCP unit can touch an FCP verdict.
    return count_rows(bit(Unit::Fcp), bit(Verdict::Pending)) ? SIZE_MAX : i;
}
// continue_legacy() without the release and the Baseline: the SCP unit starts on the live session (Engine::join_scp brings the
// output back to 5 V through FCP first; a charger that does not answer SCP there gets the fresh start inside the engine).
void Runner::join_scp_unit(size_t i, const Input& in) {
    K2LOG("[CT] SCP joins the FCP session\n");
    ride_session(i, Unit::Scp, in);
}
// QC3 <-> QC3+ in one HVDCP session (Chain level 2, user 2026-12-08): the QC3+ unit's rows run right after the QC3 unit's last Class A
// row passed, before its Class B rows, which then take the session back (live, or held at "no QC3+"). The run order changes, the
// Results order does not. The row the switch goes to, or SIZE_MAX.
// QC2 -> QC3: the handshake is the same, so the QC3 unit takes the session QC2's last row passed on (Engine::join_qc3 orders 5 V first).
// So does a 20 V row that ended "Class A" with VBUS still at the 12 V the row before it passed on: that session is alive. Any other row that
// did not pass (a cut, an output that fell back) leaves by the release and QC3 opens a session of its own.
bool Runner::qc3b_waits() const {
    bool b = false;
    for (size_t n = 0; n < count_; ++n) {
        const Step& o = steps_[n];
        if (o.verdict != Verdict::Pending || unit_of(o) != Unit::Qc3) continue;
        if (o.algorithm != Algorithm::Qc3ClassB) return false;   // the Class A rows have not run: the units go in their own order
        b = true;
    }
    return b;
}
// QC2 Class B held 12 V under the 20 V code in this run: QC3 asks its 20 V from the 12 V row, not after a second climb at the run's end. The
// answer is most likely the same top, but not always (Xiaomi 20K bank, a GaN 3-port's USB-1: 12 V at QC2, 20 V by QC3 pulses).
bool Runner::asks_top(const Input& in) const {
    const Step& s = steps_[index_];
    if (s.algorithm != Algorithm::Qc3 || s.mv != 12000 || is_sweep(s) || legacy_tune(LegacyKnob::Chain) < 2 || in.fc_state != fc::State::Active ||
        !qc2_held_12v({steps_.data(), count_})) return false;
    if (index_ + 1 >= count_ || steps_[index_ + 1].algorithm != Algorithm::Qc3 || steps_[index_ + 1].verdict != Verdict::Pending) return false;
    for (size_t n = index_ + 1; n < count_ && unit_of(steps_[n]) == Unit::Qc3; ++n)
        if (is_class_b_peak(steps_[n])) return steps_[n].continuous && steps_[n].verdict == Verdict::Pending;
    return false;
}
// The early ask must not cost a row its verdict. A 20 V ask that neither passed nor ended at a 12 V top (a cut, a lost source) is forgotten and
// asked again in its old place; the first row on the way down (no recorded port was pulsed down behind an unanswered 20 V ask) that fails is
// asked again in a session of its own.
bool Runner::top_undo(const Input& in, Verdict v, Reason r) {
    const bool top = r == Reason::ClassAOnly && climb_mv_ >= kClassAStuckLoMv;
    if (top_ == Top::None || stopping_ || (v != Verdict::Fail && (r != Reason::ClassAOnly || top)) ||
        (top_ == Top::Asked && !is_class_b_peak(steps_[index_]))) return false;
    top_ = Top::None;
    K2LOG("[CT] QC3 20V early: row %u asked again\n", unsigned(index_));
    steps_[index_].verdict = Verdict::Pending; steps_[index_].reason = Reason::None;
    release(in, false);
    return true;
}
size_t Runner::qc3_mode_switch(const Input& in, bool passed) const {
    if (legacy_tune(LegacyKnob::Chain) < 2 || !fc_owned_ || pd_owned_ || !attached_ || ending_ || stopping_ || cut_wait_ || race_wait_) return SIZE_MAX;
    Unit to;
    if (unit_ == Unit::Qc2) {
        const size_t i = pick();
        const Step& s = steps_[index_];
        const bool top = index_ && s.reason == Reason::ClassAOnly && s.verdict == Verdict::Skip && in.fc_state == fc::State::Negotiating &&
                         steps_[index_ - 1].algorithm == Algorithm::Qc2 && steps_[index_ - 1].mv == 12000 && steps_[index_ - 1].verdict == Verdict::Pass &&
                         in.vbus_mv >= kClassAStuckLoMv && in.vbus_mv <= kClassAStuckHiMv;
        return ((passed && in.fc_state == fc::State::Active) || top) && i != SIZE_MAX && steps_[i].group == Group::Qc3 &&
               in.pd_quiet_ms >= quiet_ms() && legacy_continues(Unit::Qc3) ? i : SIZE_MAX;
    }
    if (unit_ == Unit::Qc3 && steps_[index_].algorithm == Algorithm::Qc3) {
        // the last Class A row: the Class B rows are next, or the unit is over (no Class B planned) and the QC3+ unit is next
        if (!passed || in.fc_state != fc::State::Active) return SIZE_MAX;
        if (!qc3b_waits()) {
            const size_t i = pick();
            if (i == SIZE_MAX || unit_of(steps_[i]) != Unit::Qc3Plus) return SIZE_MAX;
        }
        to = Unit::Qc3Plus;
    } else if (unit_ == Unit::Qc3Plus) {
        if (!qc3b_waits() || (!in.fc_held && !(passed && in.fc_state == fc::State::Active))) return SIZE_MAX;
        to = Unit::Qc3;
    } else {
        return SIZE_MAX;
    }
    if (!legacy_continues(to)) return SIZE_MAX;
    size_t first = SIZE_MAX;
    for (size_t n = 0; n < count_; ++n) {
        const Step& o = steps_[n];
        if (o.verdict != Verdict::Pending) continue;
        if (to == Unit::Qc3 && unit_of(o) == Unit::Qc3Plus) return SIZE_MAX;   // QC3+ rows still to run
        if (first == SIZE_MAX && (to == Unit::Qc3Plus ? o.group == Group::Qc3Plus : o.algorithm == Algorithm::Qc3ClassB)) first = n;
    }
    return first;
}
// The next unit's row on the live session: no release, no unit gap, no handshake (the engine's join; a refused join opens the row's
// own session in request()).
void Runner::ride_session(size_t i, Unit u, const Input& in) {
    if (u != Unit::Scp) K2LOG("[CT] %s rides the %s session\n", name(u), name(unit_));
    qc3_joined_ = unit_ == Unit::Qc2;
    unit_ = u; own_cut_ = false; race_reset();
    pd_retry_ = cut_index_ = SIZE_MAX;
    unit_ms_ = in.now;
    mark_link(in); caps_gone_ms_ = in.now;
    fc_rel_ms_ = 0;
    fc_join_ = true;
    index_ = i;
    request(in);
}
// The run's one scheduler: the unit in progress goes on with its next row; when it has none left it ends with its detach, and
// the next detached state starts the next unit (docs/features/CHARGER_TEST_FLOW.md).
static constexpr bool vooc_unit(Unit u) { return kVoocUnits & bit(u); }
static constexpr bool bbk_unit(Unit u) { return vooc_unit(u) || u == Unit::Vivo; }
// Legacy -> Legacy keeps the PD-silent session (continue_legacy).
bool Runner::legacy_continues(Unit u) const {
    return mode_ == Mode::Legacy && mode(u) == Mode::Legacy && legacy_active_ && silent_;
}
// The next pending row runs in this attach: a row of the unit in progress, or a Legacy unit next() continues the session with.
bool Runner::next_rides_attach() const {
    const size_t i = pick();
    return i != SIZE_MAX && (unit_of(steps_[i]) == unit_ || legacy_continues(unit_of(steps_[i])));
}
void Runner::next(const Input& in) {
    ceil_recover_ = false;   // the release after the stage is over
    // The SVOOC ceiling stage runs once the VOOC family's session is let go: D+/D- free, VBUS back at 5 V, nothing drawn.
    if (ceiling_pending_ && attached_ && !ending_ && !pd_owned_ && !fc_owned_ && safe5(in.vbus_mv) && begin_ceiling(in)) return;
    skip_absent_pd(in);
    const size_t i = pick();
    if (i != SIZE_MAX && attached_ && !ending_ && unit_of(steps_[i]) == unit_) { index_ = i; request(in); return; }
    // Restart rules, rule 4 (end-of-unit sweep): before the PD unit closes, re-check the Withdrawn rows ONCE against the
    // list in hand (after a settle) and run the ones that came back; Withdrawn stays only for rows still not offered then.
    if (attached_ && !ending_ && mode_ == Mode::Pd && (i == SIZE_MAX || unit_of(steps_[i]) != unit_) &&
        caps_now_.valid && list_settled(in.now)) {
        unsigned back = 0;
        for (auto& s : std::span<Step>(steps_.data(), count_)) {
            if (s.verdict == Verdict::Skip && s.reason == Reason::Withdrawn && unit_of(s) == unit_ &&
                revive_withdrawn_row(s, caps_now_, in)) ++back;
        }
        if (back) {
            wd_wait_ = false;   // a revival re-arms the wait for the next re-split
            note_replan(0, 0, back);
            const size_t j = pick();
            if (j != SIZE_MAX && attached_ && !ending_ && unit_of(steps_[j]) == unit_) { index_ = j; request(in); return; }
        }
    }
    index_ = i == SIZE_MAX ? count_ : i;
    if (attached_) {
        if (pd_owned_ || fc_owned_) { release(in, false); return; }   // Done only after the 5 V confirmation
        // A re-split left rows Withdrawn and the list in force still lacks them (or has not settled yet): the unit stays open, idle at
        // 5 V in the Baseline (every poll asks again, so a returned offer is picked up above), for kWithdrawnWaitMs from the first
        // time it would have closed - then it closes with the rows Withdrawn.
        if (mode_ == Mode::Pd && !ending_ && (i == SIZE_MAX || unit_of(steps_[i]) != unit_)) {
            if (const unsigned withdrawn = count_rows(bit(unit_), bit(Verdict::Skip), int(Reason::Withdrawn))) {
                if (!wd_wait_) { wd_wait_ = true; wd_wait_ms_ = in.now; K2LOG("[CT] withdrawn wait rows=%u\n", withdrawn); }
                if (in.now - wd_wait_ms_ < kWithdrawnWaitMs) {
                    index_ = count_;
                    if (state_ != State::Baseline) { enter_baseline(in, false); pre_ms_ = 0; }
                    return;
                }
            }
        }
        if (probe_ == Probe::Pending && mode_ == Mode::Pd && safe5(in.vbus_mv)) {
            // The first Pd unit is done, back at a settled 5 V: ask the charger who it is, bounded (a failure changes no row).
            // The release (or the Baseline of a unit with no row to run) has just watched the settle, so it goes at once.
            probe_ = Probe::Closing; enter_baseline(in, !pre_ms_ && list_settled(in.now) && in.pd.state == pd::SinkState::Ready); stable_ms_ = in.now - 500; return;
        }
        // Legacy -> Legacy keeps the PD-silent session: only the D+/D- cleanup (the release above) sits in between. Any PD traffic
        // since the attach, or a VBUS that is not at 5 V, means the session is gone: detach and attach again as before.
        if (i != SIZE_MAX && legacy_continues(unit_of(steps_[i])) && safe5(in.vbus_mv) && in.pd_quiet_ms >= quiet_ms()) { continue_legacy(unit_of(steps_[i]), in); return; }
        if (legacy_exit_wanted(in)) { begin_legacy_exit(in); return; }   // the PD-silent attach ends in a 5 V contract, then the Rd-off below
        end_detach(in); return;
    }
    // No PD row is pending yet, but the EPR list (heard at the Pd attach) will add some: the Pd unit still runs once.
    if (i == SIZE_MAX && epr_stage_ == 3 && unit_ != Unit::Pd && has_unit(opts_.units, Unit::Pd)) { begin_unit(Unit::Pd, in); return; }
    // The switching check's own attach: the run ends after a legacy unit, so one Pd attach with no rows shows PD came back.
    if (i == SIZE_MAX && switch_due()) { begin_unit(Unit::Pd, in); return; }
    if (i == SIZE_MAX) { end_run(in); return; }
    begin_unit(unit_of(steps_[i]), in);
}
void Runner::skip_pending(Reason r) {
    epr_shrink();
    // Every caller ends the run (a unit's own skips are skip_unit): close it before the first skip row is written.
    if (count_rows(kAllUnits, bit(Verdict::Pending))) env_.closing(r);
    skip_rows(kAllUnits, r);
    if (!pd_skips_recorded_ || pd_skips_held_) record_pd_skips(true);
}
// The rest of the running unit is over (its charger never fell back, the offers changed, PD showed up): the run goes on.
void Runner::skip_unit(Reason r) { skip_rows(bit(unit_), r); }
void Runner::skip_legacy_units(Reason r) { skip_rows(kLegacyUnits, r); }
// The pending rows of these units, in the plan's order from row `from`, end Skip with this reason.
[[gnu::noinline]] void Runner::skip_rows(unsigned units, Reason r, size_t from) {
    epr_shrink();
    for (size_t n = from; n < count_; ++n)
        if (steps_[n].verdict == Verdict::Pending && (units & bit(unit_of(steps_[n])))) record_skip(steps_[n], r);
}
// The same with any verdict and the voltage they read.
[[gnu::noinline]] void Runner::end_rows(unsigned units, Verdict v, Reason r, int mv) {
    for (auto& s : std::span<Step>(steps_.data(), count_)) {
        if (s.verdict != Verdict::Pending || !(units & bit(unit_of(s)))) continue;
        s.verdict = v; s.reason = r;
        s.measured_mv = static_cast<uint16_t>(std::clamp(mv, 0, 65535)); env_.record(s);
    }
}
[[gnu::noinline]] unsigned Runner::count_rows(unsigned units, unsigned verdicts, int reason) const {
    unsigned n = 0;
    for (const auto& s : std::span<const Step>(steps_.data(), count_))
        n += (verdicts & bit(s.verdict)) && (units & bit(unit_of(s))) && (reason < 0 || s.reason == Reason(reason));
    return n;
}
int Runner::ufcs_asks() const {
    if (stopping_ || reason_ != Reason::None || (level() != Level::Medium && level() != Level::Deep) || count_rows(bit(Unit::Ufcs), bit(Verdict::Pending) | bit(Verdict::Running))) return 0;
    return level() == Level::Deep ? ufcs::kAsks : ufcs::kAsksInfo;
}
// The run ends while it lets go of a session. The last UFCS questions may still be going out: a second release sends the Exit now
// (ufcs_asks() is 0). Never for another session: an fc release restarts the D+/D- reset hold.
void Runner::stop_releasing(const Input& in, Reason r) {
    const bool asking = !stopping_ && in.fc_exiting && in.fc_state == fc::State::Active;
    stopping_ = true; reason_ = r; skip_pending(r);
    if (asking) env_.release(false);
}
bool Runner::legacy_row_ran() const { return count_rows(kLegacyUnits, bit(Verdict::Pass) | bit(Verdict::Fail)); }
bool Runner::unit_row_ran() const { return count_rows(bit(unit_), bit(Verdict::Pass) | bit(Verdict::Fail)); }
bool Runner::legacy_row_cut() const { return count_rows(kLegacyUnits, bit(Verdict::Fail), int(Reason::Lost)); }
// pattern pps-off-at-no-load (suspected): the per-poll latch of a PD row. Accepted = the sink waits in Transition (Accept seen, no
// PS_RDY yet) in this attach session; PS_RDY = Ready on this row's PDO; the current is the highest the port drew since the Request.
// The latches follow the level the Request out asks (level_mv): a step-walk level or a sweep point is its own Accept / PS_RDY exchange
// (walk_step / sweep_point restart row_accepted_ / row_ps_rdy_ before they ask), so a later level's PS_RDY is seen for itself.
void Runner::latch_row(const Input& in) {
    const auto& s = steps_[index_];
    if (in.session == session_ && in.pd.state == pd::SinkState::Transition) row_accepted_ = true;
    if (!row_ps_rdy_ && in.pd.state == pd::SinkState::Ready && in.pd.result == pd::SinkResult::Ok && in.pd.pos == s.pos &&
        in.pd.mv == level_mv(s)) {
        row_ps_rdy_ = true;
        note_ps_rdy(in, s);
    }
    row_max_ma_ = std::max(row_max_ma_, in.ibus_ma);
}
int Runner::level_mv(const Step& s) const { return is_sweep(s) ? sweep_mv_ : int(s.mv); }
// The first Ready edge of a level: what its PS_RDY showed. Observation only (Evidence::timing, the [CT] ps_rdy line in finish()): the
// out-of-band reading uses the row's own band, the lateness the sink's Accept / PS_RDY stamps, the inferred flag the sink's own call.
void Runner::note_ps_rdy(const Input& in, const Step& s) {
    Step at = s;
    at.mv = uint16_t(level_mv(s));
    if (!in_pass_band(at, in.vbus_mv, from_mv_)) row_timing_ |= PsRdyOutOfBand;
    if (in.pd.ps_rdy_inferred) { row_timing_ |= PsRdyInferred; return; }
    if (!in.pd.accept_at || in.pd.ps_rdy_at < in.pd.accept_at) return;   // no stamps (a Ready from before this exchange): nothing measured
    const uint32_t ms = in.pd.ps_rdy_at - in.pd.accept_at;
    if (ps_rdy_late(ms, is_epr(s.algorithm))) row_timing_ |= PsRdyLate;
    row_ps_rdy_ms_ = uint16_t(std::max<uint32_t>(row_ps_rdy_ms_, std::min<uint32_t>(ms, 65535)));
}
// A programmable row the source Accepted and never made ready, whose VBUS collapsed (under 85 % of the row's level, as a cut)
// while the port drew next to nothing: the source turned its output off for lack of load. A fixed row, a PS_RDY that was seen,
// a current drawn and a Hard Reset all stay what they were (Lost / Inline / HardReset).
bool Runner::needs_load(const Input& in) const {
    const auto& s = steps_[index_];
    const bool programmable = s.group == Group::Pd &&
        (s.algorithm == Algorithm::Pps || s.algorithm == Algorithm::SprAvs || s.algorithm == Algorithm::EprAvs);
    return programmable && row_accepted_ && !row_ps_rdy_ && row_max_ma_ < kNeedsLoadMaxMa &&
        in.vbus_mv >= 0 && in.vbus_mv < level_mv(s) * 85 / 100;
}
// The source hard-reset (or detached) in the middle of a PD row: its contract is gone. Wait for it to come back
// (recover_ lets Releasing wait for vSafe5V) and ask the row once more; a further loss ends it as before. An EPR row (the entry
// is what a Hard Reset interrupts: pattern epr-entry-hard-reset) gets kEprEntryRetries retries, each after a longer steady 5 V
// (kEprSettleMs + kEprSettleStepMs per earlier retry); every other row gets one.
bool Runner::can_retry(const Step& s) const {
    if (is_sweep(s)) return false;   // a sweep stops at the first lost source; re-running all its points would double the run
    const unsigned limit = is_epr(s.algorithm) ? kEprEntryRetries : 1;
    return (pd_retry_ == index_ ? retries_ : 0u) < limit;
}
// A PD row given up for a lost source or a reset: what the runner saw, and whether the sink still holds the contract (then the
// release goes to it anyway once VBUS reads present, sink_up). The soak's two cases left no trace of their trigger.
[[gnu::noinline]] void Runner::note_lost(const Input& in) const {
    K2LOG("[CT] pd row %u lost: vbus=%d session=%u/%u resets=%u/%u held=%u mv=%u\n", unsigned(index_), int(in.vbus_mv), unsigned(in.session),
          unsigned(session_), unsigned(link_resets(in.pd)), unsigned(resets_), unsigned(pd::user_hold(in.pd)), unsigned(in.pd.mv));
}
void Runner::pd_early_off(const Input& in) {
    pd_early_ = PdEarly::Off;
    K2LOG("[CT] early PD ask, row %u: result %u, asked again after the whole wait\n", unsigned(index_), unsigned(in.pd.result));
}
// The early ask failed without a reset (refused, or no answer in the sink's own time): the row goes back to Pending, the sink goes back to 5 V and the
// row is asked once more behind the whole wait.
bool Runner::pd_early_missed(const Input& in) {
    if (pd_early_ != PdEarly::Trying || steps_[index_].group != Group::Pd) return false;
    using R = pd::SinkResult;
    const bool epr = is_epr(steps_[index_].algorithm);
    const auto r = in.pd.result;
    if (row_ready(in, steps_[index_]) || (epr && in.pd.epr_mode && in.pd.state == pd::SinkState::Ready)) { pd_early_ = PdEarly::Free; return false; }   // a Reject in EPR mode is about the level
    if (r != R::EprFailed && r != R::Timeout && r != R::TxFailed && (epr || (r != R::Rejected && r != R::WaitExhausted))) return false;
    pd_early_off(in);
    if (r == R::Rejected) settle_until_ = in.now + kRejectSettleMs;   // as behind any Reject
    steps_[index_].verdict = Verdict::Pending;
    release(in, false);
    return true;
}
void Runner::retry_pd_row(const Input& in, bool lost) {
    if (pd_retry_ != index_) retries_ = 0;
    pd_retry_ = index_; ++retries_; end_probe();
    const auto algo = steps_[index_].algorithm;
    settle_ms_ = is_epr(algo) ? kEprSettleMs + kEprSettleStepMs * (retries_ - 1u) : 0;
    if (pd_early_ == PdEarly::Trying) {   // the early ask's reset: the settle of a first retry (500 ms for an SPR row), but none counted
        pd_early_off(in); pd_retry_ = SIZE_MAX; retries_ = 0; lost = true;
        settle_ms_ = std::max<uint32_t>(settle_ms_, 500u);
    }
    if (low_programmable(steps_[index_])) cut_index_ = index_;
    Step& s = steps_[index_];
    s.verdict = Verdict::Pending; s.reason = Reason::None;
    // A source that was lost, or a contract already made at the maximum, says nothing about the current: the row asks it again.
    if (asks_maximum(s) && !lost && state_ != State::Holding) {   // the maximum was refused or reset on: ask once more at 1 A
        K2LOG("[CT] pd row %u: %u mA failed, asking 1 A\n", unsigned(index_), unsigned(s.ma));
        s.detail = uint8_t(s.ma / 50); s.ma = kFallbackRowMa;
    }
    note_lost(in);
    pd_owned_ = false; recover_ = true; session_ = in.session;
    release(in, false);
}
// pattern preauth-list-after-reset: a source whose Xiaomi auth chain was Hard Reset (a 6 A hunt Request answered with one) announces
// its fixed PDOs alone, before the chain runs again, and the full list (APDOs included) ~0.6 s later (Xiaomi 20K, 2026-11-07). The
// rows above the cut-short list are not "offers changed": they are tolerated while the chain has not finished again, at most
// kXiaomiAuthWaitMs from the first cut-short list. The positions the list does carry are still checked row by row by the caller.
// `waiting` is set while the window is open: the next row waits for the list instead of asking a position that is not there.
bool Runner::preauth_tail(const Input& in, bool& waiting) {
    if (!xiaomi_reset_ || in.pd.xiaomi_authed) return false;
    if (!tail_at_) tail_at_ = in.now;
    waiting = in.now - tail_at_ < kXiaomiAuthWaitMs;
    return waiting;
}
bool Runner::mi_chain_wait(const Input& in) {
    if (!in.pd.xiaomi_svid) return false;
    // Chain done: the source re-announces its list right after it; the chain row gives that list kXiaomiReannounceMs.
    if (in.pd.xiaomi_authed)
        return in.xm && !in.xm->reannounced && in.now - in.xm->authed_at < kXiaomiReannounceMs;
    const uint32_t key = in.session * 1000003u + link_resets(in.pd);
    if (!auth_open_ || auth_key_ != key) { auth_open_ = true; auth_key_ = key; auth_at_ = in.now; }
    return in.now - auth_at_ < kXiaomiAuthWaitMs;
}
void Runner::end_probe() {
    if (probe_ == Probe::Running) env_.probe_identity(false);
    if (probe_ != Probe::Pending) probe_ = Probe::Off;   // Pending = still wanted, asked once at the end of the first Pd unit
}
// A legacy row's Lost recovery ended (VBUS is back at vSafe5V): open the window in which the returning Rp's new attach session is
// adopted (pattern usb-a-cuts-on-low-dpdm, kSagAdoptMs). A recovery after a PD row never opens it; any other release closes it.
void Runner::end_sag_recovery(const Input& in) {
    sag_open_ = sag_cut_ && !stopping_; sag_cut_ = false; sag_ms_ = in.now;
}
void Runner::unsafe(Reason r, bool raised) { end_probe(); end_legacy(); state_ = State::Unsafe; reason_ = r; stable_ = gone_ = false; off_ms_ = raised; skip_pending(r); }
// The release failed and VBUS is still up: open the CC, once. Never a sink's supply.
void Runner::open_port(const Input& in) {
    if (!off_ms_ || in.inline_load || in.vbus_mv <= pd::kVSafe5MaxMv) return;
    off_ms_ = 0;
    const bool ok = env_.port_off();
    K2LOG("[CT] 5V release failed vbus=%d: CC open %u\n", int(in.vbus_mv), unsigned(ok));
}
// Whatever way a run ends, the sink comes back as a normal attach: Rd on and the PD policy after a detach; the PD policy and,
// where the Rd stays, a rescan after a Legacy attach.
// A self-powered K2 never detached: the PD policy comes back with a Soft_Reset hold (no CC open, no rescan).
// rd_back false (Done and Stopped, end_run / stop_run): the run's owner releases the Rd the moment the run is over, so a detached run
// has no Rd to give back. The unit detach already restored the PD policy; an attach here would present the Rd only to have it dropped
// ~9 ms later, a pulse under a CC debounce into a charger still draining VBUS (Anker A120M, 2026-12-20, suspected latch trigger).
// Never present the Rd for less than a CC debounce only to remove it. Unsafe keeps the Rd: it stays up until the user unplugs.
// A Legacy attach that ends with rd_back false needs no rescan either: the Rd off is the source's detach, and the rescan cycles CC
// and presents the Rd again first.
void Runner::end_legacy(bool rd_back) {
    if (selfpwr_) { if (legacy_active_) env_.hold(Mode::Pd); detached_ = false; }
    else if (detached_) { detached_ = false; if (rd_back) env_.attach(Mode::Pd); }
    else if (legacy_active_) { env_.legacy_only(false); if (rd_back) env_.pd_rescan(); }
    legacy_active_ = false; ending_ = false;
}
// The switching check (kSwitchCheck): the legacy rows that passed so far. A Pd attach arms the check when more have passed since the
// previous one on a charger that had listed PD; its outcome (caps and the 5 V contract, or fail_unit) is the result, the worst kept.
unsigned Runner::legacy_passes() const { return count_rows(kLegacyUnits, bit(Verdict::Pass)); }
bool Runner::switch_on() const {   // Deep, with a PD unit and a legacy unit in the run
    bool pd = false, legacy = false;
    for (size_t n = 0; n < n_order_; ++n) (mode(order_[n]) == Mode::Pd ? pd : legacy) = true;
    return kSwitchCheck && opts_.level == Level::Deep && pd && legacy;
}
bool Runner::switch_due() const { return !selfpwr_ && evidence_.num_pdos && legacy_passes() > sw_mark_ && switch_on(); }
void Runner::switch_result(Switching v) {
    if (sw_armed_ && !switching_failed(evidence_.deep.switching)) {
        evidence_.deep.switching = v;
        for (size_t n = count_; n-- > 0;)   // the legacy unit it followed: the latest that passed a row
            if (steps_[n].verdict == Verdict::Pass && mode(unit_of(steps_[n])) == Mode::Legacy) { evidence_.deep.sw_unit = uint8_t(1 + unsigned(unit_of(steps_[n]))); break; }
    }
    sw_armed_ = false;
}
// The cable check: Deep, a Pd-mode unit in the run, a charger that listed PD, reads left. A resumed run does not read again (restore()
// marks what is left Resumed).
bool Runner::cable_due() const {
    if (!kCableCheck || opts_.level != Level::Deep || !evidence_.num_pdos || cc_next_ >= kCableIds) return false;
    for (size_t n = 0; n < n_order_; ++n) if (mode(order_[n]) == Mode::Pd) return true;
    return false;
}
void Runner::cable_next(const Input& in) {
    (void)in;
    while (cc_next_ < kCableIds) {
        const CableId k = CableId(cc_next_);
        const CableSkip why = selfpwr_ && k == CableId::None ? CableSkip::SelfPowered : env_.cable_identity(k);
        if (why == CableSkip::Ran) {
            cc_active_ = true;
            K2LOG("[CT] cable check: read %u\n", unsigned(cc_next_));
            if (selfpwr_) env_.hold(Mode::Pd); else env_.attach(Mode::Pd);
            return;
        }
        evidence_.deep.cable[cc_next_].st = why;
        K2LOG("[CT] cable check: read %u skipped (%u)\n", unsigned(cc_next_), unsigned(why));
        ++cc_next_;
    }
    cc_active_ = false;   // the check is over: the unit's own attach, with the run's identity
    if (selfpwr_) { env_.hold(mode_); return; }
    env_.identity(true);
    env_.attach(mode_);
}
void Runner::cable_record(const Input& in, const pd::SourceCaps& caps, CableSkip st, bool keep) {
    CableRead& r = evidence_.deep.cable[cc_next_];
    r.st = st;
    if (st == CableSkip::Ran) {
        r.epr = epr_capable_caps(caps);
        r.top_50ma = uint8_t(std::min(caps_top_ma(caps) / 50u, 255u));
        r.fp = caps_fingerprint(caps);
    }
    K2LOG("[CT] cable check: read %u st=%u top=%umA epr=%u fp=%04X\n", unsigned(cc_next_), unsigned(st), unsigned(r.top_50ma) * 50u,
          unsigned(r.epr), unsigned(r.fp));
    ++cc_next_; cc_active_ = false;
    if (keep) { K2LOG("[CT] cable check: the run's own cable, the unit goes on in this attach\n"); return; }
    forget_lists();   // another cable identity comes
    ending_ = false;
    begin_detach(in);   // the next read (or the unit's own attach) comes after a detach
}
void Runner::end_run(const Input& in) {
    if (evidence_.deep.switching == Switching::NotRun && switch_on()) {   // never ran: say why
        bool blocked = false;
        for (const auto& s : std::span<const Step>(steps_.data(), count_)) blocked |= s.reason == Reason::BlockedByPd;
        evidence_.deep.switching = selfpwr_ ? Switching::SelfPowered : !evidence_.num_pdos ? Switching::NoPdSource
                                 : blocked ? Switching::LegacyBlocked : resumed_ ? Switching::Resumed : Switching::NoLegacy;
    }
    if (lines_open_cause(in)) lines_open_sweep();
    end_legacy(false);
    if (!pd_skips_recorded_ || pd_skips_held_) record_pd_skips(true);
    state_ = State::Done;
}
void Runner::begin_unit(Unit u, const Input& in) {
    if (selfpwr_ && self_path(u) == SelfPath::NeedsExternalPower) {   // a row that can cut the output cannot run on the output itself
        unit_ = u; skip_unit(Reason::NeedsExternalPower); next(in); return;
    }
    unit_ = u; mode_ = mode(u); wd_wait_ = false; top_ = Top::None; race_reset();
    attached_ = silent_ = ending_ = false; attach_try_ = 0; pd_retry_ = cut_index_ = SIZE_MAX;
    rp_restart_ = false; contract_wrong_ = false; attach_max_mv_ = 0;
    pd_owned_ = fc_owned_ = recover_ = hot_ = sag_cut_ = sag_open_ = own_cut_ = false;   // a detach/attach boundary: the window does not cross it
    unit_ms_ = in.now; pre_ms_ = 0; fc_rel_ms_ = 0;
    if (mode_ == Mode::Legacy) env_.phase(Phase::Handover, index_);   // journal marker BEFORE the detach: a reboot from here is a skipped handover
    // START's own attach already presented this run's identity and its contract still stands: the first Pd unit takes it over instead of a
    // detach and an attach that end in the same place. The Deep cable check needs its own attaches.
    keep_unit_ = keep_ms_ && !detached_ && mode_ == Mode::Pd && !cable_due() && in.pd.state == pd::SinkState::Ready && in.pd.pos == 1;
    if (detached_ || keep_unit_) begin_attach(in); else begin_detach(in);
    kept_ = keep_unit_;
    if (keep_unit_) hand_ms_ = keep_ms_;   // the list was in hand since START's contract, not since the runner's first poll (known_return)
    keep_ms_ = 0; keep_unit_ = false;
}
// The next Legacy unit inside the same PD-silent attach: no detach, a gap for the D+/D- cleanup, then its first handshake.
void Runner::continue_legacy(Unit u, const Input& in) {
    const bool bias = unit_ == Unit::Ufcs && hvdcp_unit(u) && stable_ && in.now - stable_ms_ >= kEarlyBiasMs && fc_rel_ms_ && !accp_rel_ms_ && !port_cut_ &&
                      !selfpwr_ && !ceil_cycled_;
    unit_ = u; own_cut_ = false; race_reset();
    pd_owned_ = fc_owned_ = recover_ = hot_ = false; pd_retry_ = cut_index_ = SIZE_MAX;
    unit_ms_ = in.now;
    mark_link(in); caps_gone_ms_ = in.now;
    enter_baseline(in, true);
    // kLegacyGapMs of D+/D- discharge counted from the engine's reset (the fc release): a >5 V row's 500 ms back at 5 V already
    // covered it, and the engine's own RedetectHold guards the next detection anyway. The Baseline keeps kLegacyBaselineMinMs.
    const uint32_t gap = legacy_tune(LegacyKnob::GapMs), since = fc_rel_ms_ ? in.now - fc_rel_ms_ : 0;
    fc_rel_ms_ = 0;
    baseline_wait(std::max(kLegacyBaselineMinMs, gap - std::min(gap, since)), in.now, pre_ms_, stable_ms_);
    // Behind UFCS the early bias starts with the Baseline: the release has just seen the steady 5 V it asks for, after the exit was acked or
    // timed out and the UART let go of both lines. The engine refuses it until they have been at 0 V for its re-detection hold.
    if (early_ == Early::On) return;   // begun behind a port restart (poll_releasing): it goes on
    early_ = bias ? Early::Armed : Early::Off; early_ms_ = in.now - kEarlyBiasMs;
}
// Detach: Rd off, the 5 V default, then wait for the source to drop its output (VBUS below vSafe0V for kDetachDarkHoldMs).
// The Rd-off that closes a unit: every other flag the caller sets comes first, a self-powered run goes straight on from here.
void Runner::end_detach(const Input& in) { ending_ = true; begin_detach(in); }
void Runner::plan_moved_on() { ++revision_; env_.plan_changed(); }
void Runner::mark_link(const Input& in) { session_ = in.session; resets_ = link_resets(in.pd); }
// A later attach came up: the charger the last legacy exit took for dark is not.
void Runner::still_alive() { dark_ = false; }
void Runner::enter_baseline(const Input& in, bool stable) { state_ = State::Baseline; stable_ = stable; phase_ms_ = in.now; }
void Runner::begin_detach(const Input& in) {
    if (selfpwr_) {
        // The K2 runs on this source's VBUS through its pinned Rd: CC is never opened. The boundary is only a bookkeeping step; the
        // next attach is a hold (Soft_Reset or PD-silent). legacy_active_ stays so the run's end gives the PD policy back.
        attached_ = false; detached_ = true; hot_ = false; stable_ = false;
        if (ending_) { ending_ = false; next(in); } else begin_attach(in);
        return;
    }
    state_ = State::Detach; att_ms_ = in.now; sagged_ = stable_ = false; dark_wait_.begin(in.now);
    attached_ = legacy_active_ = kept_ = false;
    env_.detach();
}
// A detach with nothing to wait for: the port keeps its output up whatever the K2's Rd does. The run's first one, on a port that had VBUS with
// no Rp and no Rd of the K2's at START. The run's last one, once a detach has shown the port never goes dark (or START did), nothing of PD was
// heard, D+/D- are let go and VBUS never fell in the run. A detach between two units waits: the next attach has to be a new one.
bool Runner::no_dark_wait(const Input& in) const {
    if (sagged_ || port_moved_ || rel_rd_ || !safe5(in.vbus_mv)) return false;
    if (!ending_) return port_free_ && first_detach_;
    return dark_wait_.never_dark() && !pd_heard_ && pick() == SIZE_MAX && in.lines_free && in.fc_state == fc::State::Idle && !in.fc_exiting;
}
// What an attach went through that a source may need the whole dark time behind (rough_): a contract above 21 V, a Hard Reset of either side,
// an output that fell under vSafe5V once it had been there (a cut, a restart; a row under 5 V aside), an FCP or SCP level (its exit may
// restart the port).
void Runner::note_rough(const Input& in) {
    const bool low_row = index_ < count_ && steps_[index_].mv && steps_[index_].mv < 5000;
    if (safe5(in.vbus_mv)) up5_ = true;
    if (link_resets(in.pd) != rough_hr_) { rough_hr_ = link_resets(in.pd); rough_ = true; }
    if ((up5_ && in.vbus_mv >= 0 && in.vbus_mv < pd::kVSafe5MinMv && !low_row) || in.vbus_mv > kPlainMaxMv ||
        (in.pd.mv > kPlainMaxMv && in.pd.state == pd::SinkState::Ready)) rough_ = true;
}
void Runner::poll_detach(const Input& in) {
    if (!safe5(in.vbus_mv)) sagged_ = true;
    // No list ever heard and VBUS never left 5 V: an always-on port (A-to-C cable, Rp present), not a charger that is slow to drop.
    const bool always_on = !sagged_ && !evidence_.num_pdos;
    const bool plain = !rough_ && !rel_rd_ && in.now - att_ms_ >= kDetachOffMinMs;
    if (!dark_wait_.update(in.now, in.vbus_mv, always_on, plain ? kDetachPlainDarkMs : kDetachDarkHoldMs) && !no_dark_wait(in)) return;
    rough_ = up5_ = lx_long_ = false;   // the next attach starts clean
    detached_ = true; hot_ = false;
    if (rel_rd_) {
        rel_rd_ = false; ending_ = false;
        if (in.vbus_mv >= kUnsafeLowMv && !safe5(in.vbus_mv)) { unsafe(Reason::Release); return; }   // end_legacy() gives Rd back
        pd_owned_ = fc_owned_ = recover_ = false;
        if (stopping_) { stop_run(State::Stopped); return; }
        next(in); return;
    }
    if (ending_) { ending_ = false; next(in); }
    else begin_attach(in);
}
// D+ at 0.6 V while the attach settles (kEarlyBiasMs), while the wait behind the port restart of an FCP / SCP exit runs (poll_releasing), or
// while the Baseline behind a UFCS unit does (continue_legacy). One try. A port whose DCP check is
// still due (it went dark, no PD, no verdict yet) keeps its lines free for it. A dip, a load, a PD frame or a Hard Reset under the bias
// ends it: the engine releases the lines when this stops asking, and the unit opens its handshake after the settle as without it. The source's
// unanswered repeats of its list are no such frame (pd_fresh_ms): most PD chargers send them for 1 to 9 s of a PD-silent attach.
void Runner::early_bias(const Input& in) {
    const bool up = safe5(in.vbus_mv), heard = link_resets(in.pd) != hr_count_ || in.pd_fresh_ms < in.now - early_ms_;
    if (lx_ || in.inline_load || (!up && early_ms_)) { early_ = Early::Off; return; }
    if (!up) return;
    if (early_ == Early::On) {
        if (heard || !env_.fc_bias(false)) early_ = Early::Off;
        return;
    }
    if (!early_ms_ || heard) early_ms_ = in.now;
    const bool dcp_due = sagged_ && in.lines == Lines::Unknown && !in.pd_seen_attach && !evidence_.num_pdos;
    if (dcp_due || in.now - early_ms_ < kEarlyBiasMs) return;
    early_ = env_.fc_bias(true) ? Early::On : Early::Off;
}
void Runner::begin_attach(const Input& in) {
    state_ = State::Attach; att_ = Att::Caps; att_ms_ = in.now; stable_ = first_detach_ = false;
    rp_restart_ = false; contract_wrong_ = false; attach_max_mv_ = std::max(in.vbus_mv, 0);
    detached_ = false; legacy_active_ = mode_ == Mode::Legacy;
    early_ = hvdcp_unit(unit_) && !attach_try_ && !selfpwr_ && !ceil_cycled_ ? Early::Armed : Early::Off; early_ms_ = 0;
    ufcs_ = unit_ == Unit::Ufcs && !attach_try_ && !selfpwr_ && !ceil_cycled_ ? Early::Armed : Early::Off;
    att5_ms_ = keep_unit_ ? keep_ms_ : 0;
    if (mode_ == Mode::Pd && switch_due()) { sw_armed_ = true; sw_mark_ = uint8_t(legacy_passes()); }
    wait_ = pd::VbusWait(); wait_.begin(in.now);
    if (mode_ == Mode::Pd && (cc_active_ || cable_due())) { cable_next(in); return; }   // the cable check's own attaches come first
    if (selfpwr_) { env_.hold(mode_); return; }
    if (keep_unit_) { env_.keep_attach(); return; }
    env_.identity(mode_ != Mode::Legacy);   // the Ra mode + spoof only for the PD units (pattern ra-disables-legacy)
    env_.attach(mode_);
}
// The unit's charger never came back: the rows fail with NoReattach, or, when no list was ever heard (not a PD source), are skipped.
// A PDO 1 contract whose PS_RDY was seen during the wait (contract_wrong_, latched in poll_attach) with VBUS outside vSafe5V
// fails WrongVoltage instead (pattern shared-bus-split), with the highest VBUS seen during the wait, not the reading at the timeout.
void Runner::fail_unit(const Input& in, const pd::SourceCaps& caps, Reason reason, int measured_mv) {
    if (cc_active_) { cable_record(in, caps, CableSkip::NoCaps); return; }   // a cable read whose attach brought no list: a skip, the unit goes on
    // A source that never listed PD has nothing to re-attach to: the rows that are still pending (the Xiaomi chain row, which the
    // re-plan keeps) skip like the planned ones instead of failing "no PD after re-attach" (A-port, 2026-11-23).
    const bool no_pd = reason == Reason::NoReattach && !caps.valid && !evidence_.num_pdos;
    if (mode_ == Mode::Pd) switch_result(reason == Reason::WrongVoltage ? Switching::WrongVoltage : Switching::NoPd);
    if (late_pd_ && !caps.valid && !evidence_.num_pdos) replan_pd(caps, in, true);   // no PD source at all: the plan says NoOffer
    const int measured = reason == Reason::WrongVoltage ? std::max(attach_max_mv_, 0)
                                                        : (measured_mv >= 0 ? measured_mv : in.vbus_mv);   // -1 default: the live reading
    end_rows(bit(unit_), no_pd ? Verdict::Skip : Verdict::Fail,
             !no_pd ? reason : in.self_powered && in.pd_seen_attach ? Reason::PdGaveUp : Reason::NoOffer, measured);
    end_detach(in);
}
// Rule: the Rd-off that ends a PD-silent attach comes from a PD Ready contract, as the plain detaches that never latched the Anker A120M.
// Not for a self-powered run (the pinned Rd never opens), a source that never listed PD (a USB-A port, a bank: nothing to talk to),
// a dark or off-5 V line, or an inline load. A stop skips the wait (cancel() in State::Attach ends the run at once, the owner drops the Rd).
bool Runner::legacy_exit_wanted(const Input& in) const {
    return mode_ == Mode::Legacy && legacy_active_ && !selfpwr_ && evidence_.num_pdos > 0 && !in.inline_load && safe5(in.vbus_mv);
}
void Runner::begin_legacy_exit(const Input& in) {
    lx_ = true; lx_ms_ = in.now; lx_hr_ = link_resets(in.pd); lx_hr_ms_ = lx_dark_ms_ = 0;
    state_ = State::Attach; att_ms_ = in.now; stable_ = false;
    attached_ = legacy_active_ = false;   // the hold gives the PD policy back: the run's end has no legacy_only(false) / rescan left to do
    env_.hold(Mode::Pd);
}
void Runner::poll_legacy_exit(const Input& in, const pd::SourceCaps& caps) {
    const uint32_t waited = in.now - lx_ms_;
    if (link_resets(in.pd) != lx_hr_) { lx_hr_ = link_resets(in.pd); lx_hr_ms_ = in.now ? in.now : 1; }   // either side's Hard Reset
    const bool hr = lx_hr_ms_ != 0;
    if (hr && in.vbus_mv >= 0 && in.vbus_mv < kDipMinMv) { if (!lx_dark_ms_) lx_dark_ms_ = in.now ? in.now : 1; } else lx_dark_ms_ = 0;
    const bool gone = lx_dark_ms_ && in.now - lx_dark_ms_ >= kLegacyExitGoneMs;
    const bool contract = caps.valid && caps.active_cc && in.pd.state == pd::SinkState::Ready && in.pd.pos == 1 && safe5(in.vbus_mv);
    if (!safe5(in.vbus_mv)) lx_long_ = true;
    const bool deaf = in.deaf && !lx_long_;   // deaf ends with the source's first frame; a Hard Reset takes its own bounds
    const bool over = hr ? in.now - lx_hr_ms_ >= kLegacyExitHrMs || waited >= kLegacyExitCapMs : waited >= (deaf ? kLegacyExitDeafMs : kLegacyExitMs);
    if (!contract && !over && !gone) return;
    if (contract && hr) K2LOG("[CT] legacy exit: 5V contract in %ums after a Hard Reset, Rd off\n", unsigned(waited));
    else if (contract) K2LOG("[CT] legacy exit: 5V contract in %ums, Rd off\n", unsigned(waited));
    else K2LOG("[CT] legacy exit: no contract in %ums (%s), Rd off\n", unsigned(waited),
               gone ? K2_P("source gone") : hr ? K2_P("hard reset") : !caps.valid ? K2_P("no caps") : !safe5(in.vbus_mv) ? K2_P("VBUS off 5 V") : K2_P("not Ready at PDO 1"));
    // A Hard Reset and still no contract: the charger stopped finishing transitions and its output stays dead after the Rd-off
    // (pattern dark-with-rp-no-vbus). "no caps" without a Hard Reset is a charger whose PD stays silent after FCP, "source gone" a
    // port that cut itself: neither is reported.
    if (!contract && hr && !gone) dark_ = true;
    if (contract && !hr && pd_back_in_exit()) {
        sw_armed_ = true; sw_mark_ = uint8_t(legacy_passes());
        switch_result(Switching::Back);
        K2LOG("[CT] PD back in the legacy exit: no last PD attach\n");
    }
    lx_ = false;
    end_detach(in);
}
// The switching check at the run's end: the exit behind the last legacy unit just brought the list and the 5 V contract back, all the check's
// own attach would show (99 of 99 recorded ones did). A silent exit or one with a Hard Reset leaves it to that attach; so does a run that
// still wants a Pd attach for something else: the cable reads, the EPR list, the source probe, a withdrawn row that may return.
bool Runner::pd_back_in_exit() const {
    return pick() == SIZE_MAX && switch_due() && !cable_due() && epr_stage_ != 3 && probe_ != Probe::Pending &&
           !count_rows(kPdUnits, bit(Verdict::Skip), int(Reason::Withdrawn));
}
// A dip, a Hard Reset, a new session or another list starts the attach's 5 V clock over; the answer to our own Get_Source_Cap with the same list does not.
void Runner::attach_steady(const Input& in, const pd::SourceCaps& caps, uint32_t gap) {
    const uint32_t key = attach_key(in, caps);
    const bool up = caps.valid && safe5(in.vbus_mv);
    if (!up || key != attach_key_ || gap > 250) att5_ms_ = 0;
    if (key != attach_key_) kept_ = false;
    attach_key_ = key;
    if (!att5_ms_ && up && in.pd.state == pd::SinkState::Ready && in.pd.pos == 1) att5_ms_ = in.now ? in.now : 1;
}
void Runner::poll_attach(const Input& in, const pd::SourceCaps& caps, uint32_t gap) {   // gap: ms since the previous poll (poll_impl() has already moved last_ms_)
    if (lx_) { poll_legacy_exit(in, caps); return; }
    if (mode_ == Mode::Legacy) {
        if (in.vbus_mv > attach_max_mv_) attach_max_mv_ = in.vbus_mv;
        // After the SVOOC ceiling's Rd cycle: an output that never came back in kRecoverMs is a lost source (the run's rows
        // are skipped "source lost", the ceiling's record stays), not a charger that kept PD up ("blocked by PD" after 80 s).
        if (ceil_cycled_ && attach_max_mv_ < kUnsafeLowMv && in.now - att_ms_ >= kRecoverMs) {
            ceil_cycled_ = false;
            stop_run(State::Stopped, Reason::Lost, true);
            return;
        }
        // PD-silent: caps are heard and recorded, never acknowledged. VBUS cycles around the source's Hard Resets are expected.
        if (late_pd_ && caps.valid) replan_pd(caps, in, true);
        if (stable_tick(safe5(in.vbus_mv) && in.pd_quiet_ms >= quiet_ms() && in.fc_state == fc::State::Idle && !in.fc_exiting,
                        in.now, gap, legacy_tune(LegacyKnob::SteadyMs))) {
            if (handover_.outcome == HandoverOutcome::NotTried) handover_ = {HandoverOutcome::FellBack, in.now - unit_ms_};
            attached_ = silent_ = true; mark_link(in); hot_ = false; caps_gone_ms_ = in.now;
            still_alive();
            ceil_cycled_ = false; own_rel_ = false; reann_ = 0;
            // The first handshake waits 1000 ms after the PD-silent attach (the baseline settle is 500 of it).
            baseline_wait(legacy_tune(LegacyKnob::FirstWaitMs), in.now, pre_ms_, stable_ms_);
            enter_baseline(in, true);
            first_due_ms_ = in.now + legacy_tune(LegacyKnob::FirstWaitMs);
            return;
        }
        // Rp on the line and still no VBUS: the retry's Rd cycle now, not after the give-up wait.
        const bool rp_no_vbus = caps.active_cc && in.vbus_mv >= 0 && in.vbus_mv < pd::kVSafe0Mv && in.now - att_ms_ >= kLegacyNoVbusMs;
        if (rp_no_vbus && !selfpwr_ && !attach_try_ && handover_.outcome != HandoverOutcome::StayedPd) {
            K2LOG("[CT] Rp without VBUS %ums into the attach: Rd cycle\n", unsigned(in.now - att_ms_));
            attach_try_ = 1; begin_detach(in); return;
        }
        // User 2026-11-29: a VOOC-family / VIVO unit on a source that speaks PD gives up quicker: no longer second try (its Rd cycle
        // retry, if taken, waits kLegacyGiveUpMs too). Those protocols live on their vendors' bricks, which a PD source rarely is.
        const bool quick = bbk_unit(unit_) && (evidence_.num_pdos || caps.valid);
        if (in.now - att_ms_ < (attach_try_ && !quick ? kLegacyRetryMs : kLegacyGiveUpMs)) return;
        if (!quick && !selfpwr_ && !attach_try_ && handover_.outcome != HandoverOutcome::StayedPd) { attach_try_ = 1; begin_detach(in); return; }   // once more, longer
        if (handover_.outcome == HandoverOutcome::NotTried) handover_ = {HandoverOutcome::StayedPd, in.now - unit_ms_};
        skip_unit(Reason::BlockedByPd);
        // User 2026-11-29: a PD source that kept PD up through one VOOC-family attach keeps it up through the next ones (the attach
        // is the same PD-silent wait whatever the protocol): the family's other units are skipped with it, not waited out again.
        if (quick && vooc_unit(unit_)) skip_rows(kVoocUnits, Reason::BlockedByPd);
        end_detach(in);
        return;
    }
    // The highest VBUS of the wait and the wrong-contract latch, updated on every poll of the wait (both phases): a
    // WrongVoltage failure records the max, not the reading at the timeout, and PS_RDY at PDO 1 seen with VBUS outside
    // vSafe5V stays latched even after the source tears the port down (pattern shared-bus-split: the splitter cuts
    // VBUS+Rp before kAttachContractMs runs out, so the fail sites below cannot re-ask the sink state).
    attach_steady(in, caps, gap);
    if (in.vbus_mv > attach_max_mv_) attach_max_mv_ = in.vbus_mv;
    if (in.pd.state == pd::SinkState::Ready && in.pd.pos == 1 && !safe5(in.vbus_mv)) contract_wrong_ = true;
    if (att_ == Att::Caps) {
        const auto st = wait_.update(in.now, in.vbus_mv, caps.active_cc != 0, caps.valid);
        if (st == pd::VbusWait::State::Waiting) return;
        if (st != pd::VbusWait::State::Ready || !caps.valid || !caps.active_cc) {
            fail_unit(in, caps, contract_wrong_ ? Reason::WrongVoltage : Reason::NoReattach); return;
        }
        att_ = Att::Contract; att_ms_ = in.now;
        if (late_pd_) replan_pd(caps, in, true);
    }
    // A source-side drop (Rp gone) during the attach wait restarts the wait once (pattern slow-rp-wake: the standby
    // pull-up answers ~1.1-1.7 s after a steady Rd) instead of letting the kAttachContractMs timer run on.
    if (!caps.active_cc && !rp_restart_) {
        rp_restart_ = true; att_ = Att::Caps; att_ms_ = in.now; wait_ = pd::VbusWait(); wait_.begin(in.now);
        return;
    }
    if (att_ == Att::Ask) {
        if (!attach_ask(in, caps)) return;
        att_ = Att::Asked; att_ms_ = in.now;   // the contract wait again, on its own clock (the sink's Request on the answer)
    }
    // Caps are in (the attach requested PDO 1): wait for the 5 V contract, bounded.
    const bool settled = caps.valid && safe5(in.vbus_mv) && in.pd.state == pd::SinkState::Ready;
    const bool late = in.now - att_ms_ >= kAttachContractMs;
    if (!settled && !(late && caps.valid && safe5(in.vbus_mv))) {
        if (late) {
            // PS_RDY at PDO 1 was seen during the wait with VBUS outside vSafe5V (contract_wrong_): the source holds
            // the wrong voltage on the 5 V contract (pattern shared-bus-split) - that is not "no PD after re-attach":
            // PD came back, the voltage was wrong.
            fail_unit(in, caps, contract_wrong_ ? Reason::WrongVoltage : Reason::NoReattach);
        }
        return;
    }
    // The source read the cable on this attach: its first list may lack the cable-gated PDOs (OnePlus 120W, 2026-12-12), which only a
    // Get_Source_Cap brings. Asked once per Pd attach, before the plan follows the list; the contract is checked again after it.
    if (att_ == Att::Contract && settled && mode_ == Mode::Pd && in.cable_read) {
        att_ = Att::Ask; ask_.begin(in.now, att5_ms_ ? in.now - att5_ms_ : 0); ask_early_ = ask_again_ = false; ask_sig_ = caps_sig(caps); ask_hr_ = link_resets(in.pd);
        if (!attach_ask(in, caps)) return;
        att_ = Att::Asked;
    }
    if (cc_active_) {   // a cable read: the list is all it wanted. The last one under the run's own identity is already the unit's attach.
        const bool keep = cc_next_ + 1u == kCableIds && !selfpwr_ && !resumed_ && !in.one_wire && env_.run_identity_on();
        cable_record(in, caps, CableSkip::Ran, keep);
        if (!keep) return;
    }
    regrow_plan(caps, in);
    switch_result(Switching::Back);
    attached_ = true; mark_link(in); hot_ = false; caps_gone_ms_ = in.now; ceil_cycled_ = false;
    still_alive();
    // EPR PDOs only exist after EPR entry: an EPR-capable source on an EPR cable is entered first, then the rows are rebuilt.
    // A cable that cannot carry EPR gets no entry, only the informational list (stage 4).
    if (epr_stage_ == 3 && unit_ == Unit::Pd) decide_epr_stage(caps, in);
    enter_baseline(in, false);   // the usual 500 ms of vSafe5V, then the first row
    // They count from the contract's PS_RDY, through the Get_Source_Cap, up to kAttachTailMs behind its answer. An EPR entry comes next: all of them.
    if (att5_ms_ && att5_ms_ != in.now && epr_stage_ != 1) { stable_ = true; stable_ms_ = in.now - std::min(in.now - att5_ms_, 500 - kAttachTailMs); }
}
// The attach's Get_Source_Cap (pd::CapsAsk: the contract and the cable talk quiet 800 ms, or a vendor chain seen to its end; 3 s bound;
// Busy retried 1 s; the answer within 1.5 s). Not sent when the chain's own Get_Source_Cap already got that answer.
// Unanswered or refused is a note: the unit goes on with the list it has.
bool Runner::attach_ask(const Input& in, const pd::SourceCaps& caps) {
    const pd::CapsAsk::In a{.now = in.now, .caps_rx = in.caps_rx, .ready = caps.valid && in.pd.state == pd::SinkState::Ready,
                            .quiet = in.cable_quiet, .chain_done = in.chain_done && !ask_long_ && !ask_again_};
    // The list is still under what the cable read allows. (spoof_ma is the run's identity: the cable check's 3 A one allows 3 A, and the
    // same list there says nothing about the next attach.)
    const bool read3 = cc_active_ && CableId(cc_next_) == CableId::Cable3A;
    const bool under = in.spoof_ma >= 5000 && caps_top_ma(caps) < (read3 ? kCable3AMa : 5000u);
    if (ask_.due()) {
        // The vendor chain ends with the same question: asked after the cable read, its answer is this one
        // (Baseus 140W: 487 of 487 recorded pairs the same list).
        if (in.chain_answered && a.ready && !under && !ask_long_ && !ask_again_ && in.xm && int32_t(in.xm->authed_at - ask_.begun()) >= 0) {
            ask_.cancel();
            // In hand since before the chain's ask, so given twice, word for word: a known list (known_return). The second ask's 0.3 s were
            // what took it past kListSettleMs before the EPR entry.
            if (int32_t(in.xm->authed_at - hand_ms_) >= 0) known_sig_[0] = hand_sig_;
            K2LOG("[CT] Get_Source_Cap: the chain's own was answered (%u PDOs), not asked again\n", unsigned(caps.num_pdos));
            return true;
        }
        if (!ask_.ripe(a)) return false;
        ask_early_ = a.chain_done;
        ask_.sent(env_.ask_caps(), a);
        if (ask_.active()) return false;
    } else if (ask_.poll(a) == pd::CapsAsk::End::None) {
        return false;
    }
    using E = pd::CapsAsk::End;
    const E e = ask_.end();
    if (e == E::Skipped) return true;
    // An ask right behind the vendor chain that went wrong, or that brought the same list from a source still under what its cable
    // read allows, may have come too early: asked again after the full settle, which the rest of the run keeps.
    const bool wrong = e != E::Fresh || link_resets(in.pd) != ask_hr_;
    if (ask_early_ && (wrong || (caps_sig(caps) == ask_sig_ && under))) {
        K2LOG("[CT] Get_Source_Cap after the chain: asked again after the full settle\n");
        ask_again_ = true; ask_early_ = false; ask_.begin(in.now);
        if (wrong || !read3) ask_long_ = true;
        return false;
    }
    if (e != E::Fresh && evidence_.caps_ask_miss < 255) ++evidence_.caps_ask_miss;
    K2LOG("[CT] Get_Source_Cap %s: %u PDOs\n", e == E::Fresh ? K2_P("answered") : e == E::Unanswered ? K2_P("unanswered") : K2_P("refused"),
          unsigned(caps.valid ? caps.num_pdos : 0));
    return true;
}
// The SVOOC ceiling stage (svooc_ceiling.hpp). One stage per run, queued by finish() once the VOOC family was detected and the
// plan holds an SVOOC row. NO LOAD: the guarded trigger asks the adapter for 1.5 / 4 / 6.3 / 10.9 A in protocol words only, and
// the highest ask the adapter went on under is the result. It runs at 5 V with the family session already released.
bool Runner::ceiling_wanted() const {
    if (opts_.level == Level::Light || ceiling_done_) return false;   // Light = detection only; svooc_cap no longer gates it
    for (size_t n = 0; n < count_; ++n)
        if (steps_[n].group == Group::SuperVooc || steps_[n].group == Group::SuperVooc65) return true;
    return false;
}
bool Runner::begin_ceiling(const Input& in) {
    ceiling_pending_ = false; ceiling_done_ = true;
    evidence_.svooc_word = 0; evidence_.svooc_why = 0; evidence_.svooc_asks = 0; evidence_.svooc_vmax_mv = evidence_.svooc_stop_ms = 0;
    const uint8_t refused = env_.ceiling_start();
    if (refused) {
        evidence_.svooc_end = static_cast<uint8_t>(svooc_ceiling::End::Refused); evidence_.svooc_why = refused;
        K2LOG("[CT] svooc_cap refused why=%u\n", unsigned(refused));
        return false;
    }
    evidence_.svooc_end = static_cast<uint8_t>(svooc_ceiling::End::None);
    state_ = State::Ceiling; ceil_ms_ = in.now; ceil_stopping_ = false; ceil_end_ = svooc_ceiling::End::None; stable_ = false;
    ceil_why_ = 0;
    K2LOG("[CT] svooc_cap start\n");
    return true;
}
// What the trigger has shown so far goes to the evidence (the word only ever rises: the highest ask accepted).
void Runner::note_ceiling(const Input& in, svooc_ceiling::End e) {
    evidence_.svooc_end = static_cast<uint8_t>(e);
    evidence_.svooc_word = std::max(evidence_.svooc_word, in.svooc_word);
    evidence_.svooc_asks = std::max(evidence_.svooc_asks, in.svooc_asks);
    evidence_.svooc_vmax_mv = std::max(evidence_.svooc_vmax_mv, in.svooc_vmax_mv);
    if (in.svooc.commands) evidence_.svooc_stop_ms = in.svooc_last_ms;   // the adapter's last edge (nothing heard: 0)
    // The Runner's own guard names the cause; the trigger only saw its stop() (Abort::Stopped).
    evidence_.svooc_why = e == svooc_ceiling::End::Aborted ? (ceil_why_ ? ceil_why_ : in.svooc.abort) : uint8_t(0);
    K2LOG("[CT] svooc_cap end=%u word=%u asks=%u why=%u vmax=%umV stop=%ums\n", unsigned(evidence_.svooc_end),
          unsigned(evidence_.svooc_word), unsigned(evidence_.svooc_asks), unsigned(evidence_.svooc_why),
          unsigned(evidence_.svooc_vmax_mv), unsigned(evidence_.svooc_stop_ms));
}
void Runner::end_ceiling(const Input& in, svooc_ceiling::End e) {
    note_ceiling(in, e);
    ceil_stopping_ = false;
    // The adapter raised VBUS during the session: the release waits for a settled 5 V, and an adapter that drops its output
    // instead is brought back by an Rd cycle (poll_impl, Releasing).
    if (in.svooc_vmax_mv > pd::kVSafe5MaxMv) hot_ = true;
    ceil_recover_ = true; ceil_low_ms_ = 0;
    release(in, false);
}
void Runner::poll_ceiling(const Input& in) {
    if (!ceil_stopping_) {
        const Reason fault = base_fault(in);
        const auto e = fault != Reason::None ? svooc_ceiling::End::Aborted : svooc_ceiling::end_of(in.svooc, in.now - ceil_ms_);
        if (e == svooc_ceiling::End::None) return;
        if (fault != Reason::None)   // the record names the Runner's guard, in the trigger's own abort codes
            ceil_why_ = static_cast<uint8_t>(fault == Reason::Inline ? svooc::Abort::Sink :
                                             fault == Reason::NoMonitor ? svooc::Abort::NoMonitor : svooc::Abort::Stopped);
        if (in.svooc.running || fault != Reason::None) {   // judged, capped or faulted: ask the trigger to stop, its exit watch follows
            env_.ceiling_stop(); ceil_stopping_ = true; ceil_stop_ms_ = in.now; ceil_end_ = e;
            return;
        }
        end_ceiling(in, e);
        return;
    }
    if (!in.svooc.running || in.now - ceil_stop_ms_ >= svooc_ceiling::kExitGraceMs) end_ceiling(in, ceil_end_);
}
Step Runner::window_step() const {
    if (count_ == 0) return {};
    const size_t at = std::min(index_, count_ - 1);
    const size_t done = std::min(index_, count_);   // rows done before the index (the index sits on the next unit, or past the plan)
    switch (interlude()) {
    case Interlude::Probe: return steps_[done ? done - 1 : 0];
    default: return steps_[at];   // the ceiling's index did not move: the family row just finished
    }
}
void Runner::cancel(const Input& in) {
    // An explicit stop ends Unsafe at once, whatever VBUS reads (the fc release's rule): the sink is asked once more and the run
    // stops with its reason kept, so the page and START are free again without a host `pd release` (soak 2026-12-04).
    if (state_ == State::Unsafe) {
        K2LOG("[CT] unsafe ended by stop vbus=%d\n", int(in.vbus_mv));
        if (sink_up(in)) env_.release(true);
        open_port(in);
        ++revision_; stop_run(State::Stopped);
        return;
    }
    if (!busy() || (state_ == State::Releasing && stopping_)) return;
    end_probe();
    ++revision_;
    reason_ = Reason::Cancelled;
    if (state_ == State::Ceiling) {   // the trigger's exit watch brings the lines back to 5 V while the run is Releasing
        note_ceiling(in, svooc_ceiling::End::Cancelled);
        env_.ceiling_stop(); ceil_stopping_ = false;
        release(in, true);
        return;
    }
    if (state_ == State::Releasing) { cut_wait_ = race_wait_ = false; stop_releasing(in, reason_); return; }
    if (state_ == State::Detach || state_ == State::Attach) { stop_run(State::Stopped, Reason::None, true); return; }
    if (index_ < count_ && steps_[index_].verdict == Verdict::Running) {   // never judged: a stop is no failure of the source
        auto& s = steps_[index_];
        s.measured_mv = static_cast<uint16_t>(std::clamp(in.vbus_mv, 0, 65535));
        skip_pending(reason_);   // the run closes first: no skip is written for a run a power loss could still resume
        record_skip(s, reason_);
    }
    release(in, true);
}
void Runner::restore(const Options& o, const Evidence& e, uint32_t run_id, std::span<const Step> steps, Phase phase,
                     size_t phase_index, uint8_t resumed, size_t attempt_unit, uint8_t attempts, bool planned_reattach) {
    count_ = std::min(steps.size(), steps_.size());
    std::copy_n(steps.begin(), count_, steps_.begin());
    evidence_ = e; run_id_ = run_id; ++revision_; resumed_ = resumed; reattach_planned_ = planned_reattach; loaded_ = true; plan_frozen_ = true;
    opts_ = o;
    // A replay without the meta record (power cut between the header and it) carries no level: a Light plan names itself by its
    // rows (Advertised / LightLevel skips exist only there), so it never resumes as Medium and asks above 5 V.
    if (opts_.level == Level::Medium)
        for (const auto& s : std::span<const Step>(steps_.data(), count_))
            if (s.verdict == Verdict::Skip && (s.reason == Reason::Advertised || s.reason == Reason::LightLevel)) { opts_ = with_level(opts_, Level::Light); break; }
    opts_.units = resolve(opts_); n_order_ = opts_.units.n; order_ = opts_.units.u;
    // A resumed run re-sweeps a pending sweep row from its first point: the record starts empty, the journaled row is the plan.
    sweep_used_ = 0; n_sweep_rows_ = 0; sweep_n_ = 0; sweep_mv_ = sweep_lo_ = sweep_hi_ = 0;
    reset_run_state();
    sw_mark_ = uint8_t(legacy_passes());   // the switching check counts only what passes after the reboot: no tail attach again
    // The cable check is not read again after a reboot: what it did not read yet says so.
    cc_active_ = false; cc_next_ = 0;
    if (cable_due()) for (auto& c : evidence_.deep.cable) if (c.st == CableSkip::NotRun) c.st = CableSkip::Resumed;
    cc_next_ = uint8_t(kCableIds);
    epr_stage_ = 0; info_ = 0; info_rows_ = false;
    pd_skips_recorded_ = true; probe_ = Probe::Off;
    ceiling_done_ = true;
    unrun_rows();
    // The PPS / AVS sweeps and the step walk are PD Spec's since 2026-12-19: an older journal's pending rows of them skip, "disabled".
    for (auto& s : std::span<Step>(steps_.data(), count_))
        if (is_step_walk(s) || (is_pd_sweep(s) && s.verdict == Verdict::Pending)) record_skip(s, Reason::Disabled, is_step_walk(s) ? 0 : -1);
    // The EPR proof (the source accepted EPR entry: it checked the cable itself) is not journaled as such, but its trace is: the EPR
    // list was heard (EprTable), or EPR rows were planned (a plan only holds them for a 50 V / 5 A cable). A cable the K2 reads live
    // after the reboot still wins (epr_proven needs !cable_observed). Without the latch the pending EPR rows skipped "cable limit".
    epr_proof_ = (e.flags & EprTable) != 0;
    for (const auto& s : std::span<const Step>(steps_.data(), count_))
        if (is_epr(s.algorithm) && s.verdict != Verdict::Skip) epr_proof_ = true;
    // A run started with no list heard planned one placeholder row per PD unit (evidence: no PDOs). Those rows are not a final plan:
    // the first list heard after the resume replans them, and the EPR entry is decided with it, as in an uninterrupted run.
    late_pd_ = false;
    if (e.num_pdos == 0 && (has_unit(opts_.units, Unit::Pd) || has_unit(opts_.units, Unit::PdLow)))
        late_pd_ = count_rows(kPdUnits, bit(Verdict::Pending));
    // The power can also go after that first plan and before the EPR entry: PDO 1 carries the EPR bit, no PD row has run, and the EPR
    // rows are still the SPR list's placeholders (skipped without an entry answer). The entry was not decided yet: it is decided again.
    // They can also be there already, planned from the informational list (epr_grow): pending, but the header knows no EPR list yet.
    // A cut in an EPR row itself says that the entry was made.
    bool entry_open = false, grown = false;
    if ((e.flags & EprCapable) && !(e.flags & EprTable) && !late_pd_) {
        bool placeholders = false;
        for (const auto& s : std::span<const Step>(steps_.data(), count_)) {
            if (mode(unit_of(s)) != Mode::Pd) continue;
            if (is_epr(s.algorithm) && s.verdict == Verdict::Skip &&
                (s.reason == Reason::NoOffer || s.reason == Reason::CableLimit) && s.detail < kDetailEprOfferedRefused)
                placeholders = true;
            grown |= is_epr(s.algorithm) && s.verdict == Verdict::Pending;
        }
        if (phase != Phase::None && phase_index < count_ && is_epr(steps_[phase_index].algorithm)) grown = false;
        entry_open = (placeholders || grown) && !count_rows(kPdUnits, kRan) && has_unit(opts_.units, Unit::Pd);
        if (entry_open && grown) { epr_proof_ = false; epr_grown_ = true; }   // a guess proves nothing
    }
    if ((late_pd_ || entry_open) && (opts_.selected & (bit(Algorithm::Epr) | bit(Algorithm::EprAvs)))) epr_stage_ = 3;
    plan_frozen_ = !late_pd_ && !(entry_open && epr_stage_ == 3);   // placeholders are no plan: the list (and the EPR list after the entry) replans them, as at START
    reason_ = Reason::Lost;
    if (phase != Phase::None && phase_index < count_ && steps_[phase_index].verdict == Verdict::Pending) {
        // The loss is not the charger's verdict: it is charged to the step's unit (the count survives in the journal). Under the
        // budget the marker is voided and the row asked again after the resume; the last one takes the unit's remaining rows out.
        const Unit u = unit_of(steps_[phase_index]);
        const unsigned lost = (attempt_unit == size_t(u) ? attempts : 0) + 1;
        if (lost < kRebootBudget) {
            env_.attempt(size_t(u), uint8_t(lost));
            env_.phase(Phase::None, phase_index);
        } else {
            // The unit cannot be tested on this supply: all its rows are skipped and the next unit runs.
            skip_rows(bit(u), Reason::RebootLimit, phase_index);
            reason_ = Reason::RebootLimit;
            if (phase == Phase::Handover) handover_ = {HandoverOutcome::Reboot, 0};
        }
    }
    epr_shrink();
    index_ = 0;
    while (index_ < count_ && steps_[index_].verdict != Verdict::Pending) ++index_;
    forget_lists();
    list_tracking_ = false; flight_restart_ = wd_wait_ = false;   // the settle window is seeded by the first poll after the resume
    state_ = State::Stopped;
}
bool Runner::unfinished() const {
    return count_rows(kAllUnits, bit(Verdict::Pending) | bit(Verdict::Running));
}
[[gnu::noinline]] void Runner::unrun_rows() {
    for (auto& s : std::span<Step>(steps_.data(), count_)) if (s.verdict == Verdict::Running) s.verdict = Verdict::Pending;
}
void Runner::suspend() {
    // The unfinished step is not a verdict on the charger: back to Pending (its journal marker stays, so a reboot charges the
    // loss to it exactly like any other power loss). Nothing is released: there is no output left to hand back.
    unrun_rows();
    pd_owned_ = fc_owned_ = stopping_ = recover_ = false;
    if (selfpwr_) {   // no output to talk to: give the PD policy back, but send nothing
        if (legacy_active_) env_.legacy_only(false);
        legacy_active_ = detached_ = ending_ = false;
    } else end_legacy();
    reason_ = Reason::Lost; suspended_ = true; state_ = State::Stopped;
}
bool Runner::resumable() const {
    if (!(loaded_ || suspended_) || state_ != State::Stopped || resumed_ >= kMaxResumes) return false;
    return count_rows(kAllUnits, bit(Verdict::Pending));
}
Reason Runner::resume(const Input& in, bool confirmed) {
    if (!resumable()) return Reason::Busy;
    const Reason denied = refusal({.selected = kAllAlgorithms}, in, busy(), confirmed);
    if (denied != Reason::None) return denied;
    // A resume on a boot whose /rd.rec said Reattach is the charger test's planned re-attach, not a power loss: it is
    // counted separately (the card's re-attach flag) and never in resumed_ (the card's resume counter, the reboot budget).
    if (reattach_planned_) { reattach_planned_ = false; if (reattach_ < 255) ++reattach_; }
    else ++resumed_;
    ++revision_;
    session_ = in.session; resets_ = hr_count_ = link_resets(in.pd);
    xiaomi_seen_ = xiaomi_reset_ = x_svid_ = x_authed_ = false; tail_at_ = 0;
    // A Pd unit goes on in the live attach (the K2 booted into a 5 V contract). A Legacy unit does what an uninterrupted run does:
    // its own detach and PD-silent attach (the Rd stays held through a detach on a charger-powered K2, so it cannot loop on its
    // own; a second loss in the handover ends the unit, see restore()). The units after it attach as usual.
    const size_t first = pick();
    unit_ = first == SIZE_MAX ? Unit::Count : unit_of(steps_[first]); mode_ = unit_ == Unit::Count ? Mode::Pd : mode(unit_);
    attached_ = first != SIZE_MAX && mode_ == Mode::Pd; detached_ = ending_ = silent_ = legacy_active_ = lx_ = false; attach_try_ = 0; unit_ms_ = in.now;
    unit_time_.fill(0); time_ms_ = 0; time_pending_ = true;
    rp_restart_ = false; contract_wrong_ = false; attach_max_mv_ = 0;
    last_ms_ = phase_ms_ = in.now; stable_ = stopping_ = pd_owned_ = fc_owned_ = recover_ = sag_cut_ = sag_open_ = false;
    reason_ = Reason::None; loaded_ = false; suspended_ = false;
    selfpwr_ = in.self_powered; adopt_ = true; held_ = false; jwait_ms_ = 0;   // the page arms the spoof/cable now: that session change is not a loss
    probe_ = Probe::Off;   // a resumed run does not ask again
    state_ = State::Baseline;
    dip_open_ = dip_reading(in.vbus_mv); dip_ms_ = in.now; dip_back_ = false; dips_ = 0;
    if (!safe5(in.vbus_mv) && !dip_reading(in.vbus_mv)) { unsafe(Reason::Release); return reason_; }
    return Reason::None;
}
// The run's time per unit, one [CT] line when it ends (Done, Stopped): what each protocol cost, for the lab's speed work.
// (noinline: its 13 outgoing arguments stay out of poll()'s frame, above poll_impl's.)
[[gnu::noinline]] static void log_unit_time(const std::array<uint32_t, size_t(Unit::Count)>& t) {
    static_assert(unsigned(Unit::PdLow) + 1 == unsigned(Unit::Count), "the split line names every unit");
    K2LOG("[CT] unit ms PD %u QC2 %u QC3 %u QC3+ %u AFC %u FCP %u SCP %u VOOC %u SVOOC %u SVOOC65 %u UFCS %u VIVO %u PDlow %u\n",
          unsigned(t[0]), unsigned(t[1]), unsigned(t[2]), unsigned(t[3]), unsigned(t[4]), unsigned(t[5]), unsigned(t[6]),
          unsigned(t[7]), unsigned(t[8]), unsigned(t[9]), unsigned(t[10]), unsigned(t[11]), unsigned(t[12]));
}
void Runner::count_unit_time(uint32_t now) {
    if (busy()) {
        if (unit_ < Unit::Count && time_ms_ && now - time_ms_ < 2000) unit_time_[size_t(unit_)] += now - time_ms_;
        time_ms_ = now;
        return;
    }
    time_ms_ = 0;
    if (!time_pending_) return;
    time_pending_ = false;
    log_unit_time(unit_time_);
}
// A poll between two ticks only takes a wait forward: a 5 V state on a 5 V reading, a row whose level is held. A new attach, a
// Hard Reset, a dropped identity, a dark reading and the identity question's turns (core/survey.cpp opens the vendor's on its
// own 20 ms round) are the ticks' to see; a held START counts its 5 V on the ticks too.
bool Runner::between_evidence(const Input& in) {
    if (held_ || probing() || in.session != session_ || link_resets(in.pd) != resets_ || in.one_wire != one_wire_ ||
        in.loop_lock || in.inline_load || in.fake) return false;
    if (state_ == State::Baseline) return safe5(in.vbus_mv);
    if (state_ == State::Releasing) return safe5(in.vbus_mv) && !dark_ms_ && !ceil_low_ms_;
    if (state_ != State::Requesting && state_ != State::Holding) return false;
    const Step& s = steps_[index_];
    if (row_ready(in, s)) return in.vbus_mv >= 1000;
    if (state_ == State::Requesting && is_sweep(s) && early_on(s) && sw_early_.need > 0) sw_early_.add(in.now, in.vbus_mv);   // a sweep point's window runs from its ask
    return false;
}
bool Runner::row_ready(const Input& in, const Step& s) const {
    return s.group == Group::Pd ? in.pd.state == pd::SinkState::Ready && in.pd.result == pd::SinkResult::Ok && in.pd.pos == s.pos &&
                                      in.pd.mv == (is_sweep(s) ? sweep_mv_ : s.mv)
                                : in.fc_state == fc::State::Active;
}

void Runner::poll(Input in, const pd::SourceCaps& caps) {
    between_ = in.between;
    if (between_ && !between_evidence(in)) return;
    const auto state = state_;
    const auto reason = reason_;
    const auto index = index_;
    count_unit_time(in.now);
    if (in.one_wire && !one_wire_) one_wire_seen(in, caps);
    poll_impl(in, caps);
    if (!busy()) count_unit_time(in.now);
    // Stored rows change only with a state/index transition; timer-only polls do not invalidate reads.
    if (state_ != state || reason_ != reason || index_ != index) ++revision_;
}
// The session dropped the identity on a one-wire cable (pattern ra-on-the-cable-cc): the evidence stops naming the spoof, and a Pd attach
// still waiting for its caps under the Ra gets a fresh wait on the live wire (the source answers ~1.1 s after a steady Rd).
[[gnu::noinline]] void Runner::one_wire_seen(const Input& in, const pd::SourceCaps& caps) {
    one_wire_ = true;
    evidence_.flags = static_cast<uint8_t>(evidence_.flags & ~SpoofOn);
    evidence_.cable_mv = used_cable_mv(in); evidence_.cable_ma = used_cable_ma(in);
    // A cable check read under the Ra: the list the plain Rd brings would be recorded as that identity's, so the read ends here.
    if (cc_active_ && attaching()) { cable_record(in, caps, CableSkip::OneWire); return; }
    if (attaching() && mode_ == Mode::Pd && att_ == Att::Caps) {
        att_ms_ = in.now; wait_ = pd::VbusWait(); wait_.begin(in.now);
        K2LOG("[CT] one-wire cable: the attach wait starts again on the plain Rd\n");
    }
}
[[gnu::noinline]] void Runner::reset_run_state() {
    handover_ = {}; dark_ = false; unit_ = Unit::Count; mode_ = Mode::Pd;
    attached_ = detached_ = ending_ = silent_ = legacy_active_ = rel_rd_ = lx_ = false; attach_try_ = 0;
    no_cc_ = port_free_ = first_detach_ = port_moved_ = pd_heard_ = keep_unit_ = kept_ = up5_ = false; keep_ms_ = 0; rough_ = lx_long_ = true;   // a resumed run: the attach's past is unknown
    dark_wait_.reset();
    pd_skips_held_ = epr_grown_ = false;
    pd_owned_ = fc_owned_ = stopping_ = stable_ = recover_ = hot_ = false;
    pd_retry_ = cut_index_ = SIZE_MAX;
    cut_wait_ = cut_dark_ = false; cut_start_ms_ = cut_back_ms_ = 0; cut_retry_idx_ = SIZE_MAX; cut_tries_ = 0; cut_last_mv_ = -1; n_cut_onsets_ = 0; race_reset();
    port_cut_ = cut_ours_ = accp_level_ = false; accp_rel_ms_ = 0;
    selfpwr_ = suspended_ = adopt_ = false;
    ceiling_pending_ = ceil_stopping_ = ceil_recover_ = ceil_cycled_ = false;
    rp_restart_ = contract_wrong_ = one_wire_ = ask_again_ = ask_long_ = false; attach_max_mv_ = 0;
    forget_lists();
    list_tracking_ = flight_restart_ = wd_wait_ = false; pd_early_ = PdEarly::Free;
    sw_mark_ = 0; sw_armed_ = false;
    cc_next_ = 0; cc_active_ = false;
}

[[gnu::noinline]] bool Runner::stable_tick(bool cond, uint32_t now, uint32_t gap, uint32_t hold_ms) {
    if (!cond) { if (!between_) stable_ = false; return false; }   // between ticks a window starts and ends, never breaks
    if (!stable_ || gap > 250) { stable_ = true; stable_ms_ = now; }
    return now - stable_ms_ >= hold_ms;
}

[[gnu::noinline]] void Runner::stop_run(State st, Reason r, bool skip) {
    if (r != Reason::None) reason_ = r;
    if (skip) skip_pending(reason_);
    end_legacy(false);
    state_ = st; lx_ = false;
    pd_owned_ = fc_owned_ = recover_ = gone_ = false;
}

[[gnu::noinline]] void Runner::record_skip(Step& s, Reason r, int detail) {
    s.verdict = Verdict::Skip;
    if (s.group == Group::Ufcs && s.tries) {   // its second try never came (ready_hold): the first one's end stands
        s.verdict = Verdict::Fail; r = Reason::Request; detail = int(fc::Fail::NoReady); s.tries = 0;
    }
    s.reason = r;
    if (detail >= 0 && !is_fc_sweep(s)) s.detail = static_cast<uint8_t>(detail);   // a legacy sweep keeps its marker (no other key)
    env_.record(s);
}

[[gnu::noinline]] void Runner::send_pd_request(const Input& in, const Step& s, bool restart) {
    const auto err = env_.request_pd(pd_choice(s));
    if (err == pd::Err::Busy) {
        if (restart) flight_restart_ = true;
        busy_retry_at_ = in.now + 200;
    } else if (err != pd::Err::Ok) {
        finish(in, Verdict::Fail, Reason::Request, 128 + static_cast<uint8_t>(err));
    }
}

[[gnu::noinline]] void Runner::fail_and_recover(const Input& in, Verdict v, Reason r, uint8_t detail, bool is_pd) {
    if (is_pd) {
        if (low_programmable(steps_[index_])) cut_index_ = index_;
        note_lost(in);
        pd_owned_ = false;
    } else {
        sag_cut_ = true;
    }
    recover_ = true;
    session_ = in.session;
    finish(in, v, r, detail);
    if (state_ == State::Releasing) phase_ms_ = in.now;
}

[[gnu::noinline]] void Runner::decide_epr_stage(const pd::SourceCaps& caps, const Input& in) {
    epr_stage_ = !caps.epr && epr_capable_caps(caps) && caps.active_cc
        ? (epr_cable_unfit(in) || opts_.level == Level::Light ? 4 : 1) : 0;
    info_ = 0; info_rows_ = false;
}

[[gnu::noinline]] void Runner::epr_refused(const pd::SourceCaps& caps, const Input& in) {
    epr_stage_ = 0; epr_info_rows(caps, in);
    epr_skips(Reason::EprRefused, uint8_t(kDetailEprFail + std::min<unsigned>(in.pd.epr_fail, 7)));
}

[[gnu::noinline]] bool Runner::finish_class_b(const Input& in, const Step& s, uint8_t detail) {
    if (is_class_b_peak(s) && s.algorithm == Algorithm::Qc2ClassB && qc3_class_b_peak_passed({steps_.data(), count_})) {
        finish(in, Verdict::Fail, Reason::Qc3Only20V, detail);
        return true;
    }
    if (class_a_only(s, {steps_.data(), count_}, detail)) {
        finish(in, Verdict::Skip, Reason::ClassAOnly);
        return true;
    }
    return false;
}

[[gnu::noinline]] bool Runner::revive_withdrawn_row(Step& s, const pd::SourceCaps& caps, const Input& in) {
    const int at = s.pos >= 8 ? (caps.epr ? find_offer(caps, s) : (epr_capable_caps(caps) ? 0 : -1))
                              : find_offer(caps, s);
    if (at < 0) return false;
    if (s.pos < 8 || caps.epr) {
        const uint32_t raw = caps.pdos[static_cast<size_t>(at)].raw;
        take_offer(s, at, raw, in);
    }
    s.verdict = Verdict::Pending; s.reason = Reason::None; env_.record(s);
    return true;
}

[[gnu::noinline]] void Runner::note_replan(unsigned follow, unsigned withdrawn, unsigned back) {
    plan_moved_on();
    if (evidence_.rebalanced < 255) ++evidence_.rebalanced;
    env_.replan(follow, withdrawn, back);
}

[[gnu::noinline]] void Runner::poll_releasing(Input& in, const pd::SourceCaps& caps, uint32_t gap,
                                              bool offers_changed, bool legacy_pending, bool pd_active, bool tail_wait) {
    // The UFCS session still asks its last questions (ufcs_asks()): the release counts from its end. A source lost on one cuts its output
    // then, so 5 V has to stand its 500 ms whatever the levels were; a fall in them is waited out like any port restart.
    if (in.fc_exiting && in.fc_state == fc::State::Active) { phase_ms_ = own_rel_ms_ = in.now; hot_ = true; }
    // A non-PD source that browned out (a bank asked for a level it does not have) comes back on its own:
    // wait for vSafe5V instead of ending the run. A PD contract that vanished still stops it.
    // pattern budget-reannounce-mid-run: the sink verifies the 5 V release against VBUS and, as the last resort, sends a
    // Hard Reset of its own. That dip is the recovery of this release (the port comes back at 5 V), not a lost source.
    if (pd_owned_ && in.pd.hard_resets != rel_hr_) {
        pd_owned_ = false; recover_ = true; phase_ms_ = in.now; stable_ = false; rel_hr_ = in.pd.hard_resets;
    }
    // The SVOOC ceiling stage is over and the adapter dropped its output instead of going back to 5 V (it waits for a new
    // sink): the run's own unit boundary brings it back, Rd off and on again, with the stage's result kept.
    if (ceil_recover_ && !stopping_ && !pd_owned_ && !fc_owned_ && in.vbus_mv >= 0 && in.vbus_mv < kUnsafeLowMv) {
        if (!ceil_low_ms_) ceil_low_ms_ = in.now ? in.now : 1;
        if (in.now - ceil_low_ms_ >= svooc_ceiling::kDropMs) {
            K2LOG("[CT] svooc_cap vbus=%dmV after the stage: Rd cycle\n", int(in.vbus_mv));
            ceil_recover_ = false; ceil_low_ms_ = 0; recover_ = false; ceil_cycled_ = true;
            end_detach(in);
            return;
        }
    } else ceil_low_ms_ = 0;
    // One dark reading is no verdict: VBUS must stay dark kDarkHoldMs (a new attach session says so at once).
    const bool dark = in.vbus_mv >= 0 && in.vbus_mv < 1000;
    if (!dark) dark_ms_ = 0;
    else if (!dark_ms_) dark_ms_ = in.now ? in.now : 1;
    bool dropped = in.session != session_ || (dark && in.now - dark_ms_ >= kDarkHoldMs);
    if (dropped && pd_owned_ && !stopping_ && index_ < count_ && low_programmable(steps_[index_])) {
        // The low edge cost the source its output while the row was handed back: wait for it like a cut row.
        cut_index_ = index_; pd_owned_ = false; recover_ = true; phase_ms_ = in.now;
    }
    if (dropped && !pd_owned_ && !stopping_) {
        if (!recover_) { recover_ = true; phase_ms_ = in.now; }
        session_ = in.session; stable_ = false;
    } else if (recover_) session_ = in.session;
    // pattern output-reset-after-unanswered-scp: a PD-silent Legacy unit whose source cut its output and is back waits for the
    // announcement that may follow (kRestartCapsMs, kLegacyQuietMs after a frame, kRestartSettleMs at most) before its next row.
    if (!recover_ || pd_owned_ || mode_ != Mode::Legacy || !silent_ || !attached_) restart_dark_ = restart_wait_ = false;
    else if (in.vbus_mv >= 0 && in.vbus_mv < 1000) { restart_dark_ = true; restart_wait_ = false; }
    else if (restart_dark_ && safe5(in.vbus_mv)) {
        restart_dark_ = false; restart_wait_ = true; restart_ms_ = in.now;
        // The port settles as in a fresh attach, so the early bias runs here too; not on a port that also cuts by itself.
        const size_t i = pick();
        const bool bias = cut_ours_ && !port_cut_ && !stopping_ && !selfpwr_ && !attach_try_ && !ceil_cycled_ && i != SIZE_MAX && bias_unit(unit_of(steps_[i]));
        early_ = bias ? Early::Armed : Early::Off; early_ms_ = 0;
        K2LOG("[CT] port restart: VBUS back %dmV, next handshake after the attach settle\n", int(in.vbus_mv));
    }
    // The restarted port's D+/D- block comes back after VBUS (X865, soak test 30: a handshake ~0.2 s after the comeback found D+ high):
    // never less than a fresh PD-silent attach's settle (SteadyMs + FirstWaitMs), whatever the announcement does.
    if (restart_wait_) {
        const uint32_t back = in.now - restart_ms_;
        const bool heard = in.pd_quiet_ms < back;   // a frame since VBUS came back
        const uint32_t fresh = legacy_tune(LegacyKnob::SteadyMs) + legacy_tune(LegacyKnob::FirstWaitMs);
        restart_wait_ = back < kRestartSettleMs &&
            (back < fresh || (heard ? in.pd_quiet_ms < quiet_ms() : back < (reann_ == 2 ? quiet_ms() : kRestartCapsMs)));
    }
    // pattern reannounce-after-own-release: same wait, counted from our own release (no VBUS dip to count from).
    if (own_rel_) {
        const uint32_t since = in.now - own_rel_ms_;
        const bool heard = in.pd_quiet_ms < since;   // a frame since the release
        if (heard) reann_ = 2;
        else if (since >= kOwnReleaseCapsMs) reann_ = 1;
        own_rel_ = !stopping_ && silent_ && attached_ && mode_ == Mode::Legacy && !restart_wait_ && !restart_dark_ && since < kOwnReleaseSettleMs &&
                   (heard ? in.pd_quiet_ms < quiet_ms() : since < kOwnReleaseCapsMs);
    }
    // pattern legacy-start-races-announcement: the retried first step waits for real quiet (kLegacyQuietMs), at most kRestartSettleMs.
    if (race_wait_) race_wait_ = !stopping_ && silent_ && attached_ && mode_ == Mode::Legacy && in.now - race_ms_ < kRestartSettleMs && in.pd_quiet_ms < kLegacyQuietMs;
    const Reason changed = dropped && pd_owned_ ? Reason::Lost : in.loop_lock ? Reason::Loop :
        in.inline_load ? Reason::Inline : in.fake ? Reason::Fake :
        in.vbus_mv < 0 || in.cap_mv < 5000 ? Reason::NoMonitor : Reason::None;
    if (changed != Reason::None) stop_releasing(in, changed);
    // Offers that changed or PD that showed up end the unit's rows, not the run.
    else if (!stopping_) {
        const Reason unit_stop = offers_changed ? Reason::CapsChanged :
            legacy_pending && pd_active && !restart_wait_ && !own_rel_ && !race_wait_ && !(restart_dark_ && reann_ == 2) ? Reason::PdActive : Reason::None;
        if (unit_stop != Reason::None) skip_unit(unit_stop);
    }
    const bool early = ufcs_ == Early::Wait && int32_t(first_due_ms_ - in.now) > 0;
    if ((restart_wait_ || own_rel_ || race_wait_ || early) && !stopping_) { stable_ = false; return; }
    // The next row is a PD row and the source has not announced its list again (it just came back from a cut or a Hard Reset):
    // a request now is refused ("no source caps") and would fail the row. Wait; offers_changed ends it after kCapsReturnMs.
    bool wait_caps = false, pd_next = false, epr_next = false;
    if (!stopping_ && mode_ == Mode::Pd) {
        const size_t i = pick();
        pd_next = i != SIZE_MAX && steps_[i].group == Group::Pd && unit_of(steps_[i]) == unit_;
        wait_caps = !caps.valid && pd_next;
        if (pd_next && is_epr(steps_[i].algorithm) &&
            !in.pd.epr_mode && in.now < settle_until_) wait_caps = true;
        if (pd_next && is_mi_chain(steps_[i]) && mi_chain_wait(in)) wait_caps = true;
        if (pd_next && tail_wait) wait_caps = true;
        epr_next = pd_next && is_epr(steps_[i].algorithm);
    }
    Back5v back = pd_next ? back_at_5v(in) : Back5v::No;
    if (back == Back5v::Own && !epr_next) back = Back5v::No;
    const bool netted = back != Back5v::No && (epr_next || back != Back5v::Spr);   // asked with a safety net (pd_early_)
    const bool released = ((!pd_owned_ && !sink_up(in) && !sink_busy(in.pd)) || pd_released(in.pd)) &&
                          (!fc_owned_ || (in.fc_state == fc::State::Idle && !in.fc_exiting)) &&
                          (!ceiling_pending_ || in.lines_free);
    if (stable_ && !safe5(in.vbus_mv)) rel_dip_ = true;
    const uint32_t need = recover_ ? std::max<uint32_t>(100u, settle_ms_) : back != Back5v::No && !(netted && pd_early_ == PdEarly::Off) ? kPdBackMs :
                          (hot_ || pd_owned_) ? last_qc_back() ? kLastBackMs : 500u : 0u;
    if (stable_tick(safe5(in.vbus_mv) && released && !in.inline_load && in.cap_mv >= 5000, in.now, gap, need) && !wait_caps) {
        if (cut_wait_) cut_resolve(in);
        end_sag_recovery(in);
        pd_owned_ = fc_owned_ = recover_ = false; cut_index_ = SIZE_MAX; settle_ms_ = 0;
        if (pd_early_ != PdEarly::Off) pd_early_ = netted && need == kPdBackMs && in.now - stable_ms_ < 500 ? PdEarly::Trying : PdEarly::Free;
        if (stopping_) stop_run(State::Stopped);
        else next(in);
    }
    // A stopped run whose source went dark has no 5 V to wait for: it ends as cancelled, not as a lost source 8 s later.
    if (state_ == State::Releasing && stopping_ && !recover_ && released && in.vbus_mv >= 0 && in.vbus_mv < kUnsafeLowMv &&
        in.now - phase_ms_ >= kStopDarkMs) {
        stop_run(State::Stopped);
        return;
    }
    if (state_ == State::Releasing && !in.pd.verifying && !(wait_caps && safe5(in.vbus_mv)) && !dip_wait(in) &&
        in.now - phase_ms_ >= (recover_ ? kRecoverMs : 8000)) {
        if (cut_wait_) cut_resolve(in);
        if (recover_ && in.vbus_mv >= 0 && in.vbus_mv < 1000 && cut_index_ < count_) {
            auto& cut = steps_[cut_index_];
            cut.verdict = Verdict::Fail; cut.reason = Reason::ShutOff; cut.measured_mv = 0; env_.record(cut);
            skip_pending(Reason::ShutOff); stop_run(State::Done); cut_index_ = SIZE_MAX;
        } else if (fc_owned_ && !pd_owned_ && !selfpwr_ && mode_ == Mode::Legacy && !rel_rd_ && !in.inline_load && in.vbus_mv >= kFcLeftMinMv &&
                   !safe5(in.vbus_mv)) {
            K2LOG("[CT] release left VBUS at %dmV: Rd off\n", int(in.vbus_mv));
            rel_rd_ = true; end_detach(in);
        } else if (in.vbus_mv >= 0 && in.vbus_mv < kUnsafeLowMv) {
            stop_run(State::Stopped, Reason::Lost, true);
        } else if (safe5(in.vbus_mv) && !in.inline_load && in.cap_mv >= 5000) {
            end_sag_recovery(in);
            pd_owned_ = fc_owned_ = recover_ = false;
            if (stopping_) stop_run(State::Stopped); else next(in);
        } else unsafe(Reason::Release);
    }
}

[[gnu::noinline]] void Runner::poll_baseline(Input& in, const pd::SourceCaps& caps, uint32_t gap, bool pd_active) {
    if (epr_stage_ == 2 && link_resets(in.pd) != resets_) {
        resets_ = link_resets(in.pd); pd_owned_ = false; stable_ = false; phase_ms_ = in.now;
        epr_shrink();
        if (epr_tries_ < kEprEntryRetries) { pre_ms_ = kEprSettleMs + kEprSettleStepMs * epr_tries_; ++epr_tries_; epr_stage_ = 1; }
        else { pre_ms_ = kEprSettleMs; epr_refused(caps, in); }
        return;
    }
    if (epr_stage_ < 2 && epr_tries_ && !safe5(in.vbus_mv) && in.vbus_mv >= 1000 && in.now - phase_ms_ < kRecoverMs) {
        stable_ = false; return;
    }
    if (dip_wait(in)) { stable_ = false; return; }
    if (!safe5(in.vbus_mv)) { unsafe(Reason::Release); return; }
    if (mode_ == Mode::Pd && epr_stage_ == 0) regrow_plan(caps, in);
    if (ufcs_ == Early::Armed) { early_ufcs(in); if (state_ != State::Baseline) return; }
    if (!stable_tick(true, in.now, gap, 500 + pre_ms_)) return;
    pre_ms_ = 0;
    if (probe_ == Probe::Closing) {
        if (in.pd.state == pd::SinkState::Ready) {
            if (attach_key(in, caps) != attach_key_) kept_ = false;
            probe_ = env_.probe_identity(true) ? Probe::Running : Probe::Off;
            probe_ms_ = in.now;
            // in.probe_done was read before the start (an idle probe reads as done): judge it from the next poll on.
            if (probe_ == Probe::Running) return;
        } else if (in.now - phase_ms_ < kProbeMaxMs) return;
        else {
            probe_ = Probe::Off;
            K2LOG("[CT] identity not asked: no PD contract within %u ms\n", unsigned(kProbeMaxMs));
        }
    }
    if (probe_ == Probe::Running) {
        if (!in.probe_done && in.now - probe_ms_ < kProbeMaxMs) return;
        end_probe();
        probe_ = Probe::Vendor;   // its turn; in.vendor_busy says whether there is one, judged from the next poll on
        probe_ms_ = in.now;
        return;
    }
    if (probe_ == Probe::Vendor) {
        if (in.vendor_busy && in.now - probe_ms_ < kProbeVendorMaxMs) return;
        probe_ = Probe::Off;
        if (mode_ == Mode::Pd && epr_stage_ == 0) regrow_plan(caps, in);
    }
    if (epr_stage_ == 4) {
        if (in.pd.state != pd::SinkState::Ready) {
            if (in.now - phase_ms_ < kEprReadyMs) return;
            epr_stage_ = 0;
        } else if (!ask_info(in)) return;
        else { epr_stage_ = 0; epr_info_rows(caps, in); }
    }
    if (epr_stage_ == 1) {
        if (in.pd.state != pd::SinkState::Ready) {
            if (in.now - phase_ms_ < kEprReadyMs) return;
            epr_stage_ = 0; epr_skips(Reason::NoContract);
        } else if (!epr_cable(in) && !ask_info(in)) {
            return;
        } else {
            const auto err = env_.request_pd({0, 0, 0});
            if (err == pd::Err::Ok) { epr_stage_ = 2; epr_ms_ = in.now; pd_owned_ = true; resets_ = link_resets(in.pd); epr_grow(in); return; }
            epr_refused(caps, in);
        }
    }
    if (epr_stage_ == 2) {
        if (caps.epr && !caps.epr_partial && in.pd.epr_mode && in.pd.state == pd::SinkState::Ready &&
            in.pd.result == pd::SinkResult::Ok && !in.pd.held) {
            epr_stage_ = 0; epr_proof_ = in.epr_proof = true;
            const bool grown = epr_grown_;
            if (grown && (!in.epr_info || caps_sig(caps) != caps_sig(*in.epr_info))) epr_shrink();   // planned from another list
            replan_pd(caps, in, true);
            if (grown) plan_moved_on();   // the same rows: the journal's header still has to name the EPR list
        } else if (in.pd.state == pd::SinkState::Failed || in.now - epr_ms_ >= 8000) {
            epr_refused(caps, in);
            release(in, false); return;
        } else return;
    }
    if (attached_ && pd_active) skip_unit(Reason::PdActive);
    next(in);
}

[[gnu::noinline]] void Runner::poll_active(Input& in, uint32_t gap) {
    const auto& s = steps_[index_];
    if (ufcs_ == Early::On) {
        if (in.fc_heard || in.fc_state == fc::State::Active) ufcs_ = Early::Off;   // answered: the unit's session
        else if (link_resets(in.pd) != resets_ || int32_t(first_due_ms_ - in.now) <= int32_t(kUfcsRedetectMs)) { ufcs_again(in); return; }
    }
    if (link_resets(in.pd) != resets_) {
        if (s.group == Group::Pd && can_retry(s)) { retry_pd_row(in); return; }
        // A VOOC-family session that has heard no ident is no answer to a reset: the source reset its own PD (Blade H1 bank, 2026-12-16:
        // every ~1.25 s on the spoofed PD-silent attach, before the session and after it). The family reads blocked by PD, as when PD stays up.
        if (s.group >= Group::Vooc && s.group <= Group::SuperVooc65 && in.fc_state != fc::State::Active && !in.fc_ident) {
            skip_rows(kVoocUnits, Reason::BlockedByPd);   // its own row is Running: fail_and_recover ends it
            fail_and_recover(in, Verdict::Skip, Reason::BlockedByPd, 0, true);
            return;
        }
        fail_and_recover(in, Verdict::Fail, Reason::HardReset, 0, true);
        return;
    }
    if (!between_ && pd_early_missed(in)) return;
    // A Reject of the maximum is no verdict: the row is asked once more at 1 A, after the settle a source wants behind a Reject.
    if (s.group == Group::Pd && in.pd.state == pd::SinkState::Ready && in.pd.result == pd::SinkResult::Rejected && asks_maximum(s) &&
        can_retry(s)) {
        retry_pd_row(in);
        settle_ms_ = std::max<uint32_t>(settle_ms_, kRejectSettleMs);
        settle_until_ = in.now + kRejectSettleMs;
        return;
    }
    const bool ready = row_ready(in, s);
    Step eff = s;
    if (is_sweep(s)) eff.mv = sweep_mv_;
    if (s.group != Group::Pd && in.fc_state == fc::State::Failed && (in.fc_fail == fc::Fail::Detected || in.fc_fail == fc::Fail::NoVoltage)) {
        finish(in, Verdict::Pass, Reason::None, static_cast<uint8_t>(in.fc_fail));
        return;
    }
    if (is_scp_sweep(s) && in.fc_state == fc::State::Failed && in.fc_fail == fc::Fail::SetIgnored && in.fc_held) { sweep_untaken(in); return; }
    if (state_ == State::Requesting && sweep_to_floor(in)) return;
    if ((s.group == Group::Pd && (in.pd.state == pd::SinkState::Failed ||
        (in.pd.state == pd::SinkState::Ready && in.pd.result != pd::SinkResult::None && in.pd.result != pd::SinkResult::Ok))) ||
        (s.group != Group::Pd && in.fc_state == fc::State::Failed)) {
        if (s.group == Group::Qc3Plus && in.fc_fail == fc::Fail::NoResponse) {
            finish(in, Verdict::Skip, Reason::NoQc3Plus, static_cast<uint8_t>(in.fc_fail));
            return;
        }
        if (finish_class_b(in, s, static_cast<uint8_t>(in.fc_fail))) return;
        const auto group = s.group;
        // A UFCS charger that accepted the first try and is silent in the second: the row says what the charger did.
        if (group == Group::Ufcs && s.tries && never_answered(group, in.fc_fail)) in.fc_fail = fc::Fail::NoReady;
        const bool unanswered = never_answered(group, in.fc_fail);
        bool heard = false;
        for (size_t n = 0; n < index_; ++n) heard |= steps_[n].group == group && steps_[n].verdict == Verdict::Pass;
        const bool no_answer = silent_vooc(group, in.fc_fail) || (unanswered && !heard);
        // An SCP set the adapter's readback never showed is no proven request: a skip, not the charger's fail.
        const bool set_ignored = group == Group::Scp && in.fc_fail == fc::Fail::SetIgnored;
        const Verdict v = no_answer || set_ignored ? Verdict::Skip : Verdict::Fail;
        const size_t row = index_;
        finish(in, v, Reason::Request, group == Group::Pd ? static_cast<uint8_t>(in.pd.result) : static_cast<uint8_t>(in.fc_fail));
        if (cut_wait_ || race_wait_ || steps_[row].verdict == Verdict::Pending) return;   // held or asked again
        const Reason why = steps_[row].reason == Reason::CutNoReply ? Reason::CutNoReply : Reason::Request;   // the unit's rows take the row's cause
        const bool dead_unit = unanswered && !(heard && in.fc_fail == fc::Fail::NoHandshake);
        const int scp_above = group == Group::Scp ? scp_rows_ruled_out(s, v, static_cast<uint8_t>(in.fc_fail)) : -1;
        if (dead_unit) skip_group_rows(group, -1, static_cast<uint8_t>(in.fc_fail), why);
        else if (scp_above >= 0) skip_group_rows(group, scp_above, static_cast<uint8_t>(in.fc_fail));
        return;
    }
    const bool banded = band_ok(eff, in, gap);
    if (between_ && !banded && !is_sweep(s)) return;   // a reading outside the band proves nothing
    if (state_ == State::Requesting) {
        if (busy_retry_at_ && in.now >= busy_retry_at_) {
            if (!list_settled(in.now)) busy_retry_at_ = list_ms_ + kListSettleMs;
            else {
                busy_retry_at_ = 0;
                send_pd_request(in, s, false);
            }
        }
        // The window's samples are the ticks' alone, so it has today's spacing and count; a poll between two ticks only holds its
        // own reading against it (tail_steady).
        if (!between_ && (ready || is_qc3_sweep(s))) walk_steady_.add(in.now, in.vbus_mv);
        const bool stable = stable_tick(ready && (banded || is_sweep(s)), in.now, gap, is_sweep(s) ? kSweepHoldMs : 500u);
        if (stable || (is_sweep(s) && (sweep_early(in, ready) || (ready && sweep_settled(in)))) || legacy_proven(s, in)) {
            if (is_sweep(s)) { sweep_point(in, eff); return; }
            state_ = State::Holding; phase_ms_ = stable ? stable_ms_ : in.now - hold_ms();   // proven early: the hold is over, one more sample in the band
            if (s.group == Group::Pd) env_.hold_begin(s, progcheck::kPostMs);   // a PD row's capture freezes here (the web reads it)
        } else if (pd_proven(s, in)) {   // judged where it stands: no sample behind this one can fail it
            env_.hold_begin(s, progcheck::kPostProvenMs);
            finish(in, Verdict::Pass, Reason::None);
            return;
        }
        if (ready && is_qc3_sweep(s) && stable_ms_ == in.now) { walk_steady_.clear(); if (!between_) walk_steady_.add(in.now, in.vbus_mv); }
        if (between_) return;   // the plateau, the Class A dwell and the row's timeouts are the ticks'
        track_plateau(in, ready, s.group == Group::Pd && in.pd.held && in.pd.pos == s.pos && in.pd.mv == eff.mv &&
                      (in.pd.state == pd::SinkState::Requesting || in.pd.state == pd::SinkState::Transition), gap);
        if (is_class_b_peak(s) && in.vbus_mv >= 0) {
            climb_mv_ = static_cast<uint16_t>(std::min(in.vbus_mv, 65535));
            if (in.vbus_mv < kClassAStuckLoMv || in.vbus_mv > kClassAStuckHiMv) a_band_ms_ = 0;
            else if (!a_band_ms_) a_band_ms_ = in.now ? in.now : 1;
            if (!a_band_ms_ || (s.group != Group::Qc2 && in.fc_pending_mv < kClassATopPendingMv)) top_ms_ = 0;
            else if (!top_ms_ || gap > 250 || std::abs(in.vbus_mv - int(top_mv_)) > kClassATopFlatMv) { top_ms_ = in.now ? in.now : 1; top_mv_ = climb_mv_; }
        }
        if (state_ == State::Requesting && ready && !banded && !is_sweep(s) && plat_mv_ && in.now - plat_ms_ >= kCappedPlateauMs &&
            capped(eff, in, ready)) {
            finish(in, Verdict::Fail, Reason::Capped);
            return;
        }
        // A QC3 row that rode the QC2 session may hold a second handshake (Engine::fresh_start): the engine's own 12 s still ends it.
        const uint32_t timeout = s.group == Group::Qc2 || (s.group == Group::Qc3 && qc3_joined_) ? fc::kQc2TransitionMs + 3000 : kRequestTimeoutMs;
        const bool stuck_at_12v = is_class_b_peak(s) && a_band_ms_ && (in.now - a_band_ms_ >= kClassAStuckMs ||
            (s.group == Group::Qc2 && top_ms_ && in.now - top_ms_ >= kClassATopMs && in.now - a_band_ms_ >= kClassAStuckQc2Ms) ||
            (s.algorithm == Algorithm::Qc3ClassB && top_ms_ && in.now - top_ms_ >= kClassATopMs && qc2_held_12v({steps_.data(), count_})));
        if (state_ == State::Requesting && (in.now - phase_ms_ >= timeout || stuck_at_12v)) {
            if (!finish_class_b(in, s, 0)) {
                finish(in, Verdict::Fail, capped(eff, in, ready) ? Reason::Capped :
                                  floored(eff, in, ready) ? Reason::Floored : Reason::Timeout);
            }
        }
    } else {
        const bool renewing = s.group == Group::Pd && in.pd.held && in.pd.pos == s.pos && in.pd.mv == s.mv &&
            (in.pd.state == pd::SinkState::Requesting || in.pd.state == pd::SinkState::Transition);
        if ((!ready && !renewing) || !banded) { finish(in, Verdict::Fail, Reason::Voltage); return; }
        if (gap > 250) phase_ms_ = in.now;
        if (in.now - phase_ms_ >= hold_ms()) {
            finish(in, Verdict::Pass, Reason::None);
        }
    }
}

void Runner::poll_impl(Input& in, const pd::SourceCaps& caps) {
    if (!busy()) return;
    in.epr_proof = epr_proof_;
    if (in.pd.xiaomi_svid) xiaomi_seen_ = true;
    if (in.lines != Lines::Unknown) evidence_.dpdm = in.lines;   // the check lands on its own, often after the first D+/D- unit
    // The divider signature (Deep only): the first reading with nothing on the lines (no trigger, lines released) at vSafe5V.
    if (kDividerCheck && opts_.level == Level::Deep && evidence_.deep.divider == Divider::Unknown && in.divider != Divider::Unknown && early_ != Early::On &&
        in.fc_state == fc::State::Idle && in.lines_free && in.vbus_mv >= pd::kVSafe5MinMv && in.vbus_mv <= pd::kVSafe5MaxMv)
        evidence_.deep.divider = in.divider;
    if (in.pd.oppo_svid) evidence_.seen |= SeenOppoSvid;   // latched: a Hard Reset in the run clears the sink's own flag
    if (in.pd.qc_svid) evidence_.seen |= SeenQcSvid;
    if (early_ != Early::Off && (state_ == State::Attach || state_ == State::Baseline || state_ == State::Releasing)) early_bias(in);
    if (link_resets(in.pd) != hr_count_) { hr_count_ = link_resets(in.pd); xiaomi_reset_ = xiaomi_seen_; }
    if (in.pd.xiaomi_authed) xiaomi_reset_ = false;   // the chain ran again: the list is the real one
    if (link_resets(in.pd) == resets_) { x_svid_ = in.pd.xiaomi_svid; x_authed_ = in.pd.xiaomi_authed; }
    // Held (the page is still arming the journal): the run has not begun, so nothing in the Baseline is judged and the link is taken as
    // it is now. The PD engine keeps serving the source meanwhile. Its 500 ms of vSafe5V count here too, from the first good sample on
    // (a dip, a new session or a Hard Reset starts them over). Not on a self-powered run, whose first unit has no detach, and at Deep
    // not before the divider reading, which needs the pair at rest at 5 V.
    if (keep_ms_ && (attach_key(in, caps) != attach_key_ || !safe5(in.vbus_mv) || in.inline_load)) { keep_ms_ = 0; rough_ = true; }   // START's attach is not what it was
    if (held_ && state_ == State::Baseline) {
        (void)stable_tick(!selfpwr_ && safe5(in.vbus_mv) && in.session == session_ && link_resets(in.pd) == resets_ &&
                          !(kDividerCheck && opts_.level == Level::Deep && evidence_.deep.divider == Divider::Unknown), in.now, in.now - last_ms_, 0);
        last_ms_ = phase_ms_ = in.now; mark_link(in);
        return;
    }
    // The trackers compare one tick's sample with the one before: they, and the gap they count, are the ticks'.
    const uint32_t gap = between_ ? 0 : in.now - last_ms_;
    if (!between_) {
        last_ms_ = in.now;
        track_cut(in);
        track_dip(in);
        if (state_ != State::Detach) note_rough(in);
        if (in.vbus_mv >= 0 && in.vbus_mv < pd::kVSafe5MinMv && !(index_ < count_ && steps_[index_].mv && steps_[index_].mv < 5000)) port_moved_ = true;
    }
    if (caps.valid || in.pd_seen_attach) pd_heard_ = true;
    // Restart rules (2026-11-09), rule 1: every new list opens a settle window - no Request until the list in hand has
    // been unchanged for kListSettleMs, and each list arriving inside the window restarts it. Attach/Detach settle the
    // list on their own (poll_attach waits for caps + contract), so the window is tracked only in the run states; the
    // first run-state poll after start()/restore() seeds it (the START / resumed list is already settled).
    const bool known = known_return(in, caps);
    if (state_ != State::Detach && state_ != State::Attach) {
        caps_now_ = caps;
        if (!list_tracking_) { list_tracking_ = true; list_valid_ = caps.valid; list_sig_ = caps.valid ? caps_sig(caps) : 0; list_ms_ = 0; }
        else if (caps.valid && !caps.epr_partial && (epr_stage_ != 2 || known) &&
                 (!list_valid_ || caps_sig(caps) != list_sig_)) { list_ms_ = known ? 0 : in.now; list_sig_ = caps_sig(caps); }
        list_valid_ = caps.valid;
    }
    // The sink refuses a release while Requesting/Transition/Aborting: ask again until it lets go.
    // Only the sink: an fc release restarts the D+/D- reset hold, so it is issued once (see release()).
    if ((state_ == State::Releasing || state_ == State::Unsafe) && in.now - release_ms_ >= 250) {
        release_ms_ = in.now; if (pd_owned_ || sink_up(in)) env_.release(true);
    }
    if (in.vbus_mv >= 0 && !safe5(in.vbus_mv)) hot_ = true;   // VBUS left vSafe5V: the return needs a settle time
    // A self-powered K2 whose VBUS is gone is dying (or about to be reset): that is not the charger's verdict and not the end of
    // the run. Every unfinished row stays Pending, the journal stays open, the next steady VBUS resumes it.
    if (selfpwr_ && in.vbus_mv >= 0 && in.vbus_mv < 1000 && state_ != State::Detach && state_ != State::Attach && unfinished()) {
        suspend(); return;
    }
    if (state_ != State::Baseline) adopt_ = false;
    else if (adopt_ && in.session != session_ && in.vbus_mv >= 1000) session_ = in.session;
    if (state_ == State::Unsafe) {
        if (in.vbus_mv >= 0 && in.vbus_mv < kUnsafeLowMv) {
            if (!gone_ || gap > 250) { gone_ = true; stable_ms_ = in.now; }
            stable_ = false;
            if (in.now - stable_ms_ >= kUnsafeGoneMs) stop_run(State::Stopped);
            return;
        }
        gone_ = false;
        if (off_ms_ == 1) off_ms_ = (in.now + kPortOffMs) | 2;
        else if (off_ms_ && int32_t(in.now - off_ms_) >= 0 && !in.pd.verifying) open_port(in);
        if (stable_tick(safe5(in.vbus_mv) && !in.inline_load && pd_released(in.pd) && in.fc_state == fc::State::Idle && !in.fc_exiting, in.now, gap, 500))
            stop_run(State::Stopped);
        return;
    }
    if (state_ == State::Detach || state_ == State::Attach) {
        const Reason fault = base_fault(in);
        if (fault != Reason::None) { stop_run(State::Done, fault, true); return; }
        if (state_ == State::Detach) poll_detach(in); else poll_attach(in, caps, gap);
        return;
    }
    if (state_ == State::Ceiling) { poll_ceiling(in); return; }
    bool offers_changed = false, legacy_pending = false, tail_seen = false, tail_wait = false;
    const bool dark = in.vbus_mv >= 0 && in.vbus_mv < 1000;
    if (caps.valid || dark) caps_gone_ms_ = in.now; else if (!caps_gone_ms_) caps_gone_ms_ = in.now;
    if ((late_pd_ || (epr_stage_ == 3 && unit_ == Unit::Pd)) && attached_ && mode_ == Mode::Pd && state_ == State::Baseline &&
        ((caps.valid && list_settled(in.now)) || (!caps.valid && !dark && in.now - caps_gone_ms_ >= kCapsReturnMs))) {
        if (late_pd_) replan_pd(caps, in, true);
        if (epr_stage_ == 3 && unit_ == Unit::Pd) decide_epr_stage(caps, in);
    }
    follow_list(caps, in);   // before the check below: a list that still offers every row is not "changed"
    for (const auto& s : steps()) {
        if ((s.verdict != Verdict::Pending && s.verdict != Verdict::Running) || unit_of(s) != unit_) continue;   // a unit watches its own rows
        if (s.group != Group::Pd) { legacy_pending = true; continue; }
        if (is_mi_chain(s)) continue;   // no offer of its own: the chain row reads whatever list the source holds
        if (epr_grown_ && s.pos >= 8) continue;   // a guess while the entry runs: the list is still coming in, chunk by chunk
        if (!caps.valid && (dark || in.now - caps_gone_ms_ < kCapsReturnMs)) continue;
        if (caps.valid && !caps.epr && s.pos >= 8 && epr_capable_caps(caps) && caps.spec_rev == evidence_.wire_rev) continue;
        if (caps.valid && caps.spec_rev == evidence_.wire_rev && s.pos > caps.num_pdos) {   // the list is cut short above this row
            tail_seen = true;
            if (preauth_tail(in, tail_wait)) continue;
        }
        const bool covered = !caps.valid ? false : s.pos >= 8
            ? (caps.epr ? find_offer(caps, s) >= 0 : epr_capable_caps(caps))
            : find_offer(caps, s) >= 0;
        if (!caps.valid || caps.spec_rev != evidence_.wire_rev || !s.pos || !covered)
            offers_changed = true;
    }
    if (!tail_seen) tail_at_ = 0;
    if (epr_stage_ == 2) offers_changed = false;
    if (caps.valid && caps.epr && caps.epr_partial) offers_changed = false;
    if (flight_restart_) {
        if (index_ >= count_ || steps_[index_].verdict != Verdict::Running || steps_[index_].group != Group::Pd ||
            (state_ == State::Requesting && busy_retry_at_)) {
            flight_restart_ = false;
        } else {
            const Step& fs = steps_[index_];
            if (in.pd.held && in.pd.pos == fs.pos && in.pd.mv == fs.mv && in.pd.state == pd::SinkState::Ready) {
                flight_restart_ = false;
            } else if (list_settled(in.now) && in.pd.state != pd::SinkState::Requesting &&
                       in.pd.state != pd::SinkState::Transition) {
                flight_restart_ = false;
                send_pd_request(in, fs, true);
            }
        }
    }
    const bool pd_active = mode_ == Mode::Legacy &&
        (silent_ ? in.pd_quiet_ms < quiet_ms() : (caps.valid && caps.active_cc) || in.pd_traffic);
    if (between_ && (offers_changed || pd_active)) return;
    if (state_ == State::Releasing) {
        poll_releasing(in, caps, gap, offers_changed, legacy_pending, pd_active, tail_wait);
        return;
    }
    const bool baseline = state_ == State::Baseline;
    if (!baseline && (state_ == State::Requesting || state_ == State::Holding) && index_ < count_ && steps_[index_].group == Group::Pd)
        if (!between_) latch_row(in);
    const bool legacy_row = !baseline && steps_[index_].group != Group::Pd && !pd_owned_;
    const int level_mv = legacy_row && steps_[index_].mv ? int(steps_[index_].mv) : 5000;
    if (legacy_row && in.session != session_ && in.vbus_mv >= level_mv * 85 / 100) { session_ = in.session; sag_cut_ = true; }
    if (sag_open_ && in.now - sag_ms_ >= kSagAdoptMs) sag_open_ = false;
    if (baseline && mode_ == Mode::Legacy && !sag_open_ && in.vbus_mv >= 0 && in.vbus_mv < 5500 && !safe5(in.vbus_mv) &&
        in.now - phase_ms_ < kRecoverMs) {
        if (!unit_row_ran() && !legacy_row_cut()) { sag_open_ = own_cut_ = true; sag_ms_ = in.now; }
    }
    const bool sag_wait = (legacy_row && (in.session != session_ || in.vbus_mv < 1000)) ||
                          (baseline && mode_ == Mode::Legacy && (in.session != session_ || !safe5(in.vbus_mv)));
    if (sag_open_ && sag_wait && !in.inline_load && in.cap_mv >= 5000) {
        if (safe5(in.vbus_mv)) session_ = in.session;
        else { stable_ = false; return; }
    }
    if (baseline && in.session != session_ && dip_adopts(in)) session_ = in.session;
    const Reason core = base_fault_core(in);
    // On the EPR 50 V cable class a sample above the spec's own ceiling for the row's level (50.9 V at 48 V: the same line as the guard's)
    // is the source's finding ("over spec" at the row's end), not the cable's: the guard leaves it to the row. Other classes keep theirs.
    const unsigned spec_mv = baseline ? 0u : over_spec_limit_mv(steps_[index_]);
    const bool above_spec = spec_mv && in.vbus_mv > int(spec_mv);
    const int cable_guard = baseline ? cable_mv(in) : measured_cable_limit_mv(in, steps_[index_].algorithm);
    const Reason fault = core != Reason::None ? core :
        !baseline && in.ibus_ma > kLoadAbortMa ? Reason::Inline :
        in.session != session_ || in.vbus_mv < 1000 ? Reason::Lost : in.fake ? Reason::Fake :
        in.vbus_mv > int(pd::overcap_abort_mv(in.cap_mv)) ? Reason::OverCap :
        in.vbus_mv > cable_guard && !(above_spec && cable_guard == kEprCableGuardMv) ? Reason::CableLimit :
        !baseline && (is_epr(steps_[index_].algorithm) && !epr_cable(in)) ? Reason::CableLimit :
        !baseline && steps_[index_].group != Group::Pd && steps_[index_].group != Group::Ufcs &&
            pd_active ? Reason::PdActive : offers_changed ? Reason::CapsChanged : Reason::None;
    if (fault != Reason::None) {
        if (between_) return;   // every fault is judged on a tick's reading
        if (fault == Reason::Lost && baseline && mode_ == Mode::Legacy && !selfpwr_ && in.vbus_mv >= 0 && in.vbus_mv < 1000 &&
            !unit_row_ran() && (own_cut_ || !legacy_row_ran())) {
            if (legacy_row_ran()) skip_unit(Reason::Lost); else skip_legacy_units(Reason::PdOnly);
            stable_ = false; end_detach(in);
            return;
        }
        if (fault == Reason::Lost && !baseline && steps_[index_].group != Group::Pd && !pd_owned_) {
            fail_and_recover(in, Verdict::Fail, fault, 0, false);
            return;
        }
        if (fault == Reason::Lost && (state_ == State::Requesting || state_ == State::Holding) &&
            steps_[index_].group == Group::Pd) {
            const auto& row = steps_[index_];
            const bool cut = low_programmable(row) && in.vbus_mv < int(row.mv) * 85 / 100;
            if (can_retry(row) && !cut) { retry_pd_row(in, true); return; }
            const bool nl = !cut && needs_load(in);
            fail_and_recover(in, nl ? Verdict::Skip : Verdict::Fail, nl ? Reason::NeedsLoad : cut ? Reason::CutRecovered : fault, 0, true);
            return;
        }
        if (fault == Reason::CableLimit && !baseline) {
            auto& s = steps_[index_];
            s.verdict = Verdict::Skip; s.reason = fault;
            s.measured_mv = static_cast<uint16_t>(std::clamp(in.vbus_mv, 0, 65535));
            env_.record(s);
            release(in, false);
            return;
        }
        if (fault == Reason::PdActive || fault == Reason::CapsChanged) {
            skip_unit(fault);
            if (!baseline) finish(in, Verdict::Fail, fault); else release(in, false);
            return;
        }
        reason_ = fault;
        if (!baseline) { finish(in, Verdict::Fail, fault); stopping_ = true; skip_pending(fault); }
        else release(in, true);
        return;
    }
    if (baseline) { poll_baseline(in, caps, gap, pd_active); return; }
    poll_active(in, gap);
}
}  // namespace k2::charger_test
