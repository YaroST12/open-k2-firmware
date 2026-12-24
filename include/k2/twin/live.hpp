// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Device twin, live proof: negotiate with the charger AS the device (host-tested in tests/test_twin_live.cpp). The prediction
// (k2/twin/predict.hpp) says what the device would get; this runner makes the charger show it. Pure logic over an Input (the
// sink status, VBUS, the charger's list, the clock) and an Env (the few things it may DO), like charger_test::Runner.
//
// ONE TWIN, STEP BY STEP
//  1. Plan.     predict() against the list the charger shows now. Nothing usable, or a level above the monitor ceiling
//               (pd::fits_monitor), ends the twin as Skipped before anything is touched.
//  2. Attach.   Env::impersonate(twin) points the sink's Get_Sink_Cap answer at the twin's PDOs (pd::Sink::set_sink_cap_override;
//               its EPR objects, pd::Sink::set_sink_epr_override, answer EPR_Get_Sink_Cap),
//               then the K2 attaches afresh (Rd off until VBUS is dark, Rd on; a self-powered K2 does a Soft_Reset instead, its
//               pinned Rd never opens), so the charger reads the sink capabilities of the twin and not of the K2.
//  3. Caps.     Wait for the charger's list and the automatic 5 V contract, let a list that is not the known one settle (list_settle), then predict again on THAT list (a charger may list
//               other levels for another sink; the second prediction is the one that is requested). A twin with EPR words first
//               asks the charger's EPR list (Env::ask_epr_list, EPR_Get_Source_Cap: the attach dropped the one read before) when
//               PDO 1 says EPR capable and the cable carries more than 20 V, kEprListMs at most (epr_list_wait).
//  4. Request.  The Request predict chose, built by pd::plan_request with hunt = false: never more current than advertised,
//               never above the monitor ceiling. Accept and PS_RDY decide Refused / NoPsRdy / Reset. An AVS level carries its
//               voltage (the top of the overlap) like a PPS one; an EPR level (position 8..) is asked from SPR mode and the sink
//               enters EPR itself first (pd::Sink::trigger), answering the source's EPR_Get_Sink_Cap with the twin's EPR words.
//  5. Hold.     VBUS must sit in the level's band, continuously, for kHoldMs (a fixed level is judged on the running mean
//               kBandTauMs of charger_test, burst-mode ripple is no failure; a PPS level and 5 V on the raw sample).
//               kBandWaitMs without it: OutOfBand. A sample above pd::overcap_abort_mv, or the engine's own overvoltage
//               abort, ends the twin as Unsafe with the release already asked.
//     A source that re-announces mid-hold while the sink re-requests the SAME position (the engine keeps pos): renegotiation, the hold goes
//     on and the band is judged after the new PS_RDY; none within kRequestMs: NoPsRdy; a Hard / Soft Reset stays Reset (poll_hold).
//  6. Release.  sink_release(): back to 5 V before the next twin.
//  Vendor chain. A twin that does not declare SVID 0x2717 is proven with the K2's own vendor chain off (Env::vendor_chain: the sink's
//               proactive Discover SVIDs, which opens the Xiaomi chain on a source listing 0x2717); on again on every exit (clear_impersonation).
//               Its prediction reads the list the chain replaced too (XiaomiTrace::replaced, offered_caps).
//  0. Wake.     (only when the charger has not offered a list yet) A charger waiting on the plug, or one that holds VBUS but sent
//               no list, is woken first: Env::wake() presents Rd, the charger raises 5 V and lists, the K2 takes the 5 V contract
//               (kWakeMs for all of it). Nothing above 5 V is asked before the list is in hand; no list: the run ends as
//               Reason::NoOffer with the Rd given back (Env::unwake). It is done only after start()'s confirm, never on opening a
//               page, and never for a dual-role port (may_wake): a phone alone on the K2 must not be turned into a source. A run
//               that finished leaves the Rd to the Env's owner (the Device twins page keeps it so the list stays on screen).
//  After the last twin the K2's own Sink_Capabilities come back (impersonate(nullptr)) and the K2 attaches once more so the
//  charger's picture of its sink is the K2's again. An attach drops the EPR list read beside the SPR one, so when one was held at start
//  the run asks for it again after that last attach (epr_list_wait, kEprListMs at most) and only then ends: a prediction shown after the
//  proof is the one shown before it. The source's power claim (Source_Capabilities_Extended, the limiter's input) is dropped by an attach
//  too: one held at start is asked again (Env::ask_claim) once the K2's own vendor chain is quiet, kClaimMs at most. cancel() skips that last attach: it asks for 5 V, clears the impersonation
//  and ends; the charger keeps the twin's words until the next attach of any kind.
//
// WHAT CANNOT BE IMPERSONATED (reverse-engineered limits, kept honest in docs/features/DEVICE_TWIN.md)
//  - the PD revision of every message (the K2 answers in the revision the charger announced; the twin's own is stored but
//    not spoken), the Sink_Capabilities_Extended block (the K2's own SKEDB, the twin keeps none), and the RDO: plan_request
//    builds it without Capability Mismatch, whatever the device would set;
//  - VDMs: no Discover Identity as the device (identity impersonation is out, see the docs for what it would take);
//  - a charger that decides from D+/D-, or from a vendor protocol the device speaks, sees none of that.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/charger_test.hpp"
#include "k2/pd/caps_sane.hpp"
#include "k2/pd/pd.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/ra_guard.hpp"
#include "k2/twin/library.hpp"
#include "k2/twin/predict.hpp"
#include "k2/twin/twin.hpp"
#include "k2/core/strpack.hpp"

