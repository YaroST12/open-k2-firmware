// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Who's attached" on the real hardware, see k2/core/survey.hpp. The plan, the gating and the status table are pure
// (k2/pd/pd_survey.hpp); this file only maps each action to its sender and reads the answer back.
#include "k2/core/survey.hpp"

#include "k2/core/log.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/pd/power_source.hpp"

namespace k2::survey {
namespace {

using pd::SvAct;
using pd::SvField;
using pd::SvOutcome;

constexpr std::uint32_t kEprGateMs = 500;   // how long the sink's gate may refuse EPR_Get_Source_Cap before the field stays NotAsked

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    std::uint32_t session = 0;      // the attach the view belongs to
    bool wire_started = false;
    bool unlogged = false;          // a finished run's result line is still to be logged
    bool auto_run = false;          // the run in flight is the attach's auto read (the link gate may stop it)
    bool test_ran = false;          // a charger test had the line: the contract it leaves is read once the link is free
    std::uint8_t gen = 0;           // fusb302::source_gen() of the view
    bool vendor_open = false;       // the last pass would let the vendor question go (vendor_open())
    pd::Survey s{};
    pd::AutoRead auto_{};
    pd::VendorOnce vendor{};
    pd::SopQuiet sopp{};            // the charger's SOP' talk to an armed spoof
    std::uint32_t act_at = 0;       // when the action in flight began
    std::uint32_t caps_base = 0;    // caps_count() when the Refresh asked
};
constinit ModuleState g_st;

// The view starts over for the source data and the attach held now.
void forget_view() {
    g_st.s.clear();
    g_st.wire_started = false;
    g_st.auto_run = false;
    g_st.session = fusb302::session();
    g_st.gen = fusb302::source_gen();
}

constexpr SvField kWireFields[] = {SvField::Identity, SvField::Svids, SvField::Modes, SvField::CapsExt, SvField::MfrInfo};

bool source_epr_capable(const pd::SourceCaps& c) {
    return c.valid && c.spec_rev == 2 && c.num_pdos && c.pdos[0].type == pd::PdoType::Fixed && (c.pdos[0].raw & (1u << 23));
}

// The facts of the source's caps, shared by a Refresh and the auto read.
void fill_caps_facts(pd::SvCtx& c) {
    const pd::SourceCaps& caps = fusb302::caps();
    c.pd20 = caps.valid && caps.spec_rev < 2;
    c.epr_capable = source_epr_capable(caps);
}

// The K2's own Ready contract of this attach: it sent the Request, the offers it answered are held. A passive link, a sink inline
// and a Xiaomi chain still on its way (the sink holds its Request back) are not one yet. The vendor question runs on such a contract.
bool owns_contract() {
    return fusb302::sink_status().state == pd::SinkState::Ready && fusb302::caps().valid && fusb302::caps_this_attach() &&
           !fusb302::inline_mode() && !fusb302::sink_downstream() &&
           (!fusb302::vdm_chain_active() || fusb302::vendor_login().awaiting());
}

// Every Wire field as the driver's run ended it: a question it never sent is NotAsked (no SVIDs: Blocked), not NoAnswer.
void take_wire() {
    for (SvField f : kWireFields) g_st.s.set(f, pd::wire_outcome(fusb302::reread_status(), f));
    g_st.wire_started = false;
}

void begin(SvAct a, std::uint32_t now) {
    g_st.act_at = now;
    switch (a) {
    case SvAct::Caps: break;   // the Refresh already asked; service() waits for rescan to finish
    case SvAct::Wire: {
        const std::uint8_t mask = g_st.s.wire_mask();
        g_st.wire_started = fusb302::survey_wire_start(mask, g_st.auto_run);
        if (!g_st.wire_started) {
            K2LOG("[SURVEY] wire refused\n");
            for (SvField f : kWireFields) g_st.s.set(f, SvOutcome::NotAsked);
            g_st.s.finish(now);
        }
        break;
    }
    case SvAct::Epr: {
        const pd::SinkStatus& ss = fusb302::sink_status();
        if (ss.epr_info == pd::EprInfo::None && !ss.epr_mode) (void)fusb302::epr_info_request(false);   // retried in service() while the gate is busy
        break;
    }
    case SvAct::Cable:   // what was sniffed: the survey asks the chip nothing itself
        g_st.s.set(SvField::Cable, fusb302::emarker().valid ? SvOutcome::Answered : SvOutcome::NotAsked);
        g_st.s.finish(now);
        break;
    default: break;
    }
}

void service(std::uint32_t now) {
    switch (g_st.s.current()) {
    case SvAct::Caps:
        if (rescan::active()) break;
        if (fusb302::caps_count() != g_st.caps_base) {
            g_st.s.set(SvField::Caps, SvOutcome::Answered);
            g_st.s.finish(now);
        } else {   // no answer: rescan fell back to its CC cycle, the contract is going: the rest cannot be asked
            g_st.s.set(SvField::Caps, SvOutcome::Silent);
            g_st.s.finish(now);
            g_st.s.abandon();
        }
        break;
    case SvAct::Wire:
        if (!g_st.wire_started || fusb302::reread_status().state == pd::RereadState::Running) break;
        take_wire();
        g_st.s.finish(now);
        break;
    case SvAct::Epr: {
        const pd::SinkStatus& ss = fusb302::sink_status();
        if (ss.epr_mode || ss.epr_info == pd::EprInfo::Got) g_st.s.set(SvField::EprList, SvOutcome::Answered);   // EPR mode: the live caps are the list
        else if (ss.epr_info == pd::EprInfo::Refused) g_st.s.set(SvField::EprList, SvOutcome::Refused);
        else if (ss.epr_info == pd::EprInfo::Timeout) g_st.s.set(SvField::EprList, SvOutcome::Silent);
        else if (ss.epr_info == pd::EprInfo::None) {   // the gate was busy: ask again for a moment
            if (fusb302::epr_info_request(false) != pd::Err::Ok && std::int32_t(now - g_st.act_at) >= std::int32_t(kEprGateMs))
                g_st.s.set(SvField::EprList, SvOutcome::NotAsked);
        }
        if (g_st.s.entry(SvField::EprList).state != pd::SvState::Pending) g_st.s.finish(now);
        break;
    }
    default: break;
    }
}

}  // namespace

