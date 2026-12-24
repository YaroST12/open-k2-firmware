// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Who's attached": the survey a Refresh on the Connection page runs, pure logic (host-tested in tests/test_pd_survey.cpp).
// The page shows what is attached from what the K2 heard passively. Anything it has not been told stays NotAsked until the
// user presses Refresh, or until the attach's auto read (AutoRead below: once, on a contract the K2 owns, nothing else on the
// link); then this class owns the ordered plan of the questions, the per-field status and the gating, and
// hands the driver glue one action at a time (core/survey.hpp maps an action to the sender that does it):
//   Caps   re-ask the source's capabilities (rescan: Get_Source_Cap on a live contract)
//   Wire   Discover Identity, SVIDs, Modes, Get_Source_Cap_Extended, Get_Manufacturer_Info: one pd::Reread run
//   Epr    the source's EPR source-cap list (Sink::request_epr_info, needs the EPR bit in PDO 1)
//   Cable  the cable e-marker, checked from what was sniffed (no VCONN read is started from here)
// Rules the plan keeps: one action in flight, a pause between two actions, the whole run bounded (kSurveyTotalMs), and an
// action only goes out when the sink is quiet (Ready: no negotiation in progress) and the line idle. A field the survey
// will not ask is Blocked with the reason (inline sink, charger test, Xiaomi chain, PD 2.0, no EPR bit, no SVIDs), never a
// silent gap. An answered field is Got; Not_Supported / Reject / NAK is NotSupported; silence, BUSY or a failed transmit is
// NoAnswer: only a question that went out. One the run ended before is NotAsked again. A started run always ends.
#pragma once
#include <cstdint>

#include "k2/pd/pd_reread.hpp"

namespace k2::pd {

enum class SvField : std::uint8_t { Caps, Identity, Svids, Modes, CapsExt, MfrInfo, EprList, Cable };
inline constexpr unsigned kSvFields = 8;
enum class SvState : std::uint8_t { NotAsked, Pending, Got, NotSupported, NoAnswer, Blocked };
enum class SvWhy : std::uint8_t { None, Inline, ChargerTest, XiaomiChain, Pd20, NoEpr, NoSvids };
enum class SvAct : std::uint8_t { None, Caps, Wire, Epr, Cable, Abort };
enum class SvOutcome : std::uint8_t { Answered, Refused, Silent, NotAsked, NoSvids };

inline constexpr std::uint32_t kSurveyPaceMs = 220;      // quiet time between two actions
inline constexpr std::uint32_t kSurveyTotalMs = 12000;   // the whole survey, from Refresh
inline constexpr std::uint32_t kSurveyWireMs = 6500;     // the Wire action's own budget inside it (pd::Reread, from its first step)

// What the glue tells the survey when it starts: the state of the world the gating needs.
struct SvCtx {
    bool contract = false;       // the sink holds a contract (the survey only asks a source that is talking)
    bool inline_sink = false;    // passive inline measurement: nothing active, ever
    bool charger_test = false;   // a charger test is running
    bool xiaomi_chain = false;   // the Xiaomi 0x2717 auth chain is in progress
    bool pd20 = false;           // the source speaks PD 2.0: no extended messages, no EPR
    bool epr_capable = false;    // PDO 1 carries the EPR bit
};

struct SvEntry {
    SvState state = SvState::NotAsked;
    SvWhy why = SvWhy::None;
};

// How one Wire field ended, from the pd::Reread run: its step answered, refused (notsup_mask), sent and neither (silence, BUSY, a
// failed transmit), or never sent: NoSvids (Discover Modes with no SVID to name) or NotAsked. A field without a Reread step is NotAsked.
SvOutcome wire_outcome(const RereadStatus& rs, SvField f);

class Survey {
public:
    // Plan one run. Without a contract nothing is asked and every field stays NotAsked (the hint stays).
    void start(const SvCtx& ctx, std::uint32_t now);
    // The attach's auto read: the same plan minus what the K2 already holds or must not do on its own. Caps are the ones the
    // contract came with (Got, no Get_Source_Cap), the cable is left NotAsked. ctx.contract is the K2's own Ready contract.
    void start_auto(const SvCtx& ctx, std::uint32_t now);
    void clear();   // forget the whole view (the source went away): every field NotAsked, not running
    // End a run early (the source stopped answering): every Pending field goes back to NotAsked, the answers and the Blocked
    // reasons stay, nothing more is handed out.
    void abandon();
    // End a run early because the link stopped being ours (load current, a foreign Request): answers stay, every Pending field
    // becomes Blocked with the reason, nothing more is handed out.
    void block_open(SvWhy why);