namespace k2::twin_hw { class HwEnv; }

namespace k2::twin::live {

inline constexpr std::uint32_t kDarkMs = pd::kDetachDarkMs, kDarkHoldMs = pd::kDetachDarkHoldMs, kDetachQuickMs = pd::kDetachQuickMs;   // the charger test's detach rule (pd::DarkWait)
inline constexpr std::uint32_t kCapsMs = 8000;      // attach -> the list and the 5 V contract
inline constexpr std::uint32_t kWakeMs = 8000;      // Rd presented to a silent charger -> its list and the 5 V contract
inline constexpr std::uint32_t kEprListMs = 1500;   // attach -> the charger's EPR list (EPR_Get_Source_Cap), when a twin needs it
inline constexpr std::uint32_t kListSettleMs = pd::kListGrowMs; // a list other than the one the run knows -> planned on (a charger may add offers ~0.4 s after the attach)
inline constexpr std::uint32_t kRequestMs = 5000;   // Request -> PS_RDY (the engine's own limits are shorter; this is the backstop)
inline constexpr std::uint32_t kHoldMs = 1000;      // in band for this long = granted
inline constexpr std::uint32_t kBandWaitMs = 4000;  // PS_RDY -> in band
inline constexpr std::uint32_t kReleaseMs = 8000;   // release -> back at 5 V
inline constexpr std::uint32_t kClaimSettleMs = 400;   // the K2's own words are back and listed -> the claim is asked (the chain starts ~220 ms after PS_RDY)
inline constexpr std::uint32_t kClaimMs = 4000;        // ... and the longest the run waits for it (chain and its re-announce included)
inline constexpr std::uint32_t kClaimAnswerMs = 1000;  // asked -> answered

// Per twin: what became of it. None = not run (the run ended before it, or there was no run).
enum class Verdict : std::uint8_t {
    None, Granted, Refused, NoPsRdy, OutOfBand, NoCaps, Reset, Unsafe, Skipped, Cancelled
};
// Why a twin was Skipped: nothing was sent for it.
enum class Skip : std::uint8_t { None, NoPrediction, AboveCeiling, RequestRefused, NoTwin };
enum class Reason : std::uint8_t { Done, Cancelled, Busy, NoOffer };   // NoOffer: the woken charger never listed (the wire's reason byte)
// Why start() said no.
enum class Refusal : std::uint8_t { None, NeedConfirm, Busy, Inline, NoMonitor, NoSource, NoTwins };

constexpr const char* name(Verdict v) {
    return strpack::names<"?",
        strpack::Of<Verdict::None, "not run">, strpack::Of<Verdict::Granted, "granted">,
        strpack::Of<Verdict::Refused, "refused">, strpack::Of<Verdict::NoPsRdy, "no PS_RDY">,
        strpack::Of<Verdict::OutOfBand, "out of band">, strpack::Of<Verdict::NoCaps, "no list">,
        strpack::Of<Verdict::Reset, "link reset">, strpack::Of<Verdict::Unsafe, "overvoltage">,
        strpack::Of<Verdict::Skipped, "skipped">, strpack::Of<Verdict::Cancelled, "cancelled">>(v);
}
constexpr const char* name(Skip s) {
    return strpack::names<"?",
        strpack::Of<Skip::None, "">, strpack::Of<Skip::NoPrediction, "nothing usable">,
        strpack::Of<Skip::AboveCeiling, "above the monitor ceiling">,
        strpack::Of<Skip::RequestRefused, "request not buildable">, strpack::Of<Skip::NoTwin, "twin unreadable">>(s);
}
constexpr const char* name(Refusal r) {
    return strpack::names<"?",
        strpack::Of<Refusal::None, "ok">, strpack::Of<Refusal::NeedConfirm, "confirm needed">,
        strpack::Of<Refusal::Busy, "busy">, strpack::Of<Refusal::Inline, "link inline">,
        strpack::Of<Refusal::NoMonitor, "no power monitor">, strpack::Of<Refusal::NoSource, "no charger">,
        strpack::Of<Refusal::NoTwins, "no twins">>(r);
}
constexpr const char* name(Reason r) {
    return strpack::names<"?",
        strpack::Of<Reason::Done, "done">, strpack::Of<Reason::Cancelled, "cancelled">,
        strpack::Of<Reason::Busy, "ports taken">, strpack::Of<Reason::NoOffer, "no offer">>(r);
}

// May the K2 present Rd to make a charger that has not offered yet show its list? A charger waiting on the plug (Rp steady, VBUS
// dark), or VBUS up with no list, with no sink behind the K2. Never a dual-role port: a phone alone on the K2 toggles Rp looking for
// a partner, and presenting Rd would make it source VBUS (Learn from device depends on it staying a device).
constexpr bool may_wake(raguard::WaitKind wait, int vbus_mv, bool inline_link) {
    if (inline_link || wait == raguard::WaitKind::DualRolePort) return false;
    return wait == raguard::WaitKind::ChargerWaiting || vbus_mv >= 1000;
}

inline constexpr std::uint16_t kXiaomiSvid = 0x2717;
// Does the twin's stored Discover SVIDs answer (the first six) hold `svid`? A twin made up or learned without Identify holds none.
[[gnu::noinline]] constexpr bool declares_svid(const Twin& t, std::uint16_t svid) {
    for (std::size_t i = 0; i < t.decl.n_svids && i < t.decl.svids.size(); ++i)
        if (t.decl.svids[i] == svid) return true;
    return false;
}

// What one twin's run left (8 bytes; the table is indexed by the twin's number).
struct Slot {
    Verdict verdict = Verdict::None;
    Skip skip = Skip::None;
    std::uint16_t measured_mv = 0;   // the VBUS level the verdict rests on (0 = none measured)
    std::uint16_t asked_mv = 0, asked_ma = 0;   // the level the run asked for (0 = it never asked)
};
// The verdict is about the level the run asked for, not about a prediction made later on a longer list: `o` takes that level.
inline void to_asked(const Slot& s, Outcome& o) {
    if (!s.asked_mv) return;
    o.mv = s.asked_mv;
    o.ma = s.asked_ma;
    o.mw = math::mw_of(o.mv, o.ma);
}

// The list the charger offers the device itself. A device that does not declare 0x2717 never runs that chain, and its proof
// holds the K2's off (Env::vendor_chain), so what only the chain got is not for it.
inline pd::SourceCaps offered_caps(const Twin& t, const pd::SourceCaps& caps, std::span<const std::uint32_t> before) {
    pd::SourceCaps c = caps;
    if (!c.valid || before.empty() || declares_svid(t, kXiaomiSvid)) return c;
    c.epr = c.epr_partial = false;   // the chain's list was an SPR one: an EPR list in hand is read beside it
    c.pdos = {};
    c.num_pdos = static_cast<std::uint8_t>(std::min<std::size_t>(before.size(), c.pdos.size()));
    for (std::size_t i = 0; i < c.num_pdos; ++i) c.pdos[i] = pd::decode_pdo(before[i]);
    return c;
}

struct Input {
    std::uint32_t now = 0;
    int vbus_mv = -1;                         // power::vbus_fast_mv(), -1 unknown
    const pd::SourceCaps* caps = nullptr;     // the charger's list as it is now
    std::span<const std::uint32_t> before_chain{};   // XiaomiTrace::replaced(): the list a device without that SVID is offered
    const pd::SourceCaps* epr = nullptr;      // the EPR list read beside it (EPR_Get_Source_Cap), nullptr = none: no EPR level is planned
    std::uint32_t caps_seq = 0;               // fusb302::caps_count(): moves with every Source_Capabilities
    std::uint32_t session = 0;                // fusb302::session(): moves with every attach and detach
    pd::SinkStatus sink{};
    Facts facts{};                            // the source's power claim and the cable in the path
    std::uint32_t cap_mv = 0;                 // the monitor ceiling (pd::request_cap_mv)
    bool self_powered = false;
    bool busy = false;                        // another tool owns the ports (charger test, FC release)
    bool inline_link = false;                 // a real sink sits behind the K2
    bool chain_busy = false;                  // the K2's own vendor chain is active or just ended (a message of ours would land in the source's re-announce slot)
    bool wakeable = false;                    // may_wake(): a silent charger the K2 may wake with its own Rd (only read without a list)
};

// The firmware has one Env, twin_hw::HwEnv, and calls it directly (no vtable); host tests keep virtual dispatch.
#ifdef __arm__
#define K2_TWIN_ENV_VIRTUAL
#define K2_TWIN_ENV_PURE
#define K2_TWIN_ENV_OVERRIDE
using EnvT = twin_hw::HwEnv;
#else
#define K2_TWIN_ENV_VIRTUAL virtual
#define K2_TWIN_ENV_PURE = 0
#define K2_TWIN_ENV_OVERRIDE override
class Env;
using EnvT = Env;
#endif

class Env {
public:
    K2_TWIN_ENV_VIRTUAL bool load(std::uint8_t seq, Twin& out) K2_TWIN_ENV_PURE;
    // The sink answers Get_Sink_Cap with this twin's PDOs until the next call; nullptr = the K2's own. The Env keeps the words
    // (pd::Sink does not copy them).
    K2_TWIN_ENV_VIRTUAL void impersonate(const Twin* t) K2_TWIN_ENV_PURE;
    K2_TWIN_ENV_VIRTUAL void detach() K2_TWIN_ENV_PURE;                // Rd off, 5 V default, VBUS dark (charger test unit_detach)
    K2_TWIN_ENV_VIRTUAL void attach() K2_TWIN_ENV_PURE;                // Rd on as a fresh PD attach (unit_attach(false))
    K2_TWIN_ENV_VIRTUAL void hold() K2_TWIN_ENV_PURE;                  // a self-powered K2's boundary: Soft_Reset, Rd kept (unit_hold(false))
    K2_TWIN_ENV_VIRTUAL pd::Err request(pd::Choice c) K2_TWIN_ENV_PURE;
    // Ask the charger's EPR list beside the SPR one (EPR_Get_Source_Cap in SPR mode, informational, no EPR entry): the answer shows in
    // Input::epr and Input::sink.epr_info. Busy = the sink's one-message gate is taken now (asked again on the next poll).
    K2_TWIN_ENV_VIRTUAL pd::Err ask_epr_list() { return pd::Err::Busy; }
    K2_TWIN_ENV_VIRTUAL void release() K2_TWIN_ENV_PURE;               // back to 5 V
    // Ask the source's power claim again (Get_Source_Cap_Extended): an attach drops it and the limiter of a prediction reads it. The answer
    // shows in Input::facts.claim_w. Busy = refused now (asked again on the next poll).
    K2_TWIN_ENV_VIRTUAL pd::Err ask_claim() { return pd::Err::Busy; }
    // The K2's own vendor chain (the proactive Discover SVIDs and the Xiaomi 0x2717 chain it opens) is no behaviour of the device being
    // proven. false = the sink starts none of its own while the twin is impersonated (a charger's own requests are answered as always);
    // true = back to normal. Called with false before the first attach of a twin that does not declare SVID 0x2717, and with true on
    // every way out (the K2's own words restored, cancel, ports taken), so a run never leaves it off.
    K2_TWIN_ENV_VIRTUAL void vendor_chain(bool allowed) { (void)allowed; }
    K2_TWIN_ENV_VIRTUAL void record(std::uint8_t seq, const Slot& s) K2_TWIN_ENV_PURE;   // a twin ended
    // Wake a charger that has not offered: present Rd (rd_for_run(true)); the START path then takes its 5 V contract. False = the
    // driver refused (a sink is inline): nothing was changed.
    K2_TWIN_ENV_VIRTUAL bool wake() { return false; }
    // Give the Rd back after a wake that failed or was cut short (cancel, ports taken). A run that finished (Reason::Done) does not
    // call this: finished() is the owner's moment to keep or release it.
    K2_TWIN_ENV_VIRTUAL void unwake() {}
    K2_TWIN_ENV_VIRTUAL void finished(Reason) {}
protected:
    ~Env() = default;
};

#ifdef __arm__
}  // namespace k2::twin::live
namespace k2::twin_hw {
class HwEnv final {
public:
    bool load(std::uint8_t seq, twin::Twin& out);
    void impersonate(const twin::Twin* t);
    void detach();
    void attach();
    void hold();
    pd::Err request(pd::Choice c);
    pd::Err ask_epr_list();
    pd::Err ask_claim();
    void release();
    void vendor_chain(bool allowed);
    void record(std::uint8_t seq, const twin::live::Slot& s);
    bool wake();
    void unwake();
    void finished(twin::live::Reason why);
    void keep_wake(bool keep) { keep_wake_ = keep; }
    bool held() const { return held_; }
    void drop_held() { held_ = false; }
private:
    bool woke_ = false;
    bool keep_wake_ = false;
    bool held_ = false;
};
}  // namespace k2::twin_hw
namespace k2::twin::live {
#endif

class Runner {
public:
    // Starts a run over `seqs` (twin numbers, in this order, at most kCapacity). Needs the confirm: the run changes the contract.
    Refusal start(EnvT& env, std::span<const std::uint8_t> seqs, const Input& in, bool confirmed) {
        if (running()) return Refusal::Busy;
        if (seqs.empty()) return Refusal::NoTwins;
        if (in.busy) return Refusal::Busy;
        if (in.inline_link) return Refusal::Inline;
        if (in.vbus_mv < 0 || in.cap_mv < 5000) return Refusal::NoMonitor;
        const bool listed = in.caps != nullptr && in.caps->valid;
        // No list yet: only a charger the K2 may wake. A list in hand needs VBUS up as before.
        if (listed ? in.vbus_mv < 1000 : !in.wakeable) return Refusal::NoSource;
        if (!confirmed) return Refusal::NeedConfirm;
        env_ = &env;
        n_ = static_cast<std::uint8_t>(std::min<std::size_t>(seqs.size(), order_.size()));
        // The other twins keep what this charger showed for them while it is still the attach the last run ended on. Without a list the
        // charger may be another one.
        if (!listed || in.session != session_) slots_ = {};
        session_ = in.session;
        after_ = After::Kept;
        for (std::size_t i = 0; i < n_; ++i) {
            order_[i] = seqs[i];
            slots_[order_[i]] = {};
        }
        idx_ = 0;
        dark_.reset();
        detached_ = false;
        restoring_ = false;
        impersonating_ = false;
        woke_ = false;
        epr_before_ = in.epr != nullptr && in.epr->valid && in.epr->epr;
        claim_before_ = in.facts.claim_w != 0;
        full_sig_ = listed ? pd::caps_sig(*in.caps, true) : 0;
        full_n_ = listed ? in.caps->num_pdos : std::uint8_t(0);
        listed_at_ = 0;
        if (!listed) {
            if (!env.wake()) return Refusal::Inline;   // the driver refused (a sink is inline): nothing changed
            woke_ = true;
            caps_seq0_ = in.caps_seq;
            phase_ = Phase::Wake;
            phase_at_ = in.now;
            reason_ = Reason::Done;
            return Refusal::None;
        }
        next_twin(in);
        return Refusal::None;
    }