void on_refresh(rescan::Result r, bool charger_test) {
    if (r == rescan::Result::Busy) return;   // nothing happened: keep what is shown
    const std::uint32_t now = systick::millis();
    forget_view();
    g_st.caps_base = fusb302::caps_count();
    const pd::SinkStatus& ss = fusb302::sink_status();
    const pd::SourceCaps& caps = fusb302::caps();
    pd::SvCtx c;
    c.inline_sink = fusb302::inline_mode() || fusb302::sink_downstream();
    // A sink inline blocks every field with its reason; otherwise only a live contract (the Refresh's Get_Source_Cap went into the
    // sink's gate) is asked. A CC cycle or a PD-silent session leaves every field NotAsked.
    c.contract = c.inline_sink || (r == rescan::Result::Asked && ss.state == pd::SinkState::Ready && caps.valid);
    c.charger_test = charger_test;
    c.xiaomi_chain = fusb302::vdm_chain_active();
    fill_caps_facts(c);
    g_st.auto_.refresh(g_st.session, c.contract);   // a Refresh that asks is the question; one that asked nothing leaves the auto read owed
    g_st.s.start(c, now);
    g_st.unlogged = g_st.s.running() || g_st.s.ran();
    K2LOG("[SURVEY] refresh r=%u contract=%d inline=%d test=%d chain=%d pd20=%d epr=%d planned=%u blocked=%u\n", unsigned(r), int(c.contract),
          int(c.inline_sink), int(c.charger_test), int(c.xiaomi_chain), int(c.pd20), int(c.epr_capable), g_st.s.planned(), g_st.s.blocked());
}

bool cancel_for_start() {
    if (!g_st.s.running() && !g_st.wire_started) return false;
    K2LOG("[SURVEY] cancelled: charger test START\n");
    if (g_st.wire_started) fusb302::survey_wire_abort();
    g_st.wire_started = false;
    g_st.auto_run = false;
    g_st.s.block_open(pd::SvWhy::ChargerTest);   // cut, not unanswered
    return true;
}

void on_link_reset() {
    if (g_st.wire_started) fusb302::survey_wire_abort();   // what was read belongs to the source state the Hard Reset ended
    forget_view();   // a Hard Reset keeps the attach session
    g_st.unlogged = false;
    g_st.auto_.rearm(g_st.session);
    K2LOG("[SURVEY] link reset: auto read re-armed\n");
}

// The attach's auto read: a Refresh's survey without the caps question and the cable, on the contract the K2 already holds.
void start_auto(std::uint32_t now) {
    forget_view();
    g_st.caps_base = fusb302::caps_count();
    g_st.auto_run = true;
    pd::SvCtx c;
    c.contract = true;
    fill_caps_facts(c);
    g_st.s.start_auto(c, now);
    g_st.unlogged = g_st.s.running() || g_st.s.ran();
    K2LOG("[SURVEY] auto read: pd20=%d epr=%d planned=%u\n", int(c.pd20), int(c.epr_capable), g_st.s.planned());
}