    // The next action to do, or None. Pass sink_quiet = the sink is Ready (no message of its own in flight) and
    // line_idle = the CC line is idle. Abort once, when the whole-run bound hits while an action was in flight: its open fields
    // become NoAnswer, those of the actions not handed out NotAsked.
    bool overdue(std::uint32_t now) const { return running_ && std::int32_t(now - started_at_) >= std::int32_t(kSurveyTotalMs); }
    SvAct poll(std::uint32_t now, bool sink_quiet, bool line_idle);
    // The glue reports one field of the action in flight (Wire sets several); a resolved field is not rewritten.
    void set(SvField f, SvOutcome o);
    // The action in flight is over: its fields still open become NoAnswer, and the pause to the next one starts.
    void finish(std::uint32_t now);

    bool running() const { return running_; }
    bool in_flight() const { return act_ != SvAct::None; }
    SvAct current() const { return act_; }
    bool ran() const { return started_ && !running_ && planned() > 0; }   // a run that reached its end
    const SvEntry& entry(SvField f) const { return e_[unsigned(f)]; }
    // The kReread* steps of the Wire action that are planned (a blocked one is left out).
    std::uint8_t wire_mask() const;

    unsigned planned() const;    // fields asked in this run (everything but NotAsked and Blocked)
    unsigned resolved() const;   // planned fields that are no longer Pending
    unsigned got() const { return count(SvState::Got); }
    unsigned refused() const { return count(SvState::NotSupported); }
    unsigned silent() const { return count(SvState::NoAnswer); }
    unsigned blocked() const { return count(SvState::Blocked); }

private:
    unsigned count(SvState s) const;
    void close_open(SvAct a, SvState to);
    SvAct next_action() const;
    bool open(SvAct a) const;   // does the action have a Pending field
    void settle_running();
    SvEntry e_[kSvFields]{};
    bool started_ = false, running_ = false;
    SvAct act_ = SvAct::None;
    std::uint32_t started_at_ = 0, not_before_ = 0;
};

// Whether the attach's auto read starts, and when it stops: pure, one decision per main-loop tick (core/survey.cpp feeds it the
// live facts). Rules: once per attach, or once more after rearm (spent at the start, so an abort never reruns); only on a contract the K2 sent the Request
// for; never inline and never beside a tool (block != None), and an attach that met a block at its first Ready stays spent
// even when the block clears later (a charger test's end owes it again, owe()); a manual Refresh spends it too. A read that was
// cut by the link going away blocks the auto read of an attach that follows within kAutoLostMs: a charger that Hard Resets on a question must not loop.
// The charger's SOP' talk to an armed spoof (its cable discovery, a cable auth) shares the one transmitter with the survey's SOP
// questions and the spoof's answers: a question goes out only after kSopQuietMs with no new SOP' message (pd_txok waits only 50 ms).
inline constexpr std::uint32_t kSopQuietMs = 1000;
class SopQuiet {
public:
    void see(std::uint32_t frames, std::uint32_t now) {
        if (frames == frames_) return;
        frames_ = frames;
        at_ = now;
        heard_ = true;
    }
    bool quiet(std::uint32_t now) const { return !heard_ || std::int32_t(now - at_) >= std::int32_t(kSopQuietMs); }
private:
    std::uint32_t frames_ = 0, at_ = 0;
    bool heard_ = false;
};

inline constexpr std::uint32_t kAutoSettleMs = 800;    // the contract held this long first: the charger's own follow-up traffic is over
inline constexpr std::uint32_t kAutoLostMs = 5000;

struct AutoIn {
    std::uint32_t session = 0;     // the attach (changes on every attach and detach)
    bool contract = false;         // the K2's own Ready contract of this attach, its caps held
    SvWhy block = SvWhy::None;     // Inline: a downstream sink or load; ChargerTest: a tool owns the link; None: free
    bool survey_running = false;   // a survey (the auto read's own, or a manual one) is reading
    bool negotiating = false;      // the sink renegotiates on this attach (a source Soft_Reset): the read waits, it does not stop
    bool reread_running = false;   // the driver's own re-read (a woken attach, pd-reread) holds the wire: not a block, the read waits
};
enum class AutoAct : std::uint8_t { None, Start, Abort };

class AutoRead {
public:
    AutoAct step(const AutoIn& in, std::uint32_t now);
    void spend(std::uint32_t session);   // a manual Refresh ran its own survey on this attach
    // A Refresh on this attach: `asked` = its own survey asked the fields (a contract to ask on), which spends the auto read. A
    // Refresh that asked nothing (a CC cycle, no contract yet) leaves it owed: the contract that follows is still read once.
    void refresh(std::uint32_t session, bool asked) {
        if (asked) spend(session);
    }
    // The K2's own Hard Reset (Reset & re-read) on this attach: the source state is gone (SCEDB too), so the contract that follows
    // is read once more, as an attach's, under the same gates. Counts only once the old contract has dropped.
    void rearm(std::uint32_t session);
    // A charger test on this attach is over: whatever contract it left is read once, held already or not.
    void owe(std::uint32_t session) { new_session(session, false, 0); }
    // The pending or running read is the one rearm armed (the user's own question): the glue lifts the user-hold block for it.
    bool asked() const { return asked_ && (!spent_ || active_); }
    // A contract of this attach was held and the read has not started: it starts once a contract settles (kAutoSettleMs), also after
    // the wake's own re-read took the wire for a moment. A host waiting for an idle K2 waits for it too.
    bool due() const { return owed_ && !spent_; }
private:
    void new_session(std::uint32_t session, bool lost, std::uint32_t now);
    std::uint32_t session_ = 0, ready_at_ = 0, lost_at_ = 0;
    bool seen_ = false, ready_ = false, spent_ = false, active_ = false, lost_ = false, drop_ = false, asked_ = false, owed_ = false;
};

// Whether the charger may be asked the vendor question (vendor_auth.hpp). A charger that lost the contract within kAutoLostMs of its
// question (a Hard Reset, a power cycle, its Rp gone) is not asked again, however often it comes back: it would lose it each time.
// The bar falls when another charger is seen (both Discover Identity answers known, and different) or after a clear unplug: no source
// on the port for kUnplugMs on end, far longer than a charger's own restart. Time the K2 itself keeps the port open does not count.
struct OnceIn {
    std::uint32_t session = 0;     // the attach (changes on every attach and on every detach)
    std::uint32_t who = 0;         // the charger's VID:PID from its Discover Identity answer, 0 = not known
    bool source = false;           // a source is attached
    bool contract = false;
    bool asking = false;           // the question is running
    bool ours = false;             // the K2 itself opens and closes the link (a charger test, `pd detach`)
    std::uint8_t asks = 0;         // questions started since the boot: one can start and end between two calls
    std::uint8_t resets = 0;       // Hard and Soft Resets a tool of the K2 sent since the boot: the loss that follows is ours
};
class VendorOnce {
public:
    static constexpr std::uint32_t kUnplugMs = 30000;
    bool may(const OnceIn& in, std::uint32_t now) {
        if (in.asking || in.asks != asks_) {
            asks_ = in.asks;
            asked_ = true;
            at_ = now;
            who_ = last_who_;
        } else if (in.ours || (asked_ && now - at_ >= kAutoLostMs)) {
            asked_ = false;
        }
        if (in.resets != resets_) {
            resets_ = in.resets;
            asked_ = false;
        }
        if (asked_ && (in.session != session_ || !in.contract)) {
            asked_ = false;
            barred_ = true;
        }
        session_ = in.session;
        last_who_ = in.who;
        if (in.source || in.ours) empty_at_ = now;
        if (now - empty_at_ >= kUnplugMs || (in.who && who_ && in.who != who_)) barred_ = false;
        return !barred_;
    }
private:
    std::uint32_t session_ = 0;
    std::uint32_t who_ = 0, last_who_ = 0;   // the charger asked, and the one of the last call
    std::uint32_t at_ = 0;         // the question's last moment
    std::uint32_t empty_at_ = 0;   // the last moment with a source on the port
    std::uint8_t asks_ = 0, resets_ = 0;
    bool asked_ = false, barred_ = false;
};

}  // namespace k2::pd