    // The verdicts are about the charger on the attach the run ended on: the one owner of that, for the page, its list and the results
    // on the wire. Told every tick without a run: the attach now, and whether a charger listed on it. Another attach drops them all, but
    // the end the K2 itself gave its attach does not (the same silent charger is still on the plug): there the next list does.
    void attach_now(std::uint32_t session, bool listed) {
        if (session == session_ && after_ != After::Attaching) return;
        if (!listed && after_ != After::Kept) return;
        if (after_ != After::Attaching) slots_ = {};
        after_ = After::Kept;
        session_ = session;
    }
    void rd_released() { after_ = After::Released; }   // the Rd a woken charger's run left on went back

    // Twin `seq` was saved new, replaced or deleted: a number is reused, a verdict is not.
    void forget(std::uint8_t seq) { slots_[seq <= kCapacity ? seq : 0] = {}; }

    bool running() const { return phase_ != Phase::Idle && phase_ != Phase::Done; }
    const Slot& slot(std::uint8_t seq) const { return slots_[seq <= kCapacity ? seq : 0]; }
    std::uint8_t current() const { return running() && idx_ < n_ ? order_[idx_] : 0; }   // the twin being proven (0 = none)
    std::uint8_t count() const { return n_; }
    // Position in the run, for the screen: twins finished and in total.
    std::uint8_t done_count() const { return std::min<std::uint8_t>(idx_, n_); }
    Reason reason() const { return reason_; }
    bool restoring() const { return restoring_ && running(); }
    bool waking() const { return phase_ == Phase::Wake; }   // Rd presented, waiting for the silent charger's list
    bool woke() const { return woke_; }                     // this run presented the Rd (it stays set after the run ended)