static void read_poll(bool charger_test, pd::SvWhy block) {
    const std::uint32_t now = systick::millis();
    g_st.sopp.see(emk_spoof::frames(), now);
    // `pd detach` took the attach: the read ends here (the driver already aborted its wire run) and leaves no memory, so the next
    // attach is read as any other (a session change seen mid-run would skip it for kAutoLostMs).
    if (fusb302::cmd_detached()) {
        if (g_st.s.running()) K2LOG("[SURVEY] read stopped: pd detach\n");
        forget_view();
        g_st.unlogged = g_st.test_ran = false;
        g_st.auto_ = pd::AutoRead{};
        return;
    }
    if (charger_test) {
        g_st.test_ran = true;
    } else if (g_st.test_ran && block == pd::SvWhy::None) {
        g_st.test_ran = false;
        g_st.auto_.owe(fusb302::session());
    }
    pd::AutoIn in;
    in.session = fusb302::session();
    in.contract = owns_contract();
    in.block = block;
    in.survey_running = g_st.s.running();
    in.reread_running = fusb302::reread_status().state == pd::RereadState::Running;
    in.negotiating = fusb302::busy_why() == pd::BusyWhy::Negotiating;
    const pd::AutoAct auto_act = g_st.auto_.step(in, now);   // before the view follows a changed session: a read cut by the link is noticed
    // A detach, a new source or a charger test's unit gap (the same session): what was read belongs to the source data that went.
    if (fusb302::session() != g_st.session || fusb302::source_gen() != g_st.gen) {
        if (g_st.s.planned() || g_st.s.blocked()) K2LOG("[SURVEY] attach changed: view cleared\n");
        forget_view();
        g_st.unlogged = false;
        return;
    }
    if (auto_act == pd::AutoAct::Start) {
        start_auto(now);
    } else if (auto_act == pd::AutoAct::Abort && g_st.auto_run) {   // load current, a foreign Request or a tool: stop at once
        K2LOG("[SURVEY] auto read stopped (%s)\n", block == pd::SvWhy::Inline ? K2_P("inline") : K2_P("link in use"));
        if (g_st.wire_started) fusb302::survey_wire_abort();
        g_st.wire_started = false;
        g_st.s.block_open(block);
        g_st.unlogged = true;
    }
    if (g_st.s.running()) {
        if (charger_test) {   // never over a charger test: end the run, keep what was read
            K2LOG("[SURVEY] charger test: run abandoned\n");
            g_st.s.block_open(pd::SvWhy::ChargerTest);
        } else {
            const pd::SinkStatus& ss = fusb302::sink_status();
            const bool quiet = ss.state == pd::SinkState::Ready && !fusb302::vdm_chain_active();
            if (g_st.wire_started && g_st.s.overdue(now)) take_wire();   // the bound: what the run has heard, what it never sent
            const SvAct a = g_st.s.poll(now, quiet, sop_quiet());   // the wire's own idle-line gate is the Reread's; this one is the spoof's
            if (a == SvAct::Abort) g_st.wire_started = false;   // the bound ended the run; the Reread has its own bound
            else if (a != SvAct::None) begin(a, now);
            service(now);
        }
    }
    if (g_st.unlogged && !g_st.s.running()) {
        g_st.unlogged = false;
        K2LOG("[SURVEY] done: %u got, %u not supported, %u no answer, %u blocked\n", g_st.s.got(), g_st.s.refused(), g_st.s.silent(), g_st.s.blocked());
    }
}

// The vendor question comes after the attach's read and yields to everything the read yields to, and to an asked level.
void poll(bool charger_test, pd::SvWhy block, bool level_asked, bool vendor_window) {
    read_poll(charger_test, block);
    const bool asking = fusb302::vendor_login().running();
    pd::OnceIn once;
    once.session = fusb302::session();
    const pd::Identity& id = fusb302::vdm().identity;
    if (id.valid && pd::real_vid(id.vid)) once.who = std::uint32_t(id.vid) << 16 | id.pid;
    once.source = fusb302::active_cc() != 0;
    once.contract = fusb302::sink_status().pos != 0;
    once.asking = asking;
    once.asks = fusb302::vendor_asks();
    once.resets = fusb302::tool_resets();
    once.ours = fusb302::cmd_detached();   // a charger test's own cuts count in once.resets
    once.source = once.source || charger_test;   // its unit gaps are no unplug
    const bool may = g_st.vendor.may(once, systick::millis());
    // A K2 fed by this charger (a pinned or inherited Rd, or no USB host) does not ask: the bar above is RAM, gone with the power.
    const bool fed = fusb302::self_powered() || power_source::bus_powered();
    const pd::vauth::End never = fed ? pd::vauth::End::SelfPowered : may ? pd::vauth::End::None : pd::vauth::End::Barred;
    // A charger test's window carries its own block (Ui::charger_test_vendor_window): `block` names the test itself then.
    const bool turn = charger_test ? vendor_window : block == pd::SvWhy::None && (asking || g_st.s.ran());
    const bool free = power_source::decided() && turn && !level_asked && !g_st.s.running() && !g_st.auto_.due() && owns_contract() &&
                      fusb302::reread_status().state != pd::RereadState::Running && fusb302::busy_why() == pd::BusyWhy::None && sop_quiet();
    g_st.vendor_open = free && never == pd::vauth::End::None;
    fusb302::set_vendor_free(free, never);
}

bool vendor_open() { return g_st.vendor_open; }

bool user_asked() { return g_st.auto_.asked(); }
bool sop_quiet() { return !emk_spoof::active() || g_st.sopp.quiet(systick::millis()); }
const pd::Survey& state() { return g_st.s; }
bool running() { return g_st.s.running(); }
bool auto_due() { return g_st.auto_.due(); }
bool auto_wire_running() { return g_st.s.running() && g_st.auto_run && g_st.wire_started; }

}  // namespace k2::survey