    // Stops now: 5 V asked when a level above it may be held, Rd back when the K2 was detached, the K2's own caps restored.
    void cancel(Reason why = Reason::Cancelled) {
        if (!running()) return;
        if (idx_ < n_ && !restoring_ && slots_[order_[idx_]].verdict == Verdict::None) {   // a twin already judged keeps its verdict
            slots_[order_[idx_]].verdict = Verdict::Cancelled;
            env_->record(order_[idx_], slots_[order_[idx_]]);
        }
        if (phase_ == Phase::Request || phase_ == Phase::Hold) env_->release();
        else if (phase_ == Phase::Dark) env_->attach();
        if (phase_ == Phase::Dark || phase_ == Phase::Caps) after_ = After::Attaching;
        end(why);
    }

    void poll(const Input& in) {
        if (!running()) return;
        session_ = in.session;
        if (in.busy || in.inline_link) { cancel(Reason::Busy); return; }
        switch (phase_) {
            case Phase::Wake: poll_wake(in); break;
            case Phase::Dark: poll_dark(in); break;
            case Phase::Caps: poll_caps(in); break;
            case Phase::Request: poll_request(in); break;
            case Phase::Hold: poll_hold(in); break;
            case Phase::Release: poll_release(in); break;
            case Phase::Idle:
            case Phase::Done: break;
        }
    }

private:
    enum class Phase : std::uint8_t { Idle, Wake, Dark, Caps, Request, Hold, Release, Done };
    // What the run's end left of its attach (attach_now): still there, its own re-attach under way, or given back with the Rd.
    enum class After : std::uint8_t { Kept, Attaching, Released };

    // The K2's own Sink_Capabilities back, only when a twin's were ever put in place (a run that skips every twin touches nothing).
    void clear_impersonation() {
        if (!impersonating_) return;
        impersonating_ = false;
        env_->impersonate(nullptr);
        env_->vendor_chain(true);
    }

    void end(Reason why) {
        // The Rd this run presented goes back when the wake itself failed or was cut short, or the ports were taken. After a
        // proof (Done, or a cancel past the wake) finished() decides: the page keeps it so the list stays on screen.
        if (woke_ && (phase_ == Phase::Wake || why == Reason::Busy)) env_->unwake();
        clear_impersonation();
        phase_ = Phase::Done;
        reason_ = why;
        env_->finished(why);
    }

    // Judge a twin: record it, then release when a level above 5 V was requested, else on to the next.
    void finish_twin(const Input& in, Verdict v, std::uint16_t measured_mv, Skip skip = Skip::None) {
        Slot& s = slots_[order_[idx_]];
        s.verdict = v;
        s.skip = skip;
        s.measured_mv = measured_mv;
        env_->record(order_[idx_], s);
        if (requested_above_5v_) {
            env_->release();
            phase_ = Phase::Release;
            phase_at_ = in.now;
            return;
        }
        ++idx_;
        next_twin(in);
    }

    // The twin at idx_ (or the end): the plan on the list now, then impersonate and attach afresh.
    void next_twin(const Input& in) {
        requested_above_5v_ = false;
        while (idx_ < n_) {
            Twin tw;
            Slot& s = slots_[order_[idx_]];
            Outcome o;
            Skip why = Skip::None;
            if (!env_->load(order_[idx_], tw)) why = Skip::NoTwin;
            else if (!plan(tw, in, o, why)) {}
            if (why == Skip::None) {
                twin_epr_ = tw.has_epr();
                env_->impersonate(&tw);
                env_->vendor_chain(declares_svid(tw, kXiaomiSvid));   // a twin that never speaks 0x2717 must not trigger its chain either
                impersonating_ = true;
                begin_attach(in);
                return;
            }
            s.verdict = Verdict::Skipped;
            s.skip = why;
            env_->record(order_[idx_], s);
            ++idx_;
        }
        if (!restoring_ && detached_) {   // the K2's own caps back, and one more attach so the charger sees them
            restoring_ = true;
            twin_epr_ = epr_before_;   // the list the page showed is asked again after this last attach (poll_caps)
            clear_impersonation();
            begin_attach(in);
            return;
        }
        end(Reason::Done);
    }

    // predict() on the list in hand and the ceiling check. False with `why` set when the twin cannot run.
    bool plan(const Twin& tw, const Input& in, Outcome& o, Skip& why) const {
        why = Skip::None;
        if (in.caps == nullptr) { why = Skip::NoPrediction; return false; }
        o = predict(tw, offered_caps(tw, *in.caps, in.before_chain), in.facts, in.epr);
        if (o.kind == Kind::None) { why = Skip::NoPrediction; return false; }
        if (!pd::fits_monitor(o.mv, in.cap_mv)) { why = Skip::AboveCeiling; return false; }
        return true;
    }

    void begin_attach(const Input& in) {
        detached_ = true;
        phase_at_ = in.now;
        dark_.begin(in.now);
        if (in.self_powered) {   // no detach for the charger to answer with a VBUS cut
            env_->hold();
            to_caps(in);
            return;
        }
        env_->detach();
        phase_ = Phase::Dark;
    }

    void to_caps(const Input& in) {
        caps_seq0_ = in.caps_seq;
        epr_waiting_ = epr_settled_ = false;   // this attach's EPR list is asked afresh
        listed_at_ = 0;
        claim_at_ = claim_ask_at_ = 0;
        claim_asked_ = false;
        phase_ = Phase::Caps;
        phase_at_ = in.now;
    }

    // Rd is on: the charger raises 5 V, lists, and the START path takes the 5 V contract. Then the proof goes on as for a charger
    // that had listed all along (the plan on the new list, impersonate, detach, attach).
    void poll_wake(const Input& in) {
        const bool listed = in.caps_seq != caps_seq0_ && in.caps != nullptr && in.caps->valid;
        if (listed && in.sink.state == pd::SinkState::Ready && in.sink.pos == 1) {
            if (list_settle(in)) return;
            phase_ = Phase::Caps;   // the wake is over: a run that skips every twin ends Done and keeps the Rd (end() above)
            next_twin(in);
            return;
        }
        if (in.now - phase_at_ < kWakeMs) return;
        Slot& s = slots_[order_[idx_]];
        s.verdict = Verdict::NoCaps;
        env_->record(order_[idx_], s);
        end(Reason::NoOffer);
    }

    void poll_dark(const Input& in) {
        if (!dark_.update(in.now, in.vbus_mv)) return;
        env_->attach();
        to_caps(in);
    }

    void poll_caps(const Input& in) {
        const bool listed = in.caps_seq != caps_seq0_ && in.caps != nullptr && in.caps->valid;
        if (listed && in.sink.state == pd::SinkState::Ready && in.sink.pos == 1) {
            if (list_settle(in)) return;
            if (restoring_) {   // an attach drops the EPR list and the source's claim; the predictions after the proof must not lose them
                if (!epr_list_wait(in) && !claim_wait(in)) end(Reason::Done);
                return;
            }
            if (epr_list_wait(in)) return;
            on_caps(in);
            return;
        }
        if (in.now - phase_at_ < kCapsMs) return;
        if (restoring_) { end(Reason::Done); return; }   // the K2 is back on its own words; no contract is not the run's verdict
        finish_twin(in, Verdict::NoCaps, 0);
    }

    // A charger may list in two steps (`two-step-list`: a UGREEN 65W adds its AVS offer about 0.4 s after the attach). PD Spec's settle
    // window, kept short: the list the run knows (the longest so far) is planned on at once, any other after kListSettleMs.
    bool list_settle(const Input& in) {
        const std::uint32_t sig = pd::caps_sig(*in.caps, true);
        if (sig == full_sig_) return false;
        if (listed_at_ == 0) listed_at_ = in.now ? in.now : 1;
        if (in.now - listed_at_ < kListSettleMs) return true;
        if (in.caps->num_pdos >= full_n_) {
            full_n_ = in.caps->num_pdos;
            full_sig_ = sig;
        }
        return false;
    }

    // Rule 3c plans an EPR level only from the charger's EPR list, and the fresh attach dropped the one read before. A twin with EPR
    // words asks for it once (Env::ask_epr_list) when the charger's PDO 1 says EPR capable and the cable carries more than 20 V; the
    // plan waits for the answer, kEprListMs at most. A refusal, a timeout or no answer: the plan has the SPR levels only.
    bool epr_list_wait(const Input& in) {
        if (!twin_epr_ || epr_settled_) return false;
        const pd::SourceCaps& c = *in.caps;
        const bool have = in.epr != nullptr && in.epr->valid && in.epr->epr;
        const bool may = !c.epr && c.num_pdos != 0 && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw & kSrcEprCapable) != 0 &&
                         in.facts.cable_mv > kSprMaxMv;
        const pd::EprInfo st = in.sink.epr_info;
        if (have || !may || st == pd::EprInfo::Got || st == pd::EprInfo::Refused || st == pd::EprInfo::Timeout ||
            (epr_waiting_ && in.now - epr_at_ >= kEprListMs)) {
            epr_settled_ = true;
            return false;
        }
        if (!epr_waiting_) {
            epr_waiting_ = true;
            epr_at_ = in.now;
        }
        if (st == pd::EprInfo::None) (void)env_->ask_epr_list();   // Busy: the sink's gate is taken for a moment, asked again next poll
        return true;
    }

    // The source's power claim (the limiter's input) comes back with one Get_Source_Cap_Extended once the K2's own chain is quiet. A silent
    // source ends the wait (kClaimAnswerMs after the ask, kClaimMs at most).
    bool claim_wait(const Input& in) {
        if (!claim_before_ || in.facts.claim_w != 0) return false;
        if (claim_at_ == 0) claim_at_ = in.now ? in.now : 1;
        const std::uint32_t t = in.now - claim_at_;
        if (t >= kClaimMs || (claim_asked_ && in.now - claim_ask_at_ >= kClaimAnswerMs)) return false;
        if (!claim_asked_ && t >= kClaimSettleMs && !in.chain_busy && env_->ask_claim() == pd::Err::Ok) {
            claim_asked_ = true;
            claim_ask_at_ = in.now;
        }
        return true;
    }

    // The charger's list for this sink, at 5 V: plan again on it and send the Request.
    void on_caps(const Input& in) {
        Twin tw;
        Outcome o;
        Skip why = Skip::None;
        if (!env_->load(order_[idx_], tw)) why = Skip::NoTwin;
        else plan(tw, in, o, why);
        if (why != Skip::None) { finish_twin(in, Verdict::Skipped, 0, why); return; }
        want_ = to_choice(o);
        slots_[order_[idx_]].asked_mv = o.mv;
        slots_[order_[idx_]].asked_ma = o.ma;
        kind_ = o.kind;
        target_mv_ = o.mv;
        from_mv_ = in.vbus_mv;
        band_.clear();
        in_since_ = 0;
        if (o.kind == Kind::FiveV) {   // the 5 V contract is already up: the proof is the charger accepting this sink at 5 V
            ready_at_ = in.now;
            reneg_at_ = 0;
            phase_ = Phase::Hold;
            return;
        }
        const pd::Err e = env_->request(want_);
        if (e != pd::Err::Ok) {
            const Skip s = (e == pd::Err::OverCap || e == pd::Err::BadVoltage) ? Skip::AboveCeiling
                         : (e == pd::Err::Inline || e == pd::Err::Busy) ? Skip::None : Skip::RequestRefused;
            if (e == pd::Err::Inline || e == pd::Err::Busy) cancel(Reason::Busy);
            else finish_twin(in, Verdict::Skipped, 0, s);
            return;
        }
        requested_above_5v_ = true;
        phase_ = Phase::Request;
        phase_at_ = in.now;
    }

    void poll_request(const Input& in) {
        const pd::SinkStatus& s = in.sink;
        if (s.state == pd::SinkState::Ready && s.pos == want_.pos) {
            ready_at_ = in.now;
            band_.clear();
            in_since_ = 0;
            last_t_ = in.now;
            reneg_at_ = 0;
            phase_ = Phase::Hold;
            return;
        }
        if (s.result == pd::SinkResult::Rejected) return finish_twin(in, Verdict::Refused, 0);
        if (s.result == pd::SinkResult::OverCap) return finish_twin(in, Verdict::Unsafe, clamp_mv(in.vbus_mv));
        if (s.result == pd::SinkResult::HardReset || s.result == pd::SinkResult::SoftReset || s.result == pd::SinkResult::Aborted)
            return finish_twin(in, Verdict::Reset, 0);
        if (s.result == pd::SinkResult::WaitExhausted || s.result == pd::SinkResult::Timeout || s.result == pd::SinkResult::TxFailed)
            return finish_twin(in, Verdict::NoPsRdy, 0);
        if (in.now - phase_at_ >= kRequestMs) finish_twin(in, Verdict::NoPsRdy, 0);
    }

    // The band of the level: 5 V = vSafe5V; a fixed level +-5 % (100 mV at least) on the running mean; a PPS level the same
    // margin below and, for a level reached from below, above; one asked from above gets the unloaded ceiling.
    bool in_band(int mv) const {
        if (kind_ == Kind::FiveV) return pd::is_vsafe5(mv);
        const int level = int(target_mv_);
        const int margin = std::max(100, level / 20);
        if (detail::programmable(kind_)) {   // a PPS, SPR AVS or EPR AVS range: the device's own voltage, judged on the sample
            const bool down = from_mv_ > level;
            return mv >= level - margin && mv <= (down || from_mv_ <= 0 ? pd::programmable_ceiling_mv(level) : level + margin);
        }
        return std::abs(mv - level) <= margin;
    }

    void poll_hold(const Input& in) {
        const pd::SinkStatus& s = in.sink;
        const int v = in.vbus_mv;
        if (v >= 0 && std::uint32_t(v) > pd::overcap_abort_mv(in.cap_mv)) {
            env_->release();
            slots_[order_[idx_]].measured_mv = clamp_mv(v);
            return finish_twin_released(in, Verdict::Unsafe, clamp_mv(v));
        }
        const std::uint8_t pos = kind_ == Kind::FiveV ? 1 : want_.pos;
        if (s.state != pd::SinkState::Ready || s.pos != pos) {
            // The source re-announced its list mid-hold and the sink re-requests the SAME position (the engine keeps the contract's pos
            // while it asks again): a renegotiation, not a reset (2026-12-21: a vendor chain's last step made the A120M-class source
            // announce again, 100 ms after the twin's PS_RDY). The band is judged afresh after its PS_RDY; no PS_RDY within kRequestMs is
            // NoPsRdy. A Hard Reset or Soft Reset leaves the sink Idle at pos 0 / with that result, and stays Reset.
            const bool again = (s.state == pd::SinkState::Requesting || s.state == pd::SinkState::Transition) && s.pos == pos &&
                               (s.result == pd::SinkResult::None || s.result == pd::SinkResult::Ok);
            if (!again) return finish_twin(in, s.result == pd::SinkResult::OverCap ? Verdict::Unsafe : Verdict::Reset, clamp_mv(v));
            if (reneg_at_ == 0) {
                reneg_at_ = in.now ? in.now : 1;
                band_.clear();
                in_since_ = 0;
            }
            last_t_ = in.now;
            if (in.now - reneg_at_ >= kRequestMs) finish_twin(in, Verdict::NoPsRdy, clamp_mv(v));
            return;
        }
        if (reneg_at_ != 0) {   // the new contract is up: the band wait and the hold start over
            reneg_at_ = 0;
            ready_at_ = in.now;
            in_since_ = 0;
            band_.clear();
        }
        // The judged level: a fixed level above 5 V on the running mean (burst-mode ripple), anything else on the sample.
        const std::uint32_t gap = in.now - last_t_;
        last_t_ = in.now;
        int level = v;
        if (kind_ == Kind::Fixed || kind_ == Kind::EprFixed) {
            if (gap > 250) band_.clear();   // missing samples cannot be averaged across
            if (v < 0 || std::abs(v - int(target_mv_)) * 100 > int(target_mv_) * int(charger_test::kBandGrossPct)) {
                band_.clear();
                level = -1;
            } else {
                band_.add(v, gap);
                level = band_.mean();
            }
        }
        if (level >= 0 && in_band(level)) {
            if (in_since_ == 0) in_since_ = in.now ? in.now : 1;
            if (in.now - in_since_ >= kHoldMs) return finish_twin(in, Verdict::Granted, clamp_mv(level));
        } else {
            in_since_ = 0;
        }
        if (in.now - ready_at_ >= kBandWaitMs + kHoldMs) finish_twin(in, Verdict::OutOfBand, clamp_mv(v));
    }

    // The Unsafe path asked for 5 V itself: record, then wait for the release like any other.
    void finish_twin_released(const Input& in, Verdict v, std::uint16_t mv) {
        Slot& s = slots_[order_[idx_]];
        s.verdict = v;
        s.measured_mv = mv;
        env_->record(order_[idx_], s);
        phase_ = Phase::Release;
        phase_at_ = in.now;
    }

    void poll_release(const Input& in) {
        const bool back = in.sink.state == pd::SinkState::Ready && in.sink.pos == 1 && in.vbus_mv >= 0 && pd::is_vsafe5(in.vbus_mv);
        if (!back && in.now - phase_at_ < kReleaseMs) return;
        ++idx_;
        next_twin(in);
    }

    static std::uint16_t clamp_mv(int mv) { return static_cast<std::uint16_t>(std::clamp(mv, 0, 65535)); }

    // Member order is flash: 1-byte flags/enums, 2-byte, 4-byte/ptrs first (Thumb-1 ldrb/ldrh/ldr), arrays/structs last.
    std::uint8_t n_ = 0, idx_ = 0;
    Phase phase_ = Phase::Idle;
    Reason reason_ = Reason::Done;
    Kind kind_ = Kind::None;
    bool detached_ = false, restoring_ = false, requested_above_5v_ = false, impersonating_ = false, woke_ = false;
    bool twin_epr_ = false, epr_waiting_ = false, epr_settled_ = false, epr_before_ = false;
    bool claim_before_ = false, claim_asked_ = false;   // the source's claim was known at start; asked again after the last attach (claim_wait)
    std::uint8_t full_n_ = 0;   // the offers of the list behind full_sig_
    After after_ = After::Kept;
    std::uint16_t target_mv_ = 0;
    EnvT* env_ = nullptr;
    std::uint32_t full_sig_ = 0, listed_at_ = 0;      // the longest list of the run (caps_sig), and since when this attach shows another (list_settle)
    std::uint32_t claim_at_ = 0, claim_ask_at_ = 0;   // the EPR list wait of the twin being proven (epr_list_wait)
    std::uint32_t phase_at_ = 0, ready_at_ = 0, in_since_ = 0, last_t_ = 0, caps_seq0_ = 0, epr_at_ = 0;
    std::uint32_t reneg_at_ = 0;   // the hold's sink is renegotiating the same position since then (poll_hold), 0 = not
    int from_mv_ = 0;
    pd::Choice want_{};
    pd::DarkWait dark_;   // the detach rule shared with the charger test; also remembers a source that never lets go
    charger_test::VbusMean band_;
    std::array<std::uint8_t, kCapacity> order_{};
    std::array<Slot, kCapacity + 1> slots_{};
    std::uint32_t session_ = 0;   // the attach the slots are about (Input::session, the last one a run saw; attach_now)
};

}  // namespace k2::twin::live
