// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "test_util.h"
#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/report_card_steps.hpp"
#include "k2/chargertest/charger_journal.hpp"
#include "k2/chargertest/prog_check.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/core/rd_intent.hpp"
#include "k2/pd/pd_rescan.hpp"
#include "k2/pd/transcap_reason.hpp"
#include "ramdisk.hpp"
#include "ui_stubs.h"
#include "k2/core/remote_proto.hpp"
#include <algorithm>
#include <string>
#include <vector>

using namespace k2;
namespace ct = k2::charger_test;
namespace cj = k2::charger_journal;
using A = ct::Algorithm;
static constexpr ct::Options kPd{.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Pps)};
// The engine word of a silent unit of each protocol (what ct::silent_code names per group).
static fc::Fail silent_fail(fc::Proto p) {
    switch (p) {
    case fc::Proto::Afc: case fc::Proto::Fcp: case fc::Proto::Scp: return fc::Fail::Unsupported;
    case fc::Proto::Vivo: return fc::Fail::NoResponse;
    case fc::Proto::Vooc: case fc::Proto::SuperVooc: case fc::Proto::SuperVooc65: return fc::Fail::NoAnswer;
    default: return fc::Fail::NoHandshake;
    }
}
struct Fake final : ct::Env {
    ct::Input in;
    pd::SourceCaps caps;
    int pd_requests = 0, fc_requests = 0, retargets = 0, releases = 0, fc_releases = 0;
    int dead_retargets = 0;     // retargets asked of a session that had ended (refused, as the engine does)
    int qc3_floor_mv = 0;       // a QC3 charger's floor above 3.6 V: a QC3 level below it holds here, the engine names it (fc_floor_mv)
    int plus_coarse_mv = 0;     // a QC3+ charger moving in QC3-sized steps: every QC3+ level above 5 V reports it (fc_plus_coarse_mv)
    int qc2_refuse_above = 0;   // a QC2 request above this (mV) is refused: the source's top QC2 level
    std::vector<bool> retarget_log;   // the retarget flag of each request_fc call, in order
    // The kept SCP session: fc_keep() is the Runner's wish; with model_held a NoChange end under it leaves the lines held (Input::fc_held)
    // instead of Failed-and-free, as the engine does.
    bool keep_on = false, model_held = false, nr_hold = false; int keeps_on = 0;
    void fc_keep(bool k) override { keep_on = k; keeps_on += k; }
    // The FCP -> SCP hand-over (Chain 2): joins counts the calls; joinable = false refuses as an engine with no live FCP session would.
    int joins = 0; bool joinable = true;
    fc::Fail join_fc(fc::Proto p, int mv, int ma) override {
        ++joins;
        if (!joinable) return fc::Fail::Unsupported;
        return request_fc(p, mv, false, ma);   // the session goes on: no release, no new attach (counted as a request, not a retarget)
    }
    // The early D+ bias: when it began (0 = never), how many polls held it; bias_ok = the engine takes it.
    uint32_t bias_at = 0, bias_last = 0; int biases = 0; bool bias_ok = true;
    bool fc_bias(bool begin) override {
        if (begin) { ++biases; bias_at = in.now; }
        bias_last = in.now;
        return bias_ok;
    }
    // A bank that browns out: the n-th fc request drops VBUS to 4.45 V with a new attach session until low_until.
    int drop_at = 0, glitch_at = 0, pd_drop_at = 0, pd_drop_times = 1; uint32_t low_until = 0; bool gone = false;
    // pattern usb-a-cuts-on-low-dpdm: an A-to-C cable's Rp is fed from VBUS, so CC comes back (a new attach session) only some ms
    // AFTER the output is back at 5 V. late_session_ms = that delay after the end of the drop (0 = no second session).
    uint32_t late_session_ms = 0, late_session_at = 0;
    // A VOOC-family adapter that never clocks: the session stays Negotiating for silent_session_ms (the engine's own detection time,
    // fc::kVoocDetectMaxMs plus the wake plays), then ends NoAnswer after kVoocTries wakes. A cut in between kills it (the existing cut code).
    uint32_t silent_session_ms = 0, silent_end_at = 0;
    int low_mv_for_3v3 = 0;   // a source whose output lands here (not at the target) on a 3.3 V programmable step
    int noise_mv = 0; bool noise_flip = false;   // a symmetric +-noise_mv swing of every sample around the level (see tick)
    // pattern latch-off-low-pps: after a request at latch_mv the source stops regulating latch_delay_ms later, drains to 0 and
    // stays dead (no caps, no session, a release changes nothing) until the test calls revive().
    int latch_mv = 0; uint32_t latch_delay_ms = 0, latch_at = 0; bool latched = false;
    void revive() { latch_mv = 0; latched = false; in.vbus_mv = 5000; caps.valid = true; ++in.session; }
    // The real C135 (2026-11-03): the cut is not a latch. recover_after_ms later the output returns by itself with a Hard Reset
    // and the source list stays invalid for caps_after_ms more (the sink must not ask for a PDO before it is announced again).
    uint32_t recover_after_ms = 0, caps_after_ms = 0, latched_at = 0, caps_back_at = 0;
    bool release_ok = true, request_ok = true;
    bool port_off_ok = false; int port_offs = 0;   // the runner's last resort (`pd detach`): refused unless the test allows it
    bool port_off() override {
        ++port_offs;
        if (!port_off_ok) return false;
        in.vbus_mv = 0; in.pd.held = in.pd.epr_mode = false; in.pd.state = pd::SinkState::Idle; in.pd.mv = 0;
        return true;
    }
    bool release_auto_hold = false;   // the 5 V lands as the driver's own PDO 1 answer (held + auto_hold), as after a Hard Reset's re-request
    std::vector<ct::Step> records;
    std::vector<pd::Choice> choices;
    std::vector<int> fc_mas;   // the current each fc request carried
    // The engine's fc::Caps (fctrig::caps()): a SCP / UFCS request makes the charger's capabilities readable, as its session does.
    const fc::Caps* serve_caps = nullptr;
    int serve_caps_from = 1;   // the first fc request that reads the limits: the engine clears them at a session start, so a first attempt that a cut ends before the read leaves none
    std::vector<fc::Proto> protocols;
    fc::Proto no_response_proto = fc::Proto::Count;   // a protocol whose engine fails with NoResponse on the first raised request
    // A unit that acks every setpoint and never moves VBUS (Baseus 140W SCP): a request at least
    // 300 mV off 5 V stays Negotiating at 5 V; with no_change_early the engine ends it as NoChange kScpNoChangeMs later (without,
    // the old engine: the Runner's row timeout decides). restart_after_flat: that session's release is followed by the source's
    // own output restart (restart_*), as that charger's was after every write session.
    fc::Proto no_change_proto = fc::Proto::Count; bool no_change_early = true, restart_after_flat = false, flat_session = false;
    fc::Fail no_change_fail = fc::Fail::NoChange;   // SetIgnored: the set readback never showed the target (FH22 USB-A)
    uint32_t no_change_end_at = 0;
    // An SCP adapter's floor (FH22 USB-A: 4.5 V is held at 5 V): a request below it stays at the floor and ends "set not taken"
    // (SetIgnored) after kScpNoChangeMs, the session held when the Runner keeps it (the engine's abort under keep). 0 = no floor.
    int scp_floor_mv = 0; bool floor_end = false;
    int scp_hole_mv = 0;           // one SCP set the adapter does not take (held where it was, "set not taken" after kScpNoChangeMs)
    bool hole_end = false;
    bool scp_floor_band = false;   // a set whose band (110 %) reaches the floor is taken, VBUS at the floor (fc::Engine in_band)
    // A QC-only bank asked for a protocol it does not speak: the engine ends every request of it as Unsupported (it never got an
    // answer, whatever VBUS did) and the abort puts the lines back to 0 V, so the output is back at 5 V.
    fc::Proto unsupported_proto = fc::Proto::Count;
    // A port that speaks no QC (JT-P18 USB-C, 2026-11-07): every request of the protocol ends in the engine's NoHandshake, VBUS stays at 5 V.
    fc::Proto no_handshake_proto = fc::Proto::Count;
    // pattern usb-a-dpdm-open: every D+/D- protocol ends in its own "no reply" word (the lines go nowhere), whatever the unit.
    bool silent_legacy = false;
    // A source still announcing (PD quiet under kLegacyQuietMs) spoils a new session's first try: race_kind Inline = the request is refused,
    // anything else = the engine's handshake fails with it. race_load also plugs a sink in at the refusal.
    fc::Fail race_kind = fc::Fail::None; bool race_load = false; int race_hits = 0;
    int fc_offset_mv = 0;                             // the output lands this far from the requested voltage (above 5 V)
    bool qc3_swept = false;
    fc::Fail qc3_stop_fail = fc::Fail::NoBand;
    int qc3_stop_mv = 0;   // a QC3 output that stops there once the sweep asked below 5 V: a request above it ends the session "voltage not reached" (NoBand), VBUS held
    int fc_max_mv = 0;                                // a Class A charger: the output stops at this level however high the request (0 = no limit)
    // pattern output-capped-below-advertised (Baseus FH22, 2026-11-08): a PD source accepts every request of its list (PS_RDY, the
    // contract is live) but the converter stops at this level (0 = no cap).
    int pd_max_mv = 0;
    // pattern usb-a-no-load-auto-off (CUKTECH 120W USB-A port, A-to-C cable, no load, 2026-11-15): the port cuts its 5 V output for ~1 s (VBUS
    // ~2 V, CC gone: a new attach session, the cable's Rp returns cut_tail_ms after VBUS is back) and never cuts above 5 V. Two ways to
    // schedule a cut: cut_on_requests = the fc request numbers after which a cut starts cut_delay_ms later (a cut is a no-op once VBUS
    // is up at a raised level), and cut_period_ms (> 0) = a cut at cut_first_ms and every period after it. cut_len_ms is the dark time.
    // After a cut no_handshake_after_cut makes the protocol's next requests fail NoHandshake (the port is back, the charger is silent).
    std::vector<int> cut_on_requests; uint32_t cut_delay_ms = 200, cut_len_ms = 1000, cut_tail_ms = 80, cut_period_ms = 0, cut_first_ms = 0;
    int cut_dark_mv = 2000, cut_fall_mv = 0, cuts_seen = 0; bool no_handshake_after_cut = false, cut_raised = false;
    fc::Fail cut_fail = fc::Fail::NoHandshake;   // the engine's failure at the comeback of a cut (a silent entry window reads NoResponse)   // cut_raised: a cut may hit a raised output too
    uint32_t cut_start_at = 0, cut_end_at = 0, cut_tail_at = 0, cut_next_at = 0; bool cut_on = false;
    std::vector<uint32_t> cut_onsets;
    // The FH22 shape (2026-11-11): a Request at out_script_mv starts a scripted output (out_script: {ms since the Request, VBUS mV},
    // piecewise linear, the last point holds) and the sink's PPS keep-alive: ka_period_ms after the Request (and after every
    // PS_RDY) it re-requests the same level, so the sink is Requesting (not ready) for the next ka_windows entry (cycled) ms.
    int out_script_mv = 0; std::vector<std::pair<uint32_t, int>> out_script; uint32_t out_t0 = 0; bool out_on = false;
    uint32_t ka_period_ms = 0, ka_at = 0, ka_end = 0; std::vector<uint32_t> ka_windows; size_t ka_i = 0;
    unsigned step_ms = 100;   // the poll period of tick()
    // A PD request's output slews linearly from the old level over pd_slew_ms (the source's ramp after PS_RDY; 0 = it jumps).
    unsigned pd_slew_ms = 0; int slew_from = 0, slew_to = 0; uint32_t slew_t0 = 0;
    // Item G (PS_RDY timing quirks): the Accept -> PS_RDY time the sink status stamps (ps_rdy_delay_ms, only for a request at
    // ps_rdy_delay_mv when that is set), and a PS_RDY the sink took as inferred (ps_rdy_inferred_fake).
    uint32_t ps_rdy_delay_ms = 0; int ps_rdy_delay_mv = 0; bool ps_rdy_inferred_fake = false;
    // A scripted PD output shape for the sweep tests (0 = follow the request): pd_offset_mv lands the output this far
    // from it above 5 V; at/above pd_fold_from_mv the output folds back to pd_fold_to_mv (steady - the FH22 shape);
    // pd_drop_at_mv hard-resets the source on the request at that level (a lost source mid-sweep).
    int pd_offset_mv = 0;
    unsigned pd_fold_from_mv = 0, pd_fold_to_mv = 0, pd_drop_at_mv = 0;
    int (*pd_vbus_fn)(unsigned mv) = nullptr;
    // pattern pps-off-at-no-load (splitter run, 2026-11-10): the source takes a Request at a level of collapse_on's PDO type, then
    // drops its output while the port draws collapse_ma: VBUS 3.5 V, 1.8 V, then the port tears the session down (one new session,
    // VBUS stays at 1.8 V until the port restarts by itself 2.5 s after the Request). collapse_after_ready: the Request is answered with PS_RDY first (the contract is
    // live), the collapse starts 200 ms later. Unknown = no collapse.
    pd::PdoType collapse_on = pd::PdoType::Unknown; int collapse_ma = 0; bool collapse_after_ready = false; uint32_t collapse_t0 = 0;
    bool qc2_no_20v = false;                         // pattern qc3-20v-without-qc2-20v: QC2's discrete 20 V level stays at 5 V, QC3 still ramps to 20 V
    // pattern qc-redetect-after-reset (power strip USB-A, 2026-11-07): the HVDCP detection needs a quiet gap after the lines' last
    // reset. A fresh QC2 / QC3 handshake that starts less than this long after the previous session's release gets no answer; a
    // retarget in the live session never does.
    uint32_t redetect_gap_ms = 0, fc_released_at = 0; bool fc_released = false; int redetect_refused = 0;
    // D+/D- after a legacy release: the engine holds them at 0 V for lines_hold_ms (its discharge, 500 ms on the device), and
    // lines_stuck = another owner never lets them go. The trigger refuses "D+/D- busy" (svooc::Refusal::Busy) while they are held.
    uint32_t lines_hold_ms = 0; bool lines_stuck = false;
    bool lines_free_now() const { return !lines_stuck && !(fc_released && in.now - fc_released_at < lines_hold_ms); }
    // The ACCP timeout exit: the engine is Idle after a release but holds the lines this long (fctrig::ufcs_exiting); a start inside it
    // would have taken the engine's 0 V reset, so the Runner must never ask (started_exiting).
    uint32_t accp_exit_ms = 0; int started_exiting = 0;
    uint32_t ufcs_ask_ms = 0;   // a released UFCS session stays Active this long, asking its last questions (Engine::stop(ask))
    std::vector<int> ufcs_asked;   // Runner::ufcs_asks() at each release of a UFCS session (rn set)
    uint32_t ufcs_ask_for = 0, ufcs_over_at = 0; int ufcs_cut_ms = -1;   // a release that asks does it this long, over at ufcs_over_at; >= 0: the output is cut then
    std::vector<int> fc_mvs;                          // the level each fc request asked for
    int fc_5v_mv = 0;                                 // a 5 V request lands here instead (a charger idling at 5.12 V); 0 = at 5 V
    int fc_low_mv = 0;                                // a request below 5 V lands here (an unloaded output cannot sink down); 0 = at the request
    int scp_adapter_mv = 0;                           // the SCP adapter's own voltage readback while its session is up (0 = not read)
    // EPR entry model: a pos 0 request enters EPR (or is refused) and swaps in the EPR source list.
    bool epr_refuse = false; std::uint8_t epr_refuse_code = 0; pd::SourceCaps epr_caps;
    // A release in EPR mode ends with EPR_Mode Exit: the source announces its SPR list again (Baseus 140W, 2026-11-04).
    pd::SourceCaps spr_caps;
    // SPR-mode EPR_Get_Source_Cap model (informational, no entry): info_mode 0 = the sink cannot ask (default, the old behaviour),
    // 1 = the source answers with info_list 60 ms after the ask, 2 = it refuses (Not_Supported), 3 = it stays silent until the
    // sink gives up (1.5 s). info_busy = the first n asks find the line occupied.
    int info_mode = 0, info_asks = 0, info_busy = 0; uint32_t info_at = 0; pd::SourceCaps info_list, info_shown;
    pd::Err epr_info_ask() override {
        ++info_asks;
        if (!info_mode) return pd::Err::NoCaps;
        if (info_busy > 0) { --info_busy; return pd::Err::Busy; }
        in.pd.epr_info = pd::EprInfo::Pending; info_at = in.now + (info_mode == 3 ? pd::kEprInfoMs : 60);
        return pd::Err::Ok;
    }
    // A charger that hard-resets in the middle of the EPR entry (Baseus 140W, 2026-11-05: Enter_Succeeded, chunk 0, our chunk-1
    // request acknowledged, then a Hard Reset ~75 ms later). The next n entries from the SPR contract die that way (entry_resets_row:
    // an EPR row asked from SPR; entry_resets_base: the baseline pos-0 entry): the list goes away for reset_dark_ms, VBUS sags to
    // 3 V, the SPR list comes back and the sink re-contracts 5 V by itself. The attach session does not change (Rd stays on).
    // Until the reset the live list is the PARTIAL EPR one (chunk 0 only: PDOs 1..6, epr + epr_partial, as the PD engine decodes it):
    // that window lasts 8 ms on a healthy source and until the Hard Reset (75 ms) on this one.
    int epr_row_hr = 0;   // the next n PD row Requests made while in EPR mode are answered by a source Hard Reset (it drops EPR mode, re-announces its SPR list)
    int entry_resets_row = 0, entry_resets_base = 0; uint32_t reset_dark_ms = 1500, dip_until = 0, reset_at = 0, partial_ms = 150;   // 150: the tick is 100 ms, one poll must see the window
    uint32_t entry_base_ms = 0, base_end_at = 0;   // the baseline entry is answered that much later (0 = at once)
    std::vector<uint32_t> entry_times;   // `now` of every EPR entry attempt
    enum class RowEntry { Ok, Refused, Silent, Reset };
    std::vector<RowEntry> row_entries; uint32_t entry_end_at = 0; bool entry_silent = false;   // see request_pd; past the end every entry is answered
    int reject_mv = 0; std::vector<uint32_t> reject_times;   // a SPR request at reject_mv is Rejected (the 6 A over-offer probe)
    unsigned reject_above_ma = 0;   // ... only one asking more than this
    // A Xiaomi-style source (SVID 0x2717 listed): the auth chain completes at auth_at (0 = never); until then the sink reports
    // xiaomi_svid without xiaomi_authed.
    bool xiaomi_svid = false; uint32_t auth_at = 0;
    // CUKTECH-style unlock: the moment the chain finishes (auth_at) the source announces auth_caps (raised limits) as its new list.
    bool auth_caps_on = false; pd::SourceCaps auth_caps; uint32_t auth_caps_delay_ms = 0;   // ... that long after the chain finished
    // A Xiaomi bank that answers a Request with a Hard Reset (pattern preauth-list-after-reset, Xiaomi 20K 2026-11-07): the first
    // hr_left Requests at hr_mv on slot hr_pos are taken, then the source resets 100 ms later; the list is dark for reset_dark_ms, then comes back
    // as the fixed PDOs only (hr_short_ms long, the chain re-runs meanwhile: listed, not authed) and then in full again, authed.
    // The sink forgets the SVID on a Hard Reset and learns it again with the list (svid_back_at).
    bool hunt_hr = false; int hr_mv = 20000, hr_pos = 7, hr_left = 1; uint32_t hr_short_ms = 0, hr_full_at = 0, svid_back_at = 0; pd::SourceCaps hr_full;
    // The sink's trace of the chain, as a scripted source and sink would leave it (in.xm points here; a test sets in.xm = nullptr
    // for a page that has no trace): the list in force when the chain finished (pre) and the finishing step (8 or 0x0A).
    pd::XiaomiTrace xm;
    bool xm_reannounce = false;   // caps re-announced after the auth
    uint8_t xm_last_step = 0, xm_finish = 8;
    void begin_cut_entry() {
        spr_caps = caps; caps = epr_caps; caps.epr_partial = true; caps.num_pdos = 6;
        for (unsigned n = 6; n < 11; ++n) caps.pdos[n] = {};
        in.pd.epr_mode = true; in.pd.held = true; in.pd.state = pd::SinkState::EprWaitCaps; in.pd.result = pd::SinkResult::None;
        reset_at = in.now + partial_ms;
    }
    void source_hard_reset() {
        ++in.pd.source_hard_resets; if (spr_caps.valid) caps = spr_caps;   // the source sent it: the sink counts it apart from its own (hard_resets)
        caps.valid = false; caps_back_at = in.now + reset_dark_ms; dip_until = in.now + reset_dark_ms; in.vbus_mv = 3000;
        if (hunt_hr && hr_short_ms) {   // the list comes back short and grows to the full one hr_short_ms later
            hr_full = caps; hr_full.valid = true; hr_full_at = caps_back_at + hr_short_ms;
            caps.num_pdos = 5; caps.pdos[5] = caps.pdos[6] = {};
            if (xiaomi_svid) auth_at = hr_full_at;   // the chain re-runs: listed, authed only with the full list
        }
        if (hunt_hr) { svid_back_at = caps_back_at; in.pd.xiaomi_svid = in.pd.xiaomi_authed = false; }   // the sink clears the chain with the reset
        in.pd.state = pd::SinkState::Idle; in.pd.result = pd::SinkResult::HardReset; in.pd.held = false; in.pd.epr_mode = in.pd.epr_left = false; in.pd.mv = 5000;
    }
    // Power-loss injection: every call the runner makes into its environment is an event. Event number cut_event never happens
    // (nor does anything after it): the K2 lost power just before it. The journal and the charger keep what the earlier
    // events did. k2_rebooted() then brings the same charger back in front of a fresh K2.
    size_t events = 0, cut_event = SIZE_MAX; bool dead = false;
    bool alive() { if (dead) return false; if (events++ == cut_event) { dead = true; return false; } return true; }
    void k2_rebooted() {
        dead = false; cut_event = SIZE_MAX; base_end_at = 0;
        // The charger kept its power: it is back at its 5 V default with its list; the K2 has no contract and a new attach.
        if (in.pd.epr_mode && spr_caps.valid) caps = spr_caps;
        if (!caps.valid && saved.valid) caps = saved;
        caps.valid = true; caps.active_cc = 1; rd_on = true; back_done = true; handed = false; low_until = 0; dip_until = 0; reset_at = 0; latched = false;
        in.vbus_mv = 5000; in.pd.held = in.pd.epr_mode = false; in.pd.mv = 5000; in.pd.pos = 1; in.pd.state = pd::SinkState::Ready;
        in.pd.result = pd::SinkResult::Ok; in.fc_state = fc::State::Idle; in.pd_quiet_ms = 0; ++in.session;
    }
    bool source_exits = false;   // EPR mode ends by the source's own Exit, not the K2's
    std::vector<uint32_t> req_times;   // `now` of every request_pd call, in order (the settle-window tests read it)
    // The PD side played by the real pd::Sink in front of a source that Accepts 10 ms after a Request, moves VBUS and says PS_RDY
    // 210 ms after it: `in.pd` is then the sink's own status (its stamps, its release), not this fake's idea of it. SPR levels only.
    pd::Sink* real = nullptr; uint32_t real_acc = 0, real_rdy = 0; int real_mv = 5000; std::vector<uint32_t> back_times;   // PS_RDY of each 5 V Request
    void real_tick() {
        real->on_vbus(in.vbus_mv, in.now);
        real->tick(in.now);
        pd::TxMsg m;
        while (real->take_tx(m)) {
            real->on_tx_result(true, in.now);
            if ((m.header & 0x1F) != pd::kDataRequest || !((m.header >> 12) & 7)) continue;
            const pd::Pdo& p = caps.pdos[size_t((m.data[3] >> 4) - 1)];
            real_mv = p.type == pd::PdoType::Pps ? int(((m.data[1] | m.data[2] << 8) >> 1) & 0xFFF) * 20 : int(p.max_mv);
            real_acc = in.now + 10; real_rdy = in.now + 210;
        }
        const auto ctl = [&](uint8_t type) { real->on_message(pd::Sop::Sop, pd::make_header(type, 0, 2) | (1u << 8), {}, in.now); };
        if (real_acc && in.now >= real_acc) { real_acc = 0; ctl(pd::kCtlAccept); }
        if (real_rdy && in.now + 60 >= real_rdy) in.vbus_mv = real_mv;
        if (real_rdy && in.now >= real_rdy) { real_rdy = 0; ctl(pd::kCtlPsRdy); if (real_mv == 5000) back_times.push_back(in.now); }
        in.pd = real->status();
    }
    pd::Err request_pd(pd::Choice c) override {
        if (!alive()) return pd::Err::Busy;
        ++pd_requests; choices.push_back(c); req_times.push_back(in.now);
        if (real) { const pd::Err e = real->trigger(c, in.now); in.pd = real->status(); return e; }
        const int vbus_before = in.vbus_mv;
        out_on = false; ka_at = ka_end = 0;   // a new Request ends the scripted output and the keep-alive of the old one
        if (c.pos == 0 || (c.pos >= 8 && !in.pd.epr_mode && epr_caps.valid)) {
            entry_times.push_back(in.now);
            int& resets = c.pos == 0 ? entry_resets_base : entry_resets_row;
            if (resets > 0) { --resets; begin_cut_entry(); return pd::Err::Ok; }
        }
        if (c.pos >= 8 && !in.pd.epr_mode && !row_entries.empty()) {   // the scripted answer to an EPR row's entry, as the sink ends it
            const RowEntry e = row_entries.front();
            if (row_entries.size() > 1 || e != RowEntry::Refused) row_entries.erase(row_entries.begin());   // a last Refused stays
            if (e == RowEntry::Reset) { begin_cut_entry(); return pd::Err::Ok; }
            if (e != RowEntry::Ok) {
                in.pd.held = true; in.pd.state = pd::SinkState::EprEntering; in.pd.result = pd::SinkResult::None; in.pd.epr_fail = 0;
                entry_end_at = in.now + (e == RowEntry::Silent ? pd::kEprEnterMs : 140); entry_silent = e == RowEntry::Silent;
                return pd::Err::Ok;
            }
        }
        if (c.pos >= 1 && c.pos < 8 && !in.pd.epr_mode && (exited || exit_left)) {
            if (exited) exit_times.push_back(in.now);
            exited = false; exit_left = !exit_asks.empty();
            const RowEntry e = exit_left ? exit_asks.front() : RowEntry::Ok;
            if (exit_left) exit_asks.erase(exit_asks.begin());
            if (e == RowEntry::Refused) { reject_times.push_back(in.now); in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Rejected; exited = exit_left = true; return pd::Err::Ok; }
            if (e != RowEntry::Ok) {   // no Accept: the sink sends a Hard Reset itself; or the source sends one
                reset_at = in.now + (e == RowEntry::Silent ? 500 : 30); in.pd.held = true; in.pd.state = pd::SinkState::Requesting; in.pd.result = pd::SinkResult::None;
                exited = exit_left = true;
                return pd::Err::Ok;
            }
            exit_left = false;
        }
        if (c.pos) jr_age_at = in.now;
        if (c.pos == 0 && entry_base_ms) {   // the answer (a list, a refusal) takes its time
            in.pd.state = pd::SinkState::EprEntering; in.pd.result = pd::SinkResult::None; base_end_at = in.now + entry_base_ms;
            return pd::Err::Ok;
        }
        if (c.pos == 0) {
            if (epr_refuse) {
                in.pd.state = pd::SinkState::Failed; in.pd.result = pd::SinkResult::EprFailed; in.pd.epr_fail = epr_refuse_code;
                return pd::Err::Ok;
            }
            spr_caps = caps; caps = epr_caps; in.pd.epr_mode = true; in.pd.held = false;
            in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.mv = 5000;
            return pd::Err::Ok;
        }
        if (!request_ok) return pd::Err::Busy;
        if (!caps.valid) return pd::Err::NoCaps;
        if (epr_row_hr > 0 && in.pd.epr_mode && c.pos >= 1 && c.pos <= 7) {   // Baseus 140 W on its own cable: no EPR_Request in time, Hard Reset
            --epr_row_hr; reset_at = in.now + 30; in.pd.state = pd::SinkState::Requesting; in.pd.result = pd::SinkResult::None; in.pd.held = true;
            return pd::Err::Ok;
        }
        if (hunt_hr && hr_left > 0 && int(c.mv) == hr_mv && int(c.pos) == hr_pos) {   // the Request is taken, then the source resets
            --hr_left; reset_at = in.now + 100; in.pd.state = pd::SinkState::Requesting; in.pd.result = pd::SinkResult::None; in.pd.held = true;
            return pd::Err::Ok;
        }
        if (reject_mv && int(c.mv) == reject_mv && c.pos < 8 && c.ma > reject_above_ma) {   // the source Rejects the request and keeps the old contract
            reject_times.push_back(in.now); in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Rejected;
            return pd::Err::Ok;
        }
        if (pd_drop_at && pd_requests >= pd_drop_at && pd_requests < pd_drop_at + pd_drop_times) {
            // The source hard-resets and re-attaches: a new session, VBUS gone for 2.5 s, the contract is lost.
            ++in.session; low_until = in.now + 2500; in.vbus_mv = 0;
            in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.mv = 5000;
            return pd::Err::Ok;
        }
        if (pd_drop_at_mv && unsigned(c.mv) == pd_drop_at_mv) {
            ++in.session; low_until = in.now + 2500; in.vbus_mv = 0;
            in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.mv = 5000;
            return pd::Err::Ok;
        }
        if (collapse_on != pd::PdoType::Unknown && c.pos <= caps.num_pdos && caps.pdos[c.pos - 1].type == collapse_on) {
            if (c.mv > 5000) collapse_t0 = in.now + (collapse_after_ready ? 200 : 0);
            if (c.mv > 5000 && !collapse_after_ready) {   // Accept, no PS_RDY: the sink waits in Transition
                in.pd.state = pd::SinkState::Transition; in.pd.result = pd::SinkResult::None; in.pd.held = true;
                in.pd.pos = c.pos; in.pd.mv = c.mv;
                return pd::Err::Ok;
            }
        }
        in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok;
        in.pd.accept_at = in.now;
        in.pd.ps_rdy_at = in.now + (!ps_rdy_delay_mv || int(c.mv) == ps_rdy_delay_mv ? ps_rdy_delay_ms : 0u);
        if (no_stamps) in.pd.ps_rdy_at = 0;
        in.pd.ps_rdy_inferred = ps_rdy_inferred_fake;
        if (c.pos >= 8 && !in.pd.epr_mode && epr_caps.valid) { spr_caps = caps; caps = epr_caps; }   // the sink enters EPR first
        in.pd.held = true; in.pd.epr_mode = in.pd.epr_mode || c.pos >= 8;
        if (latch_mv && int(c.mv) == latch_mv) latch_at = in.now + latch_delay_ms + 1;
        in.pd.pos = c.pos; in.pd.mv = c.mv;
        in.vbus_mv = low_mv_for_3v3 && c.mv == 3300 ? low_mv_for_3v3 : int(c.mv);   // the output level of a PD request
        if (c.mv >= 5000) {   // the scripted output shape of the sweep tests
            if (pd_vbus_fn) in.vbus_mv = pd_vbus_fn(c.mv);
            else if (pd_fold_from_mv && unsigned(c.mv) >= pd_fold_from_mv) in.vbus_mv = int(pd_fold_to_mv);
            else if (pd_offset_mv) in.vbus_mv = int(c.mv) + pd_offset_mv;
        }
        if (pd_max_mv && int(c.mv) > pd_max_mv) in.vbus_mv = pd_max_mv;
        if (out_script_mv && int(c.mv) == out_script_mv && !out_script.empty()) {
            out_on = true; out_t0 = in.now; in.vbus_mv = out_script.front().second;
            if (ka_period_ms) ka_at = in.now + ka_period_ms;
        }
        if (pd_slew_ms && c.mv >= 5000 && in.vbus_mv != vbus_before) { slew_from = vbus_before; slew_to = in.vbus_mv; slew_t0 = in.now; in.vbus_mv = vbus_before; }
        return pd::Err::Ok;
    }
    fc::Fail request_fc(fc::Proto p, int mv, bool retarget, int ma) override {
        if (!retarget && in.fc_exiting) ++started_exiting;
        if (!alive()) return fc::Fail::NoHandshake;
        // As Engine::set_target: only a negotiating, active or held session takes a new level, an ended one let the lines go.
        if (retarget && in.fc_state != fc::State::Negotiating && in.fc_state != fc::State::Active && !in.fc_held) { ++dead_retargets; return fc::Fail::Unsupported; }
        in.fc_held = false;   // a request takes the held lines (a retarget continues them, a new session replaces them)
        floor_end = false;
        ++fc_requests; retargets += retarget; retarget_log.push_back(retarget); protocols.push_back(p); fc_mas.push_back(ma); fc_mvs.push_back(mv);
        if (std::find(cut_on_requests.begin(), cut_on_requests.end(), fc_requests) != cut_on_requests.end()) cut_start_at = in.now + cut_delay_ms;
        if (cut_on) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; return fc::Fail::None; }   // the output is dark: nobody answers
        if (no_handshake_after_cut && cuts_seen) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; in.vbus_mv = 5000; return fc::Fail::None; }
        if (port_boot_ms && port_back_at && !retarget && in.now - port_back_at < port_boot_ms) {   // the port's D+/D- block is still starting
            ++boot_refused; in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; return fc::Fail::None;
        }
        if (ra_dead_legacy && ra_on) { ++ra_dead_fc; return fc::Fail::NoHandshake; }
        if (serve_caps && fc_requests >= serve_caps_from && (p == fc::Proto::Scp || p == fc::Proto::Ufcs)) in.fc_caps = serve_caps;
        if (glitch_at == fc_requests) ++in.session;   // CC blip: new session, VBUS unchanged
        if (link_guard && handed && in.pd_quiet_ms < k2::link::kCapsStaleMs && !ct::legacy_guard_override()) { ++guard_refusals; return fc::Fail::Inline; }
        if (race_kind != fc::Fail::None && !retarget && in.pd_quiet_ms < ct::kLegacyQuietMs) {
            ++race_hits;
            if (race_load) in.inline_load = true;
            if (race_kind == fc::Fail::Inline) return fc::Fail::Inline;
            in.fc_state = fc::State::Failed; in.fc_fail = race_kind; in.vbus_mv = 5000; return fc::Fail::None;
        }
        fc_times.push_back(in.now);
        if (qc2_refuse_above && p == fc::Proto::Qc2 && mv > qc2_refuse_above) return fc::Fail::Unsupported;   // a QC2 level it lacks
        if (no_response_proto == p && mv > 5000) {    // the engine gave up: the output never left 5 V
            in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoResponse; in.vbus_mv = 5000; nr_hold = true;
            return fc::Fail::None;
        }
        if (redetect_gap_ms && !retarget && (p == fc::Proto::Qc2 || p == fc::Proto::Qc3) && fc_released && in.now - fc_released_at < redetect_gap_ms) {
            ++redetect_refused; in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; in.vbus_mv = 5000; return fc::Fail::None;
        }
        if (silent_legacy) { in.fc_state = fc::State::Failed; in.fc_fail = silent_fail(p); in.vbus_mv = 5000; return fc::Fail::None; }
        if (p == fc::Proto::Ufcs && ufcs_n++ < int(ufcs_ends.size()) && ufcs_ends[size_t(ufcs_n) - 1] != fc::Fail::None) {
            in.fc_state = fc::State::Negotiating; in.fc_fail = fc::Fail::None; in.fc_heard = true; in.vbus_mv = 5170;
            ufcs_end_at = in.now + ufcs_end_ms;
            return fc::Fail::None;
        }
        if (no_handshake_proto == p) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; in.vbus_mv = 5000; return fc::Fail::None; }
        if (unsupported_proto == p) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::Unsupported; in.vbus_mv = 5000; return fc::Fail::None; }
        if (scp_hole_mv && p == fc::Proto::Scp && mv == scp_hole_mv) {
            in.fc_state = fc::State::Negotiating; in.fc_fail = fc::Fail::None; floor_end = hole_end = true;
            no_change_end_at = in.now + fc::kScpNoChangeMs;
            return fc::Fail::None;
        }
        if (scp_floor_mv && p == fc::Proto::Scp && mv < scp_floor_mv && !(scp_floor_band && mv * 11 / 10 >= scp_floor_mv)) {
            in.fc_state = fc::State::Negotiating; in.fc_fail = fc::Fail::None; in.vbus_mv = scp_floor_mv; floor_end = true;
            no_change_end_at = in.now + fc::kScpNoChangeMs;
            return fc::Fail::None;
        }
        if (no_change_proto == p && (mv >= 5300 || mv <= 4700)) {
            in.fc_state = fc::State::Negotiating; in.fc_fail = fc::Fail::None; in.vbus_mv = 5000; flat_session = true;
            if (no_change_early) no_change_end_at = in.now + fc::kScpNoChangeMs;
            return fc::Fail::None;
        }
        if (drop_at == fc_requests) { ++in.session; low_until = in.now + (gone ? 1000000 : 4000); in.vbus_mv = gone ? 0 : 4450; return fc::Fail::None; }
        if (!request_ok) return fc::Fail::NoHandshake;
        if (silent_session_ms && (p == fc::Proto::Vooc || p == fc::Proto::SuperVooc || p == fc::Proto::SuperVooc65)) {
            in.fc_state = fc::State::Negotiating; in.fc_fail = fc::Fail::None; in.vbus_mv = 5000; silent_end_at = in.now + silent_session_ms;
            return fc::Fail::None;
        }
        if (contract_blocks_legacy && !handed && !retarget) { fc_blocked++; return fc::Fail::NoHandshake; }
        if (fussy && !retarget) { if (!fresh) { ++fussy_fails; return fc::Fail::NoHandshake; } fresh = false; }
        in.fc_state = fc::State::Active; in.vbus_mv = mv > 5000 ? mv + fc_offset_mv : fc_5v_mv ? fc_5v_mv : mv;
        if (qc3_floor_mv && p == fc::Proto::Qc3 && mv < qc3_floor_mv - 300) { in.vbus_mv = qc3_floor_mv; in.fc_floor_mv = qc3_floor_mv; }
        if (mv < 5000 && fc_low_mv) in.vbus_mv = fc_low_mv;
        if (scp_floor_band && p == fc::Proto::Scp && mv < scp_floor_mv) in.vbus_mv = scp_floor_mv;
        if (plus_coarse_mv && p == fc::Proto::Qc3Plus && mv > 5000) in.fc_plus_coarse_mv = plus_coarse_mv;
        in.fc_adapter_mv = p == fc::Proto::Scp ? scp_adapter_mv : 0;
        if (fc_max_mv && mv > fc_max_mv) in.vbus_mv = fc_max_mv;   // a Class A charger answers the request and stays at its top level
        if (p == fc::Proto::Qc3 && mv < 5000) qc3_swept = true;
        if (qc3_stop_mv && qc3_swept && p == fc::Proto::Qc3 && mv > qc3_stop_mv) { in.vbus_mv = qc3_stop_mv; in.fc_state = fc::State::Failed; in.fc_fail = qc3_stop_fail; }
        if (qc2_no_20v && p == fc::Proto::Qc2 && mv == 20000) in.vbus_mv = 5100;
        if (qc2_top_12v && p == fc::Proto::Qc2 && mv == 20000) { in.vbus_mv = 11990; in.fc_state = fc::State::Negotiating; }
        return fc::Fail::None;
    }
    // UFCS sessions that fail: how the n-th request of the run ends (None or past the end: it is served), ufcs_end_ms after it. The charger
    // spoke in each. Run 21 of the Anker A120M (2026-12-31): 819 ms from the request to the end of the Power_Ready wait.
    std::vector<fc::Fail> ufcs_ends; int ufcs_n = 0; uint32_t ufcs_end_ms = 819, ufcs_end_at = 0;
    void release(bool pd) override {
        if (!alive()) return;
        if (!pd) ufcs_end_at = 0;
        jr_age_at = in.now;
        if (!pd && rn && !protocols.empty() && protocols.back() == fc::Proto::Ufcs) { ufcs_asked.push_back(rn->ufcs_asks()); ufcs_ask_ms = ufcs_asked.back() ? ufcs_ask_for : 0; in.fc_exiting = false; }
        ++releases; fc_releases += !pd; if (!pd) in.fc_held = false;
        if (real && pd) { real->release(in.now); in.pd = real->status(); return; }
        collapse_t0 = 0; in.ibus_ma = 0; out_on = false; ka_at = ka_end = 0; silent_end_at = 0; no_change_end_at = 0;
        if (!pd && restart_after_flat && flat_session) restart_at = in.now + restart_delay_ms;
        if (!pd) { flat_session = false; fc_released = true; fc_released_at = in.now; }
        if (!pd && restart_on_release && fc_releases == restart_on_release) restart_at = in.now + restart_delay_ms;
        if (!pd && reannounce_ms && handed) { chatter_from = in.now + reannounce_after_ms; chatter_until = chatter_from + reannounce_ms; ++reannounces; }
        if (!release_ok || latched) return;
        in.vbus_mv = 5000;
        if (pd && in.pd.epr_mode && spr_caps.valid) { if (exit_list_ms) exit_list_at = in.now + exit_list_ms; else caps = spr_caps; }
        if (pd && release_ps_rdy && in.pd.held && (in.pd.epr_mode || in.pd.pos != 1)) in.pd.back_at = in.now;   // once: a repeated release sends nothing, as one at PDO 1
        if (pd && in.pd.epr_mode) { exit_rdy_at = exit_rdy_ms && !exit_list_ms ? in.now + exit_rdy_ms : 0; exited = true; }
        if (pd && in.pd.epr_mode) in.pd.epr_left = !source_exits;
        if (pd) { in.pd.held = in.pd.epr_mode = false; in.pd.state = exit_rdy_at ? pd::SinkState::Requesting : pd::SinkState::Ready; in.pd.mv = 5000; }
        if (pd && release_auto_hold) { in.pd.held = in.pd.auto_hold = true; in.pd.pos = 1; }
        else in.fc_state = fc::State::Idle;
    }
    // The SVOOC ceiling stage: ceiling_start's answer (0 = the trigger started) and a scripted guarded trigger. t = ms since the
    // start. The ladder is judged at ceil_judged_ms (0 = never; word 0x06D, 4 asks); ceil_partial_word is what the adapter went on
    // under from ceil_partial_ms; the trigger ends by itself with ceil_abort at ceil_end_ms (0 = it runs until stopped). After
    // ceiling_stop it still runs ceil_exit_ms (its exit watch), then reports Stopped.
    uint8_t ceil_refuse = 0, ceil_abort = 0, ceil_commands = 9;
    int ceil_starts = 0, ceil_stops = 0; bool ceil_on = false;
    uint32_t ceil_judged_ms = 0, ceil_partial_ms = 0, ceil_end_ms = 0, ceil_exit_ms = 1000, ceil_t0 = 0, ceil_stop_t = 0, ceil_start_at = 0;
    uint16_t ceil_partial_word = 0;
    uint32_t ceil_quiet_at_ms = 0;   // the adapter's last edge this long after the start (0 = it keeps talking); the trigger runs on
    uint16_t ceil_vmax_mv = 0;       // the highest VBUS the trigger saw
    // The adapter drops VBUS this long after the K2 stopped the trigger (0 = never; hardware 2026-11-15: 80 ms, 7.98 V -> 2.09 V ->
    // 0.74 V in 60 ms) and keeps it off until the K2's Rd goes off and on again (or, ceil_drop_forever, never gives it back).
    uint32_t ceil_drop_ms = 0, ceil_drop_at = 0; bool ceil_drop_forever = false;
    // The adapter's own ramp: ceil_ramp_mv on VBUS from 500 ms after the start (the K2's trigger, no load), back at 5 V
    // ceil_ramp_back_ms after the stop (0 = it stays up).
    int ceil_ramp_mv = 0; uint32_t ceil_ramp_back_ms = 100;
    uint8_t ceiling_start() override {
        ++ceil_starts; ceil_start_at = in.now;
        if (!lines_free_now()) return uint8_t(svooc::Refusal::Busy);
        if (ceil_refuse) return ceil_refuse;
        ceil_on = true; ceil_t0 = in.now; ceil_stop_t = 0;
        return 0;
    }
    void ceiling_stop() override { ++ceil_stops; if (ceil_on && !ceil_stop_t) ceil_stop_t = in.now; }
    void ceil_tick() {
        if (!ceil_on) return;
        if (ceil_drop_ms && ceil_stop_t && !ceil_drop_at && in.now - ceil_stop_t >= ceil_drop_ms) ceil_drop_at = in.now;
        if (ceil_drop_at && (ceil_drop_forever || rd_on_at <= ceil_drop_at)) {
            const uint32_t d = in.now - ceil_drop_at;
            in.vbus_mv = d < 20 ? 2089 : d < 40 ? 1256 : d < 60 ? 738 : 300;
        }
        const uint32_t t = in.now - ceil_t0;
        if (ceil_ramp_mv && !ceil_drop_at && t >= 500) {
            if (ceil_stop_t && ceil_ramp_back_ms && in.now - ceil_stop_t >= ceil_ramp_back_ms) { in.vbus_mv = 5000; ceil_ramp_mv = 0; }
            else in.vbus_mv = ceil_ramp_mv;
        }
        const bool judged = ceil_judged_ms && t >= ceil_judged_ms;
        in.svooc.judged = judged; in.svooc.commands = ceil_commands;
        const bool quiet = ceil_quiet_at_ms && t >= ceil_quiet_at_ms;
        in.svooc.quiet_ms = quiet ? t - ceil_quiet_at_ms : 0;
        in.svooc_last_ms = uint16_t(quiet ? ceil_quiet_at_ms : t);
        in.svooc_vmax_mv = ceil_vmax_mv;
        in.svooc_word = judged ? 0x06D : (ceil_partial_ms && t >= ceil_partial_ms) ? ceil_partial_word : 0;
        in.svooc_asks = judged ? 4 : in.svooc_word ? 2 : 0;
        if (ceil_stop_t) {
            in.svooc.running = in.now - ceil_stop_t < ceil_exit_ms;
            in.svooc.abort = in.svooc.running ? 0 : uint8_t(svooc::Abort::Stopped);
        } else if (ceil_end_ms && t >= ceil_end_ms) { in.svooc.running = false; in.svooc.abort = ceil_abort; }
        else { in.svooc.running = true; in.svooc.abort = 0; }
    }
    // detach_vbus is the VBUS the last detach() saw.
    int detach_vbus = -1;
    // A run's end: attached (Rd on) the source is up, detached (the Rd stays off, nobody presents it at the end) it is dark.
    int end_vbus() const { return rd_on ? 5000 : 0; }
    // Journal hooks: what the UI Env does, so a test can cut the run anywhere and reboot into the journal.
    cj::Journal* jr = nullptr;
    const ct::Runner* rn = nullptr;
    std::vector<std::pair<ct::Phase, size_t>> phases;
    std::vector<std::pair<size_t, uint8_t>> attempts;   // journaled loss counters (step index, count)
    bool no_stamps = false;   // no PS_RDY time in the sink's status: every ask waits in full
    bool release_ps_rdy = false;   // the source answers the release's 5 V Request with a PS_RDY of its own
    // Behind our EPR exit the source gives its SPR list again; its PS_RDY for the sink's answer comes exit_rdy_ms after the release (0 = never).
    // exit_list_ms: the list itself comes that late (the PS_RDY then counts from it).
    // exit_asks: the scripted answers to the first SPR Request behind each exit, one per Request; past the end each is taken.
    uint32_t exit_rdy_ms = 0, exit_rdy_at = 0, exit_list_ms = 0, exit_list_at = 0; bool exited = false, exit_left = false; std::vector<RowEntry> exit_asks; std::vector<uint32_t> exit_times;
    std::vector<uint32_t> posts;   // the capture's post window of every PD hold
    void hold_begin(const ct::Step&, uint32_t post_ms) override { posts.push_back(post_ms); }
    void phase(ct::Phase p, size_t i) override { if (!alive()) return; phases.push_back({p, i}); if (jr && rn) jr->phase(p, rn->steps(), i); }
    // The UI's journal_ready()/journal_waited(): a test sets journal_blocked to model section files still to be written.
    // jr_lazy: the page's own way instead: one file per poll, never within 600 ms of a contract (kAfterContractMs) or in a request,
    // and not before the first EPR entry: the plan is still owed there.
    bool journal_blocked = false, jr_lazy = false; uint32_t jr_age_at = 0;
    void journal_step() {
        if (!jr_lazy || !jr || !rn || dead || entry_times.empty() || rn->quiet() || !jr->pending() || in.now - jr_age_at < 600) return;
        jr->pump(rn->run_id(), jopts, rn->evidence(), rn->steps());
    }
    std::vector<uint32_t> waited;   // wait-for-replan durations, one per request that was parked and then went
    bool journal_ready() override { return !journal_blocked && !(jr_lazy && jr && jr->plan_pending()); }
    void journal_waited(uint32_t ms) override { waited.push_back(ms); }
    void attempt(size_t i, uint8_t n) override { attempts.push_back({i, n}); if (jr) jr->attempt(i, n); }   // restore() time: not a run event
    std::vector<size_t> closings;   // records journaled before each closing() call
    void closing(ct::Reason r) override {   // the UI closes the journal here, before the skip rows are written
        if (!alive()) return;
        closings.push_back(records.size());
        if (jr) jr->finish(uint8_t(ct::State::Stopped), uint8_t(r));
    }
    ct::Options jopts{};   // the options the journaled run started with (the UI keeps them too)
    int plan_changes = 0;
    // The UI notes the change and pumps one file per tick; the Fake writes all of it at once (the journal's own tests cover the pieces).
    void plan_changed() override {
        ++plan_changes;
        if (!jr || !rn) return;
        jr->note_plan(rn->steps()); jr->note_evidence(rn->evidence());
        if (!jr_lazy) jr->settle(rn->run_id(), jopts, rn->evidence(), rn->steps());
    }
    // pattern budget-reannounce-mid-run: (follow, withdrawn, back) of every mid-run re-plan, in call order.
    std::vector<std::array<unsigned, 3>> replans;
    void replan(unsigned follow, unsigned withdrawn, unsigned back) override { replans.push_back({follow, withdrawn, back}); }
    std::vector<bool> record_quiet;   // Runner::quiet() at the moment of each record() (a row's verdict is decided while it is in flight)
    uint32_t mi_chain_at = 0;   // when the Xiaomi chain row was recorded
    void record(const ct::Step& s) override {
        if (!alive()) return;
        records.push_back(s);
        if (s.reason == ct::Reason::MiChain && !mi_chain_at) mi_chain_at = in.now;
        if (rn) record_quiet.push_back(rn->quiet());
        if (jr && rn) {
            jr->note(rn->steps(), size_t(&s - rn->steps().data()));
            if (!jr_lazy) jr->settle(rn->run_id(), jopts, rn->evidence(), rn->steps());
        }
    }
    // Unit lifecycle model (docs/features/CHARGER_TEST_FLOW.md): detach() = Rd off, the source drops its output and its caps; attach(mode) =
    // Rd on, back_ms later VBUS is 5 V with fresh caps and a new session. A Pd attach comes with a 5 V contract at once; a Legacy
    // attach is PD-silent: the charger either falls back (quiet from then on) or stays in PD (re-sends its caps, never quiet).
    int detaches = 0, attaches_pd = 0, attaches_legacy = 0, restores = 0, rescans = 0, handovers = 0;
    std::vector<char> seq;   // 'D' detach, 'P' Pd attach, 'L' Legacy attach, in call order
    bool stays_pd = false, handed = false;
    bool contract_blocks_legacy = false;  // a legacy trigger inside a PD contract gets no handshake (a resumed unit has no detach)
    int fc_blocked = 0;
    int vbus_after_handover = 5000;
    uint32_t chatter_until = 0;   // a charger that still sends caps until this time, then goes quiet
    uint32_t chatter_from = 0;    // ... starting at this time (0 = from the attach)
    // pattern output-reset-after-unanswered-scp (UGREEN X865, 2026-11-15): restart_on_release'th fc release
    // (0 = never) is followed restart_delay_ms later by a cut of the source's own output (VBUS 0.1 V for restart_dark_ms, the attach
    // session unchanged: the Rp stays), then VBUS is back at 5 V and restart_caps_ms after that the source announces its list to the
    // PD-silent sink for restart_chatter_ms (r1a: ~300 ms after VBUS; the same charger's PD-silent attach announced for ~6.1 s).
    int restart_on_release = 0; uint32_t restart_delay_ms = 30, restart_dark_ms = 1000, restart_caps_ms = 100, restart_chatter_ms = 0;
    uint32_t restart_at = 0, restart_back_at = 0;
    // The same charger's restart as a whole (2026-12-10 soak test 30): after a cut or a restart its D+/D- block is
    // back only port_boot_ms after VBUS (a handshake before that gets no answer: D+ still high, pre=1), and a cut's comeback announces the
    // list to the PD-silent sink for cut_chatter_ms (from restart_caps_ms after VBUS). port_back_at = the last comeback of either.
    uint32_t port_boot_ms = 0, cut_chatter_ms = 0, port_back_at = 0; int boot_refused = 0;
    // pattern reannounce-after-own-release (Anker IQ4): the source reads every D+/D- release (the fc engine's reset to
    // 5 V) as a re-plug and announces its list to the PD-silent sink reannounce_after_ms later, for reannounce_ms, VBUS never below 5 V.
    // attach_flood_ms: the same announcement after every PD-silent attach (the IQ4's first attach: ~7.4 s of caps).
    uint32_t reannounce_after_ms = 0, reannounce_ms = 0, attach_flood_ms = 0; int reannounces = 0;
    // The fc engine's link guard (link::inline_now): a legacy trigger is refused "PD or load active" while the driver still holds
    // decoded caps, i.e. a PD frame arrived less than 2000 ms ago (the legacy-only driver drops stale caps after 2 s of quiet).
    bool link_guard = false; int guard_refusals = 0;
    std::vector<uint32_t> fc_times;   // `now` of every request_fc call the guard let through
    std::vector<uint32_t> detach_times; std::vector<bool> detach_contract;   // detach_times = `now` of every detach(); detach_contract = a 5 V PDO 1 contract stood at it
    // CJ21-style give-up: after the Legacy attach it cycles 4 s caps, ~1 s hard reset (VBUS low, ~0.8 s of quiet after
    // VBUS is back before caps resume) until it disables PD at give_up_ms after the attach.
    uint32_t give_up_ms = 0, handed_at = 0;
    // pattern silent-sink-output-off (GaN3 65W): in every PD-silent attach the source switches its output off silent_off_ms after the
    // attach (VBUS 0, the Rp gone: one new session) and keeps it off until the next PD attach.
    uint32_t silent_off_ms = 0, silent_off_seen = 0;
    // Rd off -> the source drops its output (vbus 2.5 V for dark_ms, then 0) and its caps; Rd on -> back_ms later VBUS is 5 V with
    // fresh caps, a new session and a 5 V contract (Pd mode), unless the source stays silent / dark / never lets go.
    bool rd_on = true, never_dark = false, silent_after_rd = false, no_vbus_after_rd = false;
    bool no_contract = false;          // a Pd attach whose 5 V contract never comes
    uint32_t contract_delay_ms = 0, contract_at = 0;   // ... or comes this long after the caps
    uint32_t dark_ms = 1500, back_ms = 700, rd_off_at = 0, rd_on_at = 0; bool back_done = false;
    // pattern shared-bus-split: the Pd attach's 5 V contract (PS_RDY at PDO 1) lands, but the source holds this
    // voltage on VBUS instead of 5 V (0 = 5 V). wrong_decay_rel / wrong_decay_mv: the reading falls to that level
    // this long after the contract landed (the row must record the highest VBUS of the wait, not the timeout reading).
    int attach_wrong_mv = 0; uint32_t wrong_decay_rel = 0, wrong_decay_at = 0; int wrong_decay_mv = 0;
    // pattern slow-rp-wake: the source's Rp drops rp_drop_rel ms after the attach's Rd went on (caps invalid, no
    // active CC, VBUS dark) and its standby pull-up answers with fresh caps rp_back_rel ms after the Rd.
    uint32_t rp_drop_rel = 0, rp_back_rel = 0; bool rp_dropped = false, rp_done = false;
    ct::Mode attach_mode = ct::Mode::Pd;
    int fc_at_off = -1, pd_at_off = -1;
    pd::SourceCaps saved;   // the list the charger announces again after an attach (a non-PD source has none)
    // A source that lists more PDOs once we answered its Get_Sink_Cap_Extended (UGREEN X865, 2026-11-04): after a Pd attach the
    // first list is `saved`; grow_after_ms later it announces `grown`.
    pd::SourceCaps grown; uint32_t grow_after_ms = 0, grow_at = 0;
    // A source that gates a list on the cable it read (OnePlus 120W, hardware 2026-12-12): every Pd attach starts on first_list; a
    // Get_Source_Cap (Env::ask_caps) is answered ask_answer_ms later with gated_list, and the sink then Requests on it (Ready drops
    // for ask_req_ms). ask_mode: 0 = the Env default (nothing to ask), 1 = answered, 2 = silent, 3 = the line stays Busy,
    // 4 = answered by a source Hard Reset. in.caps_rx counts every list the source sends.
    pd::SourceCaps first_list, gated_list;
    int ask_mode = 0, caps_asks = 0; uint32_t ask_answer_ms = 100, ask_req_ms = 100, ask_answer_at = 0, ask_ready_at = 0;
    std::vector<uint32_t> ask_times;
    pd::Err ask_caps() override {
        if (!alive()) return pd::Err::Busy;
        ++caps_asks; ask_times.push_back(in.now);
        if (ask_mode == 0) return pd::Err::BadChoice;
        if (ask_mode == 3) return pd::Err::Busy;
        if (ask_mode == 1 || ask_mode == 4) ask_answer_at = in.now + ask_answer_ms;
        return pd::Err::Ok;
    }
    void detach() override {
        if (!alive()) return;
        if (caps.valid) saved = caps;
        detach_times.push_back(in.now); detach_contract.push_back(in.pd.state == pd::SinkState::Ready && in.pd.pos == 1 && in.vbus_mv >= 4750 && in.vbus_mv <= 5500);
        ++detaches; detach_vbus = in.vbus_mv; seq.push_back('D'); rd_on = false; rd_off_at = in.now; fc_at_off = fc_requests; pd_at_off = pd_requests;
        if (reannounce_ms) chatter_from = chatter_until = 0;   // a detach ends the announcement; the next attach starts its own
        handed = false; caps.valid = false; in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.epr_mode = false;
        in.pd.epr_info = pd::EprInfo::None; info_shown = {};
        in.pd.mv = 5000; in.fc_state = fc::State::Idle; low_now = false;
    }
    void attach(ct::Mode m) override {
        if (!alive()) return;
        cc_serve();
        (m == ct::Mode::Pd ? attaches_pd : attaches_legacy)++; seq.push_back(m == ct::Mode::Pd ? 'P' : 'L');
        ra_at_attach.push_back(ra_on ? 'R' : '-');
        rd_on = true; rd_on_at = in.now; back_done = false; attach_mode = m; fresh = true;
    }
    void keep_attach() override { if (alive()) { ++keeps; seq.push_back('K'); } }   // START's attach goes on: the session, the list and the contract stay
    int keeps = 0; const ct::Runner* runner = nullptr; std::string reuse_log;
    void legacy_only(bool on) override { if (!on) { ++restores; handed = false; } }
    // The cable identity (Ra mode + spoof) of the run: the Runner asks for it on at a Pd-mode attach and off at a Legacy one. A
    // charger that goes PD-deaf to the D+/D- handshakes while the Ra mode is on (Baseus 70W, 2026-11-07) fails every Legacy
    // request until identity(false). ra_log = the calls ('R' on, 'r' off); ra_at_attach = the Ra state each attach found.
    bool ra_on = false, ra_dead_legacy = false; int ra_dead_fc = 0;
    std::string ra_log, ra_at_attach;
    void identity(bool on) override {
        if (!alive()) return;
        ra_on = on; ra_log.push_back(on ? 'R' : 'r');
        if (on && cc_base_saved) { caps = cc_base; saved = cc_base; cc_base_saved = false; }   // the run's own identity: the list the charger gives it
    }
    // The cable check's identities: cable_log = the calls ('0' no e-marker, '1' 3 A, '2' 5 A EPR); cc_ret = what each answers; cc_caps =
    // the list the charger gives that identity (null: the run's list), served from the attach (or hold) that follows.
    std::string cable_log; std::array<ct::CableSkip, 3> cc_ret{ct::CableSkip::NoSpoof, ct::CableSkip::NoSpoof, ct::CableSkip::NoSpoof};   // default: no reads (older tests' attach counts)
    std::array<const pd::SourceCaps*, 3> cc_caps{}; int cc_pending = -1; pd::SourceCaps cc_base{}; bool cc_base_saved = false;
    bool qc2_top_12v = false;   // a Class A charger: the QC2 20 V code leaves the output at 12 V, the engine goes on negotiating
    bool read3_is_runs = false;   // the run's identity is the 5 A EPR one (ChargerTestSession::run_identity_on)
    bool run_identity_on() override { return read3_is_runs; }
    ct::CableSkip cable_identity(ct::CableId k) override {
        cable_log.push_back(char('0' + int(k)));
        const auto r = cc_ret[size_t(k)];
        if (r == ct::CableSkip::Ran) cc_pending = int(k);
        return r;
    }
    void cc_serve() {
        if (cc_pending < 0) return;
        if (const auto* c = cc_caps[size_t(cc_pending)]) {
            if (!cc_base_saved) { cc_base = saved.valid ? saved : caps; cc_base_saved = true; }
            caps = *c; saved = *c;   // the comeback after the attach serves `saved`
        }
        cc_pending = -1;
    }
    // A self-powered K2 never opens CC: hold(mode) is the unit boundary that keeps the pinned Rd and VBUS. A Pd hold is a
    // Soft_Reset (the source announces its list again, a 5 V contract follows); a Legacy hold is PD-silent. VBUS stays up
    // the whole time (keep_vbus), the attach session still changes once the source has answered.
    int holds = 0, holds_pd = 0, holds_legacy = 0, min_vbus = 1 << 20; bool keep_vbus = false; uint32_t hold_ms = 400;
    void hold(ct::Mode m) override {
        if (!alive()) return;
        cc_serve();
        if (caps.valid) saved = caps;
        ++holds; (m == ct::Mode::Pd ? holds_pd : holds_legacy)++; seq.push_back(m == ct::Mode::Pd ? 'h' : 'l');
        keep_vbus = true; rd_on = true; rd_on_at = in.now; back_done = false; attach_mode = m; fresh = true;
        handed = false; caps.valid = false; in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.epr_mode = false;
        in.pd.epr_info = pd::EprInfo::None; info_shown = {}; in.pd.mv = 5000; in.fc_state = fc::State::Idle;
    }
    // A charger that answers one handshake per CC re-attach (stale after the first legacy session of an attach).
    bool fussy = false, fresh = false; int fussy_fails = 0;
    // Source probe model (the page asks the charger for its identity at 5 V): 0 = not available, 1 = the charger answers
    // after probe_answer_ms, 2 = it ignores the probe (the page never reports it done).
    int probe_mode = 0, probe_starts = 0, probe_stops = 0;
    uint32_t probe_at = 0, probe_answer_ms = 100, probe_stop_at = 0; bool probing = false;
    bool probe_identity(bool on) override {
        if (on && runner) reuse_log.push_back(runner->start_answers_hold() ? 'k' : '-');
        if (on) { ++probe_starts; probe_at = in.now; probing = probe_mode != 0; return probe_mode != 0; }
        ++probe_stops; probe_stop_at = in.now; probing = false; return false;
    }
    bool rescan_low = false, low_now = false;   // a source that sags below vSafe5V after the attach and never settles
    unsigned blocked_ms = 0;   // what the driver's rescan would hold the main loop for
    void pd_rescan() override {
        ++rescans;
        for (const pd::Op& op : pd::rescan_plan(false)) blocked_ms += op.kind == pd::OpKind::Delay ? op.value : 0u;
    }
    Fake() {
        ct::legacy_tune_reset();
        in.vbus_mv = 5000; in.cap_mv = 36000; in.session = 1; in.xm = &xm;
        in.cable_mv = 50000; in.cable_ma = 5000; in.cable_observed = true;
        caps.valid = true; caps.spec_rev = 2; caps.active_cc = 1; caps.num_pdos = 7; caps.raw_header = 0x7181;
        const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
        for (unsigned n = 0; n < 5; ++n)
            caps.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | 325);
        caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (50u << 8) | 64);
        caps.pdos[6] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 64);
    }
    void tick(ct::Runner& r, unsigned ms) {
        for (unsigned n = 0; n < ms; n += step_ms) {
            in.now += step_ms;
            if (base_end_at && in.now >= base_end_at) {
                base_end_at = 0;
                if (epr_refuse) { in.pd.state = pd::SinkState::Failed; in.pd.result = pd::SinkResult::EprFailed; in.pd.epr_fail = epr_refuse_code; }
                else {
                    spr_caps = caps; caps = epr_caps; in.pd.epr_mode = true; in.pd.held = false;
                    in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.mv = 5000;
                }
            }
            if (ufcs_end_at && in.now >= ufcs_end_at) { ufcs_end_at = 0; in.fc_state = fc::State::Failed; in.fc_fail = ufcs_ends[size_t(ufcs_n) - 1]; }
            journal_step();
            if (real) real_tick();
            in.lines_free = lines_free_now();
            in.fc_exiting = accp_exit_ms && fc_released && in.now - fc_released_at < accp_exit_ms;
            if (ufcs_ask_ms && fc_released) {
                const bool asks = in.now - fc_released_at < ufcs_ask_ms;
                in.fc_exiting = asks; in.fc_state = asks ? k2::fc::State::Active : k2::fc::State::Idle;
                if (!asks) { ufcs_ask_ms = 0; ufcs_over_at = in.now; if (ufcs_cut_ms >= 0) restart_at = in.now + uint32_t(ufcs_cut_ms); }
            }
            in.pd.xiaomi_svid = xiaomi_svid && in.now >= svid_back_at; in.pd.xiaomi_authed = in.pd.xiaomi_svid && auth_at && in.now >= auth_at;
            if (in.pd.xiaomi_authed && !xm.n_pre && caps.valid) {   // the sink keeps the list in force when the chain finished
                xm.n_pre = uint8_t(std::min<size_t>(caps.num_pdos, xm.pre.size()));
                for (size_t n = 0; n < xm.n_pre; ++n) xm.pre[n] = caps.pdos[n].raw;
                xm.finish = xm_finish;
            }
            if (!in.pd.xiaomi_authed) { xm.n_pre = 0; xm.finish = 0; }   // a Hard Reset cleared the chain: the next finish records again
            if (auth_caps_on && in.pd.xiaomi_authed && in.now >= auth_at + auth_caps_delay_ms) { auth_caps_on = false; caps = auth_caps; xm_reannounce = true; }
            xm.authed = in.pd.xiaomi_authed; xm.authed_at = xm.authed ? auth_at : 0; xm.reannounced = xm.authed && xm_reannounce;
            xm.last_step = xm_last_step; xm.opener_sent = xiaomi_svid;
            if (collapse_t0 && in.now > collapse_t0) {   // pattern pps-off-at-no-load: the output falls, the port then restarts
                const uint32_t t = in.now - collapse_t0;
                in.ibus_ma = collapse_ma;
                if (t == 100) in.vbus_mv = 3500;
                else if (t == 200) in.vbus_mv = 1800;
                else if (t == 300) { in.vbus_mv = 1800; ++in.session; in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.mv = 5000; }
                else if (t == 2500) {   // the port restarts by itself: 5 V, a contract at PDO 1
                    collapse_t0 = 0; in.ibus_ma = 0; in.vbus_mv = 5000;
                    in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.pos = 1; in.pd.mv = 5000;
                }
            }
            if (!rd_on && !never_dark) in.vbus_mv = in.now - rd_off_at < dark_ms ? 2500 : 0;
            if (rd_on && !back_done && rd_on_at && !never_dark) {
                if (no_vbus_after_rd) in.vbus_mv = 0;
                else if (in.now - rd_on_at >= (keep_vbus ? hold_ms : back_ms)) {
                    back_done = true; keep_vbus = false; in.vbus_mv = attach_mode == ct::Mode::Legacy ? vbus_after_handover : 5000;
                    ++in.session; if (!silent_after_rd && saved.valid) { caps = saved; caps.valid = true; caps.active_cc = 1; }
                    if (first_list.valid && attach_mode == ct::Mode::Pd && !silent_after_rd) { caps = first_list; caps.active_cc = 1; }
                    if (caps.valid) ++in.caps_rx;
                    if (grow_after_ms && attach_mode == ct::Mode::Pd && saved.valid) grow_at = in.now + grow_after_ms;
                    if (attach_mode == ct::Mode::Pd) {
                        if (!silent_after_rd && saved.valid && !no_contract) {
                            if (contract_delay_ms) { contract_at = in.now + contract_delay_ms; in.pd.state = pd::SinkState::Idle; }
                            else {
                                in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.mv = 5000; in.pd.pos = 1; in.pd.held = false;
                                if (attach_wrong_mv) in.vbus_mv = attach_wrong_mv;
                                if (wrong_decay_rel) wrong_decay_at = in.now + wrong_decay_rel;
                            }
                        }
                    } else {
                        ++handovers; handed = true; handed_at = in.now; in.pd_quiet_ms = saved.valid && !silent_after_rd ? 0 : 1000000;
                        if (attach_flood_ms) { chatter_from = in.now; chatter_until = in.now + attach_flood_ms; }
                    }
                } else if (!keep_vbus) in.vbus_mv = 0;
            }
            if (handed && give_up_ms) {
                const uint32_t t = in.now - handed_at, ph = t % 5000;
                if (t >= give_up_ms) { in.vbus_mv = 5100; in.pd_quiet_ms = std::min<uint32_t>(in.pd_quiet_ms + 100, 1000000); }
                else if (ph < 4000) { in.vbus_mv = 5100; in.pd_quiet_ms = 0; }
                else if (ph < 4200) { in.vbus_mv = 3500; in.pd_quiet_ms = ph - 4000; }
                else { in.vbus_mv = 5100; in.pd_quiet_ms = ph - 4000; }
            } else if (handed) {
                if (stays_pd || (in.now >= chatter_from && in.now < chatter_until && !(restart_at && in.now >= restart_at))) in.pd_quiet_ms = 0;   // none while the output is cut
                else in.pd_quiet_ms = std::min<uint32_t>(in.pd_quiet_ms + 100, 1000000);
            }
            if (grow_at && in.now >= grow_at) { grow_at = 0; caps = grown; caps.valid = true; caps.active_cc = 1; }
            if (ask_answer_at && in.now >= ask_answer_at) {
                ask_answer_at = 0;
                if (ask_mode == 4) source_hard_reset();
                else { caps = gated_list; caps.active_cc = 1; ++in.caps_rx; in.pd.state = pd::SinkState::Requesting; in.pd.result = pd::SinkResult::None; ask_ready_at = in.now + ask_req_ms; }
            }
            if (ask_ready_at && in.now >= ask_ready_at) { ask_ready_at = 0; in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.pos = 1; in.pd.mv = 5000; }
            if (handed && silent_off_ms && in.now - handed_at >= silent_off_ms) {
                if (silent_off_seen != handed_at) { silent_off_seen = handed_at; ++in.session; }
                in.vbus_mv = 0; in.pd_quiet_ms = 1000000;
            }
            if (contract_at && in.now >= contract_at) { contract_at = 0; in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; in.pd.mv = 5000; in.pd.pos = 1; in.pd.held = false; }
            if (wrong_decay_at && in.now >= wrong_decay_at) { wrong_decay_at = 0; in.vbus_mv = wrong_decay_mv; }
            if (rp_drop_rel && rd_on && back_done && !rp_dropped && !rp_done && in.now - rd_on_at >= rp_drop_rel) {
                rp_dropped = true; caps.valid = false; caps.active_cc = 0; in.vbus_mv = 0;
                in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.mv = 5000;
            }
            if (rp_back_rel && rp_dropped && !rp_done && in.now - rd_on_at >= rp_back_rel) {
                rp_dropped = false; rp_done = true; if (saved.valid) { caps = saved; caps.valid = true; caps.active_cc = 1; }
                in.vbus_mv = 5000; in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok;
                in.pd.mv = 5000; in.pd.pos = 1; in.pd.held = false; ++in.session;
            }
            if (restart_at && in.now >= restart_at) {   // the source's own output cut, then its announcement to the PD-silent sink
                if (in.now < restart_at + restart_dark_ms) in.vbus_mv = 100;
                else {
                    restart_at = 0; restart_back_at = port_back_at = in.now; in.vbus_mv = 5000;
                    chatter_from = in.now + restart_caps_ms; chatter_until = chatter_from + restart_chatter_ms;
                }
            }
            if (low_now) in.vbus_mv = 4200;
            // The port's cut (pattern usb-a-no-load-auto-off): see cut_on_requests / cut_period_ms.
            if (cut_period_ms && !cut_next_at) cut_next_at = cut_first_ms;
            const bool due = (cut_start_at && in.now >= cut_start_at) || (cut_next_at && in.now >= cut_next_at);
            if (due) {
                if (cut_start_at && in.now >= cut_start_at) cut_start_at = 0;
                if (cut_next_at && in.now >= cut_next_at) cut_next_at += cut_period_ms;
                if (!cut_on && in.vbus_mv >= 1000 && (in.vbus_mv <= 5500 || cut_raised)) {   // a raised output is never cut (unless a test says so)
                    cut_on = true; cut_end_at = in.now + cut_len_ms; if (!cut_fall_mv) ++in.session; ++cuts_seen; cut_onsets.push_back(in.now);   // with a fall sample the session follows it
                    if (in.fc_state != fc::State::Idle) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoHandshake; }   // the engine's session died with the output
                    silent_end_at = 0;
                }
            }
            if (nr_hold) { nr_hold = false; in.fc_held = model_held && keep_on; }   // a kept QC3+ "no response" holds the lines (fc_keep came after the request)
            if (no_change_end_at && in.now >= no_change_end_at) {
                no_change_end_at = 0;
                if (in.fc_state == fc::State::Negotiating) {
                    in.fc_state = fc::State::Failed; in.fc_fail = floor_end ? fc::Fail::SetIgnored : no_change_fail;
                    in.vbus_mv = hole_end ? in.vbus_mv : floor_end ? scp_floor_mv : 5000;
                    in.fc_held = (model_held || floor_end) && keep_on;
                    floor_end = hole_end = false;
                }
            }
            if (silent_end_at && in.now >= silent_end_at) {
                silent_end_at = 0;
                if (in.fc_state == fc::State::Negotiating) { in.fc_state = fc::State::Failed; in.fc_fail = fc::Fail::NoAnswer; in.fc_tries = uint8_t(fc::kVoocTries); in.vbus_mv = 5000; }
            }
            if (cut_on) {
                // cut_fall_mv: the first sample of the fall lands part-way down (CUKTECH USB-A, 4.65 V), before the dark level
                const bool fall = cut_fall_mv && !cut_onsets.empty() && in.now == cut_onsets.back();
                if (cut_fall_mv && !cut_onsets.empty() && in.now == cut_onsets.back() + step_ms) ++in.session;
                if (in.now < cut_end_at) in.vbus_mv = fall ? cut_fall_mv : cut_dark_mv;
                else {
                    cut_on = false; in.vbus_mv = 5100; cut_tail_at = in.now + cut_tail_ms; port_back_at = in.now;
                    if (cut_chatter_ms) { chatter_from = in.now + restart_caps_ms; chatter_until = chatter_from + cut_chatter_ms; }
                    if (cut_fail != fc::Fail::NoHandshake && in.fc_state != fc::State::Idle) { in.fc_state = fc::State::Failed; in.fc_fail = cut_fail; }   // its own timeout, after the comeback
                }
            }
            if (cut_tail_at && in.now >= cut_tail_at) { cut_tail_at = 0; ++in.session; }
            if (latch_at && in.now >= latch_at) { latch_at = 0; latched = true; latched_at = in.now; ++in.session; }
            if (latched && recover_after_ms && in.now - latched_at >= recover_after_ms) {
                latched = false; latch_mv = 0; recover_after_ms = 0; in.vbus_mv = 5000; ++in.session; ++in.pd.source_hard_resets;
                caps.valid = false; caps_back_at = in.now + caps_after_ms;
            }
            if (caps_back_at && in.now >= caps_back_at) {
                caps_back_at = 0; caps.valid = true; in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok;
                in.pd.mv = 5000; in.pd.pos = 1; in.pd.held = false;
            }
            if (reset_at && in.now >= reset_at) { reset_at = 0; source_hard_reset(); }
            if (exit_list_at && in.now >= exit_list_at) { exit_list_at = 0; caps = spr_caps; exit_rdy_at = in.now + exit_rdy_ms; in.pd.state = pd::SinkState::Requesting; }
            if (exit_rdy_at && in.now >= exit_rdy_at) { exit_rdy_at = 0; if (in.pd.state == pd::SinkState::Requesting && !in.pd.held) { in.pd.state = pd::SinkState::Ready; in.pd.ps_rdy_at = in.now; in.pd.pos = 1; } }
            if (entry_end_at && in.now >= entry_end_at) {   // the sink goes Idle, the 5 V contract stands
                entry_end_at = 0; in.pd.state = pd::SinkState::Idle; in.pd.held = false;
                in.pd.result = entry_silent ? pd::SinkResult::Timeout : pd::SinkResult::EprFailed; in.pd.epr_fail = entry_silent ? 0 : 4;
            }
            if (hr_full_at && in.now >= hr_full_at) { hr_full_at = 0; caps = hr_full; }
            if (dip_until) { if (in.now < dip_until) in.vbus_mv = 3000; else { dip_until = 0; in.vbus_mv = 5000; } }
            if (latched) { in.vbus_mv = 0; caps.valid = false; in.pd.state = pd::SinkState::Idle; in.pd.held = false; in.pd.mv = 5000; }
            if (low_until) { if (in.now < low_until) in.vbus_mv = gone ? 0 : 4450; else { low_until = 0; in.vbus_mv = 5000; if (late_session_ms) late_session_at = in.now + late_session_ms; } }
            if (late_session_at && in.now >= late_session_at) { late_session_at = 0; ++in.session; }
            // As the driver reads it (state != Running): a probe not started yet reads as done.
            in.probe_done = probing ? probe_mode == 1 && in.now - probe_at >= probe_answer_ms : true;
            if (in.pd.epr_info == pd::EprInfo::Pending && in.now >= info_at) {
                in.pd.epr_info = info_mode == 1 ? pd::EprInfo::Got : info_mode == 2 ? pd::EprInfo::Refused : pd::EprInfo::Timeout;
                if (info_mode == 1) info_shown = info_list;
            }
            in.epr_info = &info_shown;
            if (slew_t0) {
                const uint32_t t = in.now - slew_t0;
                if (t >= pd_slew_ms) { in.vbus_mv = slew_to; slew_t0 = 0; }
                else in.vbus_mv = slew_from + int(int64_t(slew_to - slew_from) * int(t) / int(pd_slew_ms));
            }
            if (out_on) {   // the scripted output of out_script_mv's Request
                const uint32_t t = in.now - out_t0;
                int v = out_script.back().second;
                for (size_t k = 1; k < out_script.size(); ++k)
                    if (t < out_script[k].first) {
                        const auto a = out_script[k - 1], b = out_script[k];
                        v = a.second + int(int64_t(b.second - a.second) * int(t - a.first) / int(b.first - a.first));
                        break;
                    }
                in.vbus_mv = v;
            }
            if (ka_period_ms && ka_at && in.now >= ka_at && in.pd.state == pd::SinkState::Ready) {   // the sink's keep-alive Request
                ka_at = 0; in.pd.state = pd::SinkState::Requesting; in.pd.result = pd::SinkResult::None;
                ka_end = in.now + ka_windows[ka_i++ % ka_windows.size()];
            }
            if (ka_end && in.now >= ka_end) {   // PS_RDY
                ka_end = 0; in.pd.state = pd::SinkState::Ready; in.pd.result = pd::SinkResult::Ok; ka_at = in.now + ka_period_ms;
            }
            // noise_mv: the SAMPLE swings +-noise_mv around the level (burst-mode ripple); the level itself is untouched. noise_flip
            // flips the swing's phase with every PD request, so two levels read by one sample each sit on opposite sides.
            const int before = in.vbus_mv;
            int bump = 0;
            if (noise_mv && before > 1000) bump = (((in.now / 100) % 2) != 0) != (noise_flip && (pd_requests & 1)) ? noise_mv : -noise_mv;
            in.vbus_mv += bump;
            ceil_tick();
            r.poll(in, caps);
            if (bump && in.vbus_mv == before + bump) in.vbus_mv = before;
            min_vbus = std::min(min_vbus, in.vbus_mv);
        }
    }
};
// Ticks until the predicate holds (100 ms steps, bounded); false when it never does.
template <class Pred>
static bool run_until(Fake& f, ct::Runner& r, Pred pred, unsigned max_ms = 30000) {
    for (unsigned n = 0; n < max_ms && !pred(); n += 100) f.tick(r, 100);
    return pred();
}
static void read_only(const ct::Runner& r, const Fake& f) {
    const auto revision = r.revision(), run_id = r.run_id();
    const auto state = r.state(); const auto index = r.index();
    const auto requests = f.pd_requests + f.fc_requests, releases = f.releases;
    const auto records = f.records.size();
    const auto snap = remote::charger_test_snapshot(r);
    CHECK_EQ(snap.steps.data() == r.steps().data(), true);
    std::array<uint8_t, remote::kMaxRspPayload> a{}, b{};
    for (size_t n = 0; n < r.steps().size(); ++n) {
        const auto len = remote::encode_charger_test(a, snap, n, true, 2);
        CHECK_EQ(len, remote::encode_charger_test(b, remote::charger_test_snapshot(r), n, true, 2));
        CHECK_EQ(a == b, true);
    }
    CHECK_EQ(r.state(), state); CHECK_EQ(r.index(), index);
    CHECK_EQ(r.revision(), revision); CHECK_EQ(r.run_id(), run_id);
    CHECK_EQ(f.pd_requests + f.fc_requests, requests); CHECK_EQ(f.releases, releases);
    CHECK_EQ(f.records.size(), records);
}
static void test_plan_and_run() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::None);
    read_only(r, f);
    unsigned fixed = 0, pps = 0, skips = 0;
    for (const auto& s : r.steps()) {
        if (ct::is_mi_chain(s)) { CHECK_EQ(s.algorithm, A::Pd3Fixed); continue; }
        fixed += s.algorithm == A::Pd3Fixed;
        skips += s.verdict == ct::Verdict::Skip;
        if (s.algorithm == A::Pps) {
            // The full-current row of each APDO asks its advertised 3.2 A.
            ++pps; CHECK_EQ(s.ma, std::min<unsigned>(3200, f.in.cable_ma));
            CHECK_EQ(s.mv >= 5000 && s.mv <= (s.pos == 6 ? 11000 : 21000), true);
        }
    }
    CHECK_EQ(fixed, 5); CHECK_EQ(pps, 10); CHECK_EQ(skips, 3); CHECK_EQ(r.steps().size(), 58);   // 38 legacy rows (Class B included) and the vendor rows, the PD rows + the Xiaomi chain row (the 6 A hunt rows retired 2026-11-18; no step-walk rows: Deep only)
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    read_only(r, f);
    // Every 5 V row of a legacy unit asks the engine (the attach's own 5 V proves nothing): QC3 / QC3+ ramps retarget four times each.
    // 15 = 17 - the 2 extra full-current rows (every row asks the maximum now); 17 = 19 - the 2 hunt rows: this source advertises its APDOs at 3.2 A, so no 6 A Request goes out (decision 2026-11-07).
    CHECK_EQ(f.pd_requests, 15); CHECK_EQ(f.fc_requests, 39); CHECK_EQ(f.retargets, 24);   // + the four Class B rows (QC2B 20 V, QC3B 20/12/5 V); retargets: QC2 9/12/20 V, QC3 x4, QC3B 12/5 V (its 20 V row joins back after the QC3+ rows rode the QC3 session), QC3+ x4, UFCS 9/11/5/12/20 V, AFC 12 V, FCP 9/12 V, SCP 10/4.5/5 V (the rows share one session)
    // Seven vendor units share ONE PD-silent attach (a session boundary only where the session mode changes), then the Pd unit
    // (detach, Pd attach), then the standard protocols (QC2, QC3, QC3+, UFCS) in a second PD-silent attach; the run ends detached
    // and the Rd stays off (the run is released by its owner).
    CHECK_EQ(std::string(f.seq.begin(), f.seq.end()) == "DLhDPDLhD", true);
    CHECK_EQ(f.in.vbus_mv, f.end_vbus());
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Skip, true);
}
// The driver's own PDO 1 answer is no hold (hardware 2026-11-11): a release that lands on it is a release. Before the mark,
// a held=True 5 V contract nobody owned kept every row's release window open until its timeout.
static void test_an_auto_hold_counts_as_released() {
    // Unfixed, every PD release waited out its 8 s window ("release check not answering"), then carried on: same verdicts, a
    // much longer run. So the proof is the run time, against the same run with a plain release.
    auto run_ms = [](bool auto_hold) {
        Fake f; ct::Runner r(f);
        f.release_auto_hold = auto_hold;
        CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        for (unsigned n = 0; n < 2000 && r.state() != ct::State::Done; n++) f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Skip, true);
        return f.in.now - t0;
    };
    const uint32_t plain = run_ms(false), with_auto = run_ms(true);
    CHECK_EQ(with_auto <= plain + 1000, true);
}
// The Runner never drains the journal: an above-5 V request that would start a contract waits in the Baseline (the contract at 5 V,
// polled again) until the journal has written the plan, and the wait is reported once when the request goes.
static void test_an_above_5v_request_waits_for_the_journal_without_blocking() {
    Fake f; ct::Runner r(f);
    ct::Options o{.selected = ct::bit(A::Pd3Fixed)}; o.units.add(ct::Unit::Pd);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.journal_blocked = true;
    f.tick(r, 20000);
    // The 5 V row may run; nothing above 5 V is asked, the run is parked in the Baseline and the clock of its wait runs.
    CHECK_EQ(f.pd_requests <= 1, true);
    CHECK_EQ(r.state() == ct::State::Baseline || r.state() == ct::State::Holding || r.state() == ct::State::Requesting, true);
    CHECK_EQ(f.waited.empty(), true);                 // not reported while it still waits
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Running, false);
    CHECK_EQ(f.in.vbus_mv <= 5000, true);
    f.journal_blocked = false;                        // the last file went to flash
    f.tick(r, 5000);
    CHECK_EQ(f.waited.size() >= 1, true);             // the park was reported, with how long it lasted
    CHECK_EQ(f.waited[0] >= 10000, true);             // parked since the first 5 V row (the Baseline's own settling takes a few seconds)
    CHECK_EQ(f.pd_requests >= 2, true);               // and the run went on
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
}
// quiet() = a row is in flight (Requesting / Holding): the page paints and journals nothing heavy then. The gaps (Baseline,
// Releasing, the unit attach / detach states, the end of the run) are not quiet, and upcoming() names the row that comes next.
static void test_quiet_is_exactly_the_row_in_flight() {
    Fake f; ct::Runner r(f); f.rn = &r;
    CHECK_EQ(r.quiet(), false);                       // idle
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    CHECK_EQ(r.quiet(), false);                       // Baseline: the first row has not begun
    CHECK_EQ(r.upcoming() < r.steps().size(), true);
    CHECK_EQ(r.steps()[r.upcoming()].verdict, ct::Verdict::Pending);
    unsigned quiet_ticks = 0, releasing = 0, baseline = 0;
    for (unsigned n = 0; n < 4000 && r.state() != ct::State::Done; ++n) {
        f.tick(r, 100);
        const auto st = r.state();
        CHECK_EQ(r.quiet(), st == ct::State::Requesting || st == ct::State::Holding);
        quiet_ticks += r.quiet(); releasing += st == ct::State::Releasing; baseline += st == ct::State::Baseline;
    }
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(quiet_ticks > 0, true); CHECK_EQ(releasing > 0, true); CHECK_EQ(baseline > 0, true);
    CHECK_EQ(r.quiet(), false);                       // a finished run is not in flight
    CHECK_EQ(r.upcoming(), SIZE_MAX);                 // nothing left to run
    // Every verdict is decided while its row is in flight: that is exactly the moment the page must not write flash.
    CHECK_EQ(f.record_quiet.size(), f.records.size());
    unsigned in_flight = 0;
    for (const bool q : f.record_quiet) in_flight += q;
    CHECK_EQ(in_flight > 0, true);
}
// paint_blocked(): nothing may paint = a row is in flight AND the engine is inside a window only the main loop serves. A row in
// flight outside such a window (a hook-served UFCS exchange, a settle, a PD transition) may paint a bounded amount; the gaps and
// the end of the run are free whatever the engine says; an idle runner is never blocked.
static void test_paint_blocked_needs_flight_and_an_engine_window() {
    Fake f; ct::Runner r(f); f.rn = &r;
    CHECK_EQ(r.paint_blocked(true), false);           // idle
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    unsigned blocked = 0, flight = 0, gap_ticks = 0;
    for (unsigned n = 0; n < 4000 && r.state() != ct::State::Done; ++n) {
        f.tick(r, 100);
        CHECK_EQ(r.paint_blocked(false), false);      // no engine window: never blocked, in flight or not
        const bool q = r.quiet();
        CHECK_EQ(r.paint_blocked(true), q);           // an engine window blocks exactly while the row is in flight
        blocked += r.paint_blocked(true); flight += q; gap_ticks += !q;
    }
    CHECK_EQ(blocked, flight);
    CHECK_EQ(flight > 0, true); CHECK_EQ(gap_ticks > 0, true);
    CHECK_EQ(r.paint_blocked(true), false);           // a finished run
}
// The Xiaomi unit's rows of a plan, in plan order: the chain row (pos 0) and the mode rows the chain row put behind it.
static std::vector<ct::Step> mi_rows(const ct::Runner& r) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps()) if (s.hunt) out.push_back(s);
    return out;
}
static std::vector<ct::Step> mi_mode_rows(const ct::Runner& r) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps()) if (ct::is_mi_mode(s)) out.push_back(s);
    return out;
}
static const ct::Step* mi_chain_row(const ct::Runner& r) {
    for (const auto& s : r.steps()) if (ct::is_mi_chain(s)) return &s;
    return nullptr;
}
// A CUKTECH-like list (hardware 2026-11-06, before the Xiaomi auth chain): 5/9/12/15 V 3 A, 20 V 5 A, PPS 5-11 V 5 A, PPS 5-20 V 5 A.
// `apdo_ma` = the PPS APDOs' advertised current: 5000 before the unlock, 6000 after it (the source re-announces them at 6 A). A 6 A
// hunt row only goes out against a list that advertises 6 A, so a test about the Request itself (Reject, Hard Reset, pass) uses 6000.
static pd::SourceCaps cuktech_caps(unsigned apdo_ma = 5000) {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 7; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | (n == 4 ? 500 : 300));
    c.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (50u << 8) | (apdo_ma / 50));
    c.pdos[6] = pd::decode_pdo(0xc0000000 | (200u << 17) | (50u << 8) | (apdo_ma / 50));
    return c;
}
// Every SPR plan ends its Pd unit with one Xiaomi chain row: nothing requested, no 6 A row, no fixed hunt rows (2026-11-18).
static void test_mi_chain_row_is_planned_once_last_of_the_pd_unit() {
    Fake f; f.caps = cuktech_caps(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto m = mi_rows(r);
    CHECK_EQ(m.size(), 1u);
    if (m.size() == 1) {
        CHECK_EQ(ct::is_mi_chain(m[0]), true); CHECK_EQ(m[0].verdict, ct::Verdict::Pending);
        CHECK_EQ(m[0].mv, 0); CHECK_EQ(m[0].ma, 0); CHECK_EQ(m[0].pdo, 0u);
    }
    size_t last_pd = 0, chain = SIZE_MAX;
    const auto st = r.steps();
    for (size_t i = 0; i < st.size(); ++i) {
        if (ct::unit_of(st[i]) == ct::Unit::Pd) last_pd = i;
        if (ct::is_mi_chain(st[i])) chain = i;
        CHECK_EQ(st[i].ma <= 5000, true);   // no over-ask is planned anywhere
    }
    CHECK_EQ(chain, last_pd);
    // The fixed rows alone still carry it; a plan without PD rows does not.
    Fake g; g.caps = cuktech_caps(); ct::Runner rg(g);
    CHECK_EQ(rg.start(g.caps, {.selected = ct::bit(A::Pd3Fixed)}, g.in, true), ct::Reason::None);
    CHECK_EQ(mi_rows(rg).size(), 1u);
    Fake q; q.caps = cuktech_caps(); ct::Runner rq(q);
    rq.start(q.caps, {.selected = ct::bit(A::Qc2)}, q.in, true);
    CHECK_EQ(mi_rows(rq).size(), 0u);
}
// The preview counts the chain row as a test only on a source that lists SVID 0x2717 (the modes are found at run time).
static void test_preview_counts_the_chain_row_with_the_svid() {
    Fake f; f.caps = cuktech_caps(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto pv = ct::Runner::preview(f.caps, kPd, f.in);
    CHECK_EQ(pv.total, r.steps().size());
    Fake x; x.caps = cuktech_caps(); x.in.pd.xiaomi_svid = true;
    const auto pvx = ct::Runner::preview(x.caps, kPd, x.in);
    CHECK_EQ(pvx.total, pv.total);
    CHECK_EQ(pvx.runnable, pv.runnable + 1);
    CHECK_EQ(pvx.skipped + 1, pv.skipped);
}
// Review's "M skip" follows Results' rule (QA 2026-12-24): a kind the charger never offered is no skip, nor is an offer a Light run only
// lists. What the preview cannot know is a unit that will not answer and what the Xiaomi chain finds.
static void test_preview_counts_skips_as_results_does() {
    Fake f; f.caps.num_pdos = 4; f.caps.epr = false;   // 5 / 9 / 20 V and an SPR AVS: no PPS, no EPR, no EPR AVS
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x00064145, 0xE004B145};
    for (unsigned i = 0; i < 4; ++i) f.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    for (const ct::Level level : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        const auto o = ct::with_level({.selected = kPd.selected | ct::bit(A::Epr) | ct::bit(A::SprAvs) | ct::bit(A::EprAvs)}, level);
        const auto pv = ct::Runner::preview(f.caps, o, f.in);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        unsigned skips = 0, none = 0, chain = 0;
        for (const auto& s : r.steps()) { skips += ct::counts_as_skip(s); none += ct::never_offered(s); chain += ct::is_mi_chain(s); }
        CHECK_EQ(none, 3u);
        CHECK_EQ(skips, 0u);
        CHECK_EQ(chain, 1u);   // no SVID 0x2717: its turn ends in a skip on Results too
        CHECK_EQ(unsigned(pv.skipped), 1u);
        CHECK_EQ(unsigned(pv.runnable) + pv.skipped + none <= unsigned(pv.total), true);
    }
}
// The Tests step's counter: the tests a run would make at the chosen depth, from the real list or, before any charger has answered,
// the nominal one. PD was a flat "2" (the two unit entries) at every depth.
static void test_planned_tests_scale_with_depth() {
    constexpr uint32_t kPdAll = ct::kPdFixedAlgorithms | ct::kPpsAlgorithms;
    Fake f; f.caps = cuktech_caps();
    const pd::SourceCaps none;   // no list yet
    const pd::SourceCaps* lists[] = {&f.caps, &none};
    for (const pd::SourceCaps* c : lists) {
        unsigned pd_n[3], all_n[3];
        const ct::Level lv[3] = {ct::Level::Light, ct::Level::Medium, ct::Level::Deep};
        for (int n = 0; n < 3; ++n) {
            pd_n[n] = ct::planned_tests(*c, ct::with_level({.selected = kPdAll}, lv[n]), f.in);
            all_n[n] = ct::planned_tests(*c, ct::with_level({}, lv[n]), f.in);
        }
        CHECK_EQ(pd_n[0] < pd_n[1] && pd_n[1] == pd_n[2], true);   // Deep adds no PD rows: the PPS / AVS sweeps are PD Spec's
        CHECK_EQ(pd_n[1] > 2, true);
        CHECK_EQ(pd_n[0] >= 1, true);
        CHECK_EQ(all_n[0] < all_n[1] && all_n[1] < all_n[2], true);
        CHECK_EQ(all_n[1] > pd_n[1], true);
    }
    // A real list is counted as the Review counts it: the rows that run.
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        const auto o = ct::with_level({.selected = kPdAll}, l);
        const auto pv = ct::Runner::preview(f.caps, o, f.in);
        CHECK_EQ(ct::planned_tests(f.caps, o, f.in), unsigned(pv.runnable));
    }
    // No list: the nominal one, which is a typical SPR charger's.
    const auto o = ct::with_level({.selected = kPdAll}, ct::Level::Medium);
    CHECK_EQ(ct::planned_tests(none, o, f.in), ct::planned_tests(ct::nominal_caps(), o, f.in));
}
// The widest real list (7 SPR + 4 EPR slots, 50 V 5 A cable, Deep, every test): the UI keeps the count in a byte, so it must fit.
static void test_planned_tests_of_the_widest_list_fit_a_byte() {
    pd::SourceCaps c; c.valid = true; c.epr = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = unsigned(pd::kMaxPdos); c.raw_header = 0x2181;
    const unsigned fixed_mv[] = {5000, 9000, 12000, 15000, 20000, 28000, 36000, 48000};
    const unsigned slot[] = {0, 1, 2, 3, 4, 7, 8, 9};   // 5/9/12/15/20 V, then the EPR fixed levels at positions 8..10
    for (int i = 0; i < 5; ++i) c.pdos[std::size_t(i)] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 500);
    c.pdos[5] = pd::decode_pdo(0xc0000000 | (210u << 17) | (33u << 8) | 60);               // PPS 3.3-21 V
    c.pdos[6] = pd::decode_pdo(0xc0000000 | (1u << 28) | (200u << 17) | (90u << 8) | 100);   // SPR AVS 9-20 V
    for (int i = 5; i < 8; ++i) c.pdos[std::size_t(slot[i])] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 500);
    c.pdos[10] = pd::decode_pdo(0xc0000000 | (1u << 28) | (480u << 17) | (150u << 8) | 240);   // EPR AVS 15-48 V
    Fake f; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    unsigned prev = 0;
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        const unsigned n = ct::planned_tests(c, ct::with_level({}, l), f.in);
        CHECK_EQ(n > prev, true);
        CHECK_EQ(n <= 255, true);
        prev = n;
    }
}
// The PPS row at the APDO's top voltage: like every plan row it asks the APDO's whole advertised current (clamped to the
// cable). A non-hunt row: it asks what the APDO offers, not the OEM 6 A.
static std::vector<ct::Step> full_rows(const ct::Runner& r) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps())
        if (s.algorithm == A::Pps && !s.hunt && s.mv == pd::decode_pdo(s.pdo).max_mv && s.verdict != ct::Verdict::Skip) out.push_back(s);
    return out;
}
// One PPS APDO: min_mv..max_mv at ma, behind a 5 V 3 A fixed PDO.
static pd::SourceCaps pps_caps(unsigned max_mv, unsigned ma) {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 2; c.raw_header = 0x2181;
    c.pdos[0] = pd::decode_pdo(((5000 / 50) << 10) | 300);
    c.pdos[1] = pd::decode_pdo(0xc0000000 | ((max_mv / 100) << 17) | (50u << 8) | (ma / 50));
    return c;
}
// Every PD plan row asks the offer's maximum, clamped by the cable (user 2026-12-18). A source that Rejects or resets at the
// maximum gets the row once more at 1 A, and the row says so.
static void test_every_pd_row_asks_the_offers_maximum() {
    for (const unsigned cable : {3000u, 5000u}) {
        Fake f; f.caps = cuktech_caps(); f.in.cable_mv = 20000; f.in.cable_ma = cable; f.in.cable_observed = cable > 3000;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        size_t rows = 0;
        for (const auto& s : r.steps()) {
            if (s.group != ct::Group::Pd || s.hunt || s.verdict == ct::Verdict::Skip || !s.pos) continue;
            const auto p = pd::decode_pdo(s.pdo);
            CHECK_EQ(s.ma, std::min<unsigned>(pd::current_limit_ma(p, s.mv), cable) / 50 * 50);
            ++rows;
        }
        CHECK_EQ(rows > 8, true);
    }
}
static std::vector<pd::Choice> asks_at(const Fake& f, unsigned mv) {
    std::vector<pd::Choice> out;
    for (const auto& c : f.choices) if (c.pos && c.mv == mv) out.push_back(c);
    return out;
}
static const ct::Step* row_at(const ct::Runner& r, A alg, unsigned mv) {
    for (const auto& s : r.steps()) if (s.algorithm == alg && s.mv == mv) return &s;
    return nullptr;
}
static void test_a_rejected_maximum_is_asked_once_more_at_1a() {
    Fake f; f.reject_mv = 9000; f.reject_above_ma = 1000; f.in.cable_ma = 3000; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    const auto asks = asks_at(f, 9000);
    CHECK_EQ(asks.size(), 2);
    if (asks.size() == 2) { CHECK_EQ(asks[0].ma > 1000, true); CHECK_EQ(asks[1].ma, 1000); }
    const auto* s = row_at(r, A::Pd3Fixed, 9000);
    CHECK_EQ(s != nullptr, true);
    if (!s || asks.empty()) return;
    CHECK_EQ(s->verdict, ct::Verdict::Pass);
    CHECK_EQ(s->reason, ct::Reason::MaxRefused);
    CHECK_EQ(s->ma, 1000);
    CHECK_EQ(s->detail, asks[0].ma / 50);
    CHECK_EQ(s->tries, 2);
    CHECK_EQ(result_layout::caution(*s), true);
    char text[32];
    ct::caution_text(*s, text);
    CHECK_EQ(asks[0].ma, 3000);
    CHECK_STR(text, "3A failed, 1A ok");
    CHECK_STR(ct::name(ct::Reason::MaxRefused), "max current failed");
}
static void test_a_maximum_and_1a_both_rejected_fail_the_row() {
    Fake f; f.reject_mv = 9000; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(asks_at(f, 9000).size(), 2);
    const auto* s = row_at(r, A::Pd3Fixed, 9000);
    CHECK_EQ(s != nullptr, true);
    if (!s) return;
    CHECK_EQ(s->verdict, ct::Verdict::Fail);
    CHECK_EQ(s->reason, ct::Reason::Request);
    CHECK_EQ(s->detail, uint8_t(pd::SinkResult::Rejected));
    CHECK_EQ(s->ma, 1000);
}
static void test_a_reset_at_the_maximum_is_retried_at_1a() {
    Fake f; f.hunt_hr = true; f.hr_mv = 9000; f.hr_left = 1; ct::Runner r(f);
    f.hr_pos = 0;
    for (unsigned i = 0; i < f.caps.num_pdos; ++i) if (f.caps.pdos[i].max_mv == 9000) f.hr_pos = int(i) + 1;
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    const auto asks = asks_at(f, 9000);
    CHECK_EQ(asks.size(), 2);
    if (asks.size() == 2) CHECK_EQ(asks[1].ma, 1000);
    const auto* s = row_at(r, A::Pd3Fixed, 9000);
    CHECK_EQ(s != nullptr, true);
    if (!s) return;
    CHECK_EQ(s->verdict, ct::Verdict::Pass);
    CHECK_EQ(s->reason, ct::Reason::MaxRefused);
}
static void test_a_row_at_the_maximum_follows_a_lowered_current() {
    // A shared port re-splits its budget: the APDO drops from 5 A to 2 A. The rows stay (their current follows), none withdrawn.
    Fake f; f.caps = pps_caps(11000, 5000); f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true), ct::Reason::None);
    for (unsigned n = 0; n < 200 && (f.choices.empty() || f.choices.back().ma <= 1000); ++n) f.tick(r, 100);
    f.caps = pps_caps(11000, 2000);
    const size_t before = f.choices.size();
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    for (size_t i = before + 1; i < f.choices.size(); ++i) if (f.choices[i].pos == 2) CHECK_EQ(f.choices[i].ma, 2000);
    for (const auto& s : r.steps()) if (s.algorithm == A::Pps) CHECK_EQ(s.reason == ct::Reason::Withdrawn, false);
}
static void test_pps_full_current_row_with_a_5a_cable() {
    Fake f; f.caps = pps_caps(11000, 5000); f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) { CHECK_EQ(rows[0].pos, 2); CHECK_EQ(rows[0].mv, 11000); CHECK_EQ(rows[0].ma, 5000); }
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    bool asked = false;
    for (const auto& c : f.choices) asked |= c.pos == 2 && c.mv == 11000 && c.ma == 5000 && !c.hunt;
    CHECK_EQ(asked, true);
}
static void test_pps_full_current_row_clamps_to_an_unread_cable() {
    Fake f; f.caps = pps_caps(11000, 5000); ct::Runner r(f);
    f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;   // nothing read: the default cable is 3 A
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) { CHECK_EQ(rows[0].mv, 11000); CHECK_EQ(rows[0].ma, 3000); }
    f.tick(r, 200000);
    bool asked = false;
    for (const auto& c : f.choices) asked |= c.pos == 2 && c.mv == 11000 && c.ma == 3000 && !c.hunt;
    CHECK_EQ(asked, true);
    for (const auto& c : f.choices) CHECK_EQ(c.hunt || c.ma <= 3000, true);   // never above the cable
}
// A PPS APDO above 5 A (Motorola TurboPower: 5-20 V 6.25 A). No cable standard carries more than 5 A, so the full-current row asks
// the advertised current only for a cable the run vouches for above 5 A (a read VDO, or the spoofed identity); every other cable
// leaves the row a neutral CableLimit skip that still names the advertised current.
static std::vector<ct::Step> full_rows_any(const ct::Runner& r) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps()) if (s.algorithm == A::Pps && !s.hunt && s.ma > 5000) out.push_back(s);
    return out;
}
// The skip row of an APDO above 5 A behind a cable not vouched for above 5 A: neutral, kept apart from "every ordinary row passed".
static bool over5_cable_skip(const ct::Step& s) {
    return s.algorithm == A::Pps && !s.hunt && s.ma > 5000 && s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::CableLimit;
}
static void test_pps_over_5a_apdo_with_a_5a_cable_is_a_cable_limit_skip() {
    Fake f; f.caps = pps_caps(20000, 6250); f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows_any(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) {
        CHECK_EQ(rows[0].mv, 20000); CHECK_EQ(rows[0].ma, 6250);
        CHECK_EQ(rows[0].verdict, ct::Verdict::Skip); CHECK_EQ(rows[0].reason, ct::Reason::CableLimit);
    }
    f.tick(r, 200000);
    for (const auto& c : f.choices) CHECK_EQ(c.hunt || c.ma <= 5000, true);   // never above what the cable holds
    CHECK_STR(k2::step_label::range(5000, 20000, 6250).c_str(), "5-20V 6.25A");   // the chip keeps the advertised current
}
static void test_pps_over_5a_apdo_with_an_unread_cable_is_a_cable_limit_skip() {
    Fake f; f.caps = pps_caps(20000, 6250); f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows_any(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) { CHECK_EQ(rows[0].verdict, ct::Verdict::Skip); CHECK_EQ(rows[0].reason, ct::Reason::CableLimit); }
}
static void test_pps_over_5a_apdo_with_a_spoofed_6a_cable_asks_the_advertised_current() {
    Fake f; f.caps = pps_caps(20000, 6250); f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
    f.in.spoof_on = true; f.in.spoof_mv = 20000; f.in.spoof_ma = 6000;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows_any(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) { CHECK_EQ(rows[0].mv, 20000); CHECK_EQ(rows[0].ma, 6250); CHECK_EQ(rows[0].verdict, ct::Verdict::Pending); }
    f.tick(r, 200000);
    bool asked = false;
    for (const auto& c : f.choices) { asked |= c.mv == 20000 && c.ma == 6250 && !c.hunt; CHECK_EQ(c.ma <= 6250, true); }   // never above the APDO
    CHECK_EQ(asked, true);
}
// The Lenovo slim-tip identity opens 20 V 6.75 A on a C135 although its cable VDO says 5 A (ctcable::Facts::fixed_ma): the
// fixed row asks what is offered, up to 6.75 A, in one step. PPS rows and every other identity keep the VDO's 5 A.
static pd::SourceCaps caps_of(std::initializer_list<uint32_t> words);
static constexpr uint32_t kC135Fixed20 = 0x000642A3;   // 20 V 6.75 A, as the charger sent it
static constexpr uint32_t fixed20(unsigned ma) { return (400u << 10) | (ma / 10); }
static Fake lenovo_fake(uint32_t top = kC135Fixed20, const emrec::Record& cable = emrec::builtin_cable(emrec::kLenovoId)) {
    Fake f; f.caps = caps_of({0x0001912C, top, 0xC1A42164});   // 5 V 3 A, the 20 V offer, PPS 3.3-21 V 5 A
    const auto facts = ctcable::facts(cable);
    f.in.spoof_on = true; f.in.spoof_mv = facts.max_mv; f.in.spoof_ma = facts.max_ma; f.in.spoof_fixed_ma = facts.fixed_ma;
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
    return f;
}
static unsigned most_asked(const Fake& f, unsigned pos) {
    unsigned top = 0;
    for (const auto& c : f.choices) if (c.pos == pos) top = std::max<unsigned>(top, c.ma);
    return top;
}
static void test_lenovo_identity_asks_the_offered_6750_on_the_fixed_row() {
    Fake f = lenovo_fake(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    unsigned rows = 0;
    for (const auto& s : r.steps())
        if (s.algorithm == A::Pd3Fixed && s.mv == 20000) { ++rows; CHECK_EQ(s.ma, 6750); CHECK_EQ(int(s.verdict), int(ct::Verdict::Pending)); }
    CHECK_EQ(rows, 1u);   // one step
    f.tick(r, 400000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    CHECK_EQ(most_asked(f, 2), 6750u);
    CHECK_EQ(most_asked(f, 3), 5000u);
    for (const auto& s : r.steps())
        if (s.algorithm == A::Pd3Fixed && s.mv == 20000) { CHECK_EQ(int(s.verdict), int(ct::Verdict::Pass)); CHECK_EQ(s.ma, 6750); }
}
static void test_lenovo_identity_never_asks_above_the_offer_or_6750() {
    for (const auto [offered, asked] : {std::pair{3000u, 3000u}, {5000u, 5000u}, {6000u, 6000u}, {7000u, 6750u}}) {
        Fake f = lenovo_fake(fixed20(offered)); ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 400000);
        CHECK_EQ(most_asked(f, 2), asked);
    }
}
static void test_each_lenovo_identity_asks_its_own_current() {
    struct Row { unsigned id, offered, asked; };
    for (const Row w : {Row{8, 8500, 6750}, {9, 8500, 7000}, {9, 6000, 6000}, {10, 8500, 7000}, {11, 9000, 8500}, {11, 7000, 7000}}) {
        Fake f = lenovo_fake(fixed20(w.offered), emrec::builtin_cable(w.id)); ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 400000);
        CHECK_EQ(most_asked(f, 2), w.asked);
        CHECK_EQ(most_asked(f, 3), 5000u);
    }
}
// 8.5 A is past 160 in the detail byte's 50 mA units, and 8.00 / 8.05 A sit right on kDetailStepWalk / kDetailSweep (PPS only).
static void test_a_refused_8500_says_so() {
    struct Case { unsigned ma; const char* want; };
    for (const Case w : {Case{8500, "8.5A failed, 1A ok"}, {8000, "8A failed, 1A ok"}, {8050, "8.05A failed, 1A ok"}}) {
        Fake f = lenovo_fake(fixed20(w.ma), emrec::builtin_cable(emrec::kLenovo170Id)); f.reject_mv = 20000; f.reject_above_ma = 5000;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
        f.tick(r, 400000);
        const auto asks = asks_at(f, 20000);
        CHECK_EQ(asks.size(), 2u);
        if (asks.size() == 2) { CHECK_EQ(asks[0].ma, w.ma); CHECK_EQ(asks[1].ma, 1000); }
        const auto* s = row_at(r, A::Pd3Fixed, 20000);
        CHECK_EQ(s != nullptr, true);
        if (!s) continue;
        CHECK_EQ(s->verdict, ct::Verdict::Pass);
        CHECK_EQ(s->reason, ct::Reason::MaxRefused);
        char text[32];
        ct::caution_text(*s, text);
        CHECK_STR(text, w.want);
    }
}
static void test_physical_lenovo_cable_asks_fixed_ma() {
    for (const uint16_t fix_ma : {uint16_t(6750), uint16_t(0)}) {
        Fake f; f.caps = caps_of({0x0001912C, kC135Fixed20, 0xC1A42164});
        f.in.spoof_on = false; f.in.cable_observed = true;
        f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_fixed_ma = fix_ma;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 400000);
        CHECK_EQ(most_asked(f, 2), fix_ma ? 6750u : 5000u);
        CHECK_EQ(most_asked(f, 3), 5000u);
    }
}
static void test_lenovo_current_needs_its_identity_on_the_line() {
    // another built-in: no fixed_ma, so 5 A; the Lenovo facts with the spoof off or a real cable read: the usual rules
    for (int mode = 0; mode < 3; ++mode) {
        Fake f = mode == 0 ? lenovo_fake(kC135Fixed20, emrec::builtin_cable(emrec::kOnePlusId)) : lenovo_fake();
        if (mode == 1) f.in.spoof_on = false;
        if (mode == 2) { f.in.cable_observed = true; f.in.cable_ma = 5000; }
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 400000);
        CHECK_EQ(most_asked(f, 2), mode == 1 ? 3000u : 5000u);
    }
}
static void test_lenovo_row_follows_a_lowered_offer() {
    Fake f = lenovo_fake(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.caps.pdos[1] = pd::decode_pdo(fixed20(5000));   // announced anew before the row's Request
    f.tick(r, 400000);
    CHECK_EQ(most_asked(f, 2), 5000u);
}
static void test_lenovo_6750_refused_is_asked_once_more_at_1a() {
    Fake f = lenovo_fake(); f.reject_mv = 20000; f.reject_above_ma = 5000;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    f.tick(r, 400000);
    const auto asks = asks_at(f, 20000);
    CHECK_EQ(asks.size(), 2u);
    if (asks.size() == 2) { CHECK_EQ(asks[0].ma, 6750); CHECK_EQ(asks[1].ma, 1000); }
    const auto* s = row_at(r, A::Pd3Fixed, 20000);
    CHECK_EQ(s != nullptr, true);
    if (!s) return;
    CHECK_EQ(s->verdict, ct::Verdict::Pass);
    CHECK_EQ(s->reason, ct::Reason::MaxRefused);
    char text[32];
    ct::caution_text(*s, text);
    CHECK_STR(text, "6.75A failed, 1A ok");
}
static void test_pps_full_current_row_of_a_2a_apdo() {
    Fake f; f.caps = pps_caps(20000, 2000); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const auto rows = full_rows(r);
    CHECK_EQ(rows.size(), 1);
    if (rows.size() == 1) { CHECK_EQ(rows[0].mv, 20000); CHECK_EQ(rows[0].ma, 2000); }
}
static void test_pps_full_current_row_follows_the_apdos_rows() {
    Fake f; f.caps = cuktech_caps(); f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    // Per APDO: the five targets, each asking the APDO's whole current; no extra row (no 6 A hunt rows: the Xiaomi unit tests
    // what the chain unlocks).
    for (unsigned pos : {6u, 7u}) {
        unsigned rows = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Pps || s.pos != pos) continue;
            ++rows; CHECK_EQ(s.hunt, false); CHECK_EQ(s.ma, 5000);
        }
        CHECK_EQ(rows, 5u);
    }
}
static void test_a_1a_apdo_has_one_row_at_its_top() {
    Fake f; f.caps = pps_caps(11000, 1000); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    CHECK_EQ(full_rows(r).size(), 1);
}
static void test_pps_full_current_row_off_when_pps_is_not_selected() {
    Fake f; f.caps = pps_caps(11000, 5000); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    CHECK_EQ(full_rows(r).size(), 0);
}
// Three PPS APDOs behind a legal list (SPR holds at most seven PDOs): every APDO adds one row, the plan still fits.
static void test_pps_full_current_rows_fit_the_plan_of_a_legal_list() {
    Fake f; f.caps = pps_caps(11000, 5000); f.caps.num_pdos = 7;
    for (unsigned n = 2; n < 7; ++n) f.caps.pdos[n] = pd::decode_pdo(0xc0000000 | ((3000u + 3000u * n) / 100 << 17) | (50u << 8) | 100);
    f.in.cable_mv = 20000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    CHECK_EQ(full_rows(r).size(), 6);
    CHECK_EQ(r.steps().size() <= ct::kMaxSteps, true);
}
// The worst legal list for the PPS rows: 7 PPS APDOs (a source never lists more SPR PDOs) all reaching beyond the voltage cap, so
// each APDO adds its five rows, the cap skip and the full-current row; every algorithm selected, EPR entries behind them. The
// plan keeps every row (a row past kMaxSteps would be dropped silently by Runner::add).
static void test_pps_full_current_rows_never_overflow_the_plan() {
    Fake many; many.in.cap_mv = 15000; many.caps.num_pdos = 11; many.caps.epr = true;
    many.caps.pdos[0] = pd::decode_pdo(((5000 / 50) << 10) | 300);   // PDO1 is always the fixed 5 V
    for (unsigned i = 1; i < 7; ++i)
        many.caps.pdos[i] = pd::decode_pdo(0xc0000000 | ((3000u + 3000u * i) / 100 << 17) | (50u << 8) | 100);
    for (unsigned i = 7; i < 11; ++i) many.caps.pdos[i] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
    ct::Options deep;
    ct::Runner mr(many); const auto preview = ct::Runner::preview(many.caps, deep, many.in);
    mr.start(many.caps, deep, many.in, true);
    CHECK_EQ(mr.steps().size(), preview.total);
    CHECK_EQ(mr.steps().size() <= ct::kMaxSteps, true);
    size_t full = 0;
    for (const auto& s : mr.steps()) full += s.algorithm == A::Pps && !s.hunt && s.verdict != ct::Verdict::Skip &&
        s.mv == std::min<unsigned>(pd::decode_pdo(s.pdo).max_mv, 15000);
    CHECK_EQ(full, 6);
}
// The QC3 and UFCS sweeps (part C) add one row each to their unit at Deep. The worst legal list at Deep with every unit (PDO 1 + six
// PPS APDOs + four EPR AVS, a 50 V 5 A cable) wanted 127 rows with the PD sweeps and walks; without them (user 2026-12-19) it wants
// 111 and fits the 112 a journal block holds: nothing is dropped. (The drop path stays for a plan over the table: planned skips first.)
static void test_worst_deep_plan_fits_the_table() {
    Fake many; many.in.cap_mv = 15000; many.caps.num_pdos = 11; many.caps.epr = true;
    many.caps.pdos[0] = pd::decode_pdo(((5000 / 50) << 10) | 300);
    for (unsigned i = 1; i < 7; ++i) many.caps.pdos[i] = pd::decode_pdo(0xc0000000 | ((3000u + 3000u * i) / 100 << 17) | (50u << 8) | 100);
    for (unsigned i = 7; i < 11; ++i) many.caps.pdos[i] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
    many.in.cable_mv = 50000; many.in.cable_ma = 5000; many.in.cable_observed = true;
    const auto all = ct::with_level({.selected = ct::kAllAlgorithms}, ct::Level::Deep);
    const auto pv = ct::Runner::preview(many.caps, all, many.in);
    ct::Runner r(many); r.start(many.caps, all, many.in, true);
    const unsigned want = 105;   // the plan's rows (no PD sweeps or walks; no extra full-current rows: every row asks the maximum)
    static_assert(ct::kMaxSteps >= 105, "the worst Deep plan fits the table");
    CHECK_EQ(unsigned(r.steps().size()), want);
    CHECK_EQ(unsigned(pv.total), want);
    CHECK_EQ(unsigned(r.evidence().plan_dropped), 0u);
    CHECK_EQ(unsigned(pv.dropped), 0u);
    unsigned skips = 0, sweeps = 0, none = 0;
    for (const auto& s : r.steps()) { skips += s.verdict == ct::Verdict::Skip; none += ct::never_offered(s); sweeps += ct::is_qc3_sweep(s) || ct::is_ufcs_sweep(s); }
    CHECK_EQ(skips, 14u);   // every planned skip stays
    CHECK_EQ(sweeps, unsigned(ct::kQc3Sweep) + unsigned(ct::kUfcsSweep));
    unsigned chain = 0;   // the Xiaomi chain row runs nothing on a source without SVID 0x2717: the preview counts it with the skips
    for (const auto& s : r.steps()) chain += ct::is_mi_chain(s);
    CHECK_EQ(unsigned(pv.runnable) + unsigned(pv.skipped) + none, want);   // the preview's counts and the kinds never offered cover every row
    CHECK_EQ(chain <= 1u, true);
    std::array<uint8_t, 600> blob{};
    const size_t n = k2::report_card::steps::encode(r.steps(), blob, r.evidence().plan_dropped);
    std::array<ct::Step, ct::kMaxSteps> back{};
    uint8_t dropped = 0;
    CHECK_EQ(k2::report_card::steps::decode(std::span<const uint8_t>(blob.data(), n), back, &dropped), r.steps().size());
    CHECK_EQ(unsigned(dropped), 0u);
    // the run re-plans the PD rows from the attach's list (replan_pd): the count stays the plan's, not a sum
    CHECK_EQ(run_until(many, r, [&] { return r.state() == ct::State::Done; }, 3600000), true);
    CHECK_EQ(unsigned(r.steps().size()), want);
    CHECK_EQ(unsigned(r.evidence().plan_dropped), 0u);
    // a typical plan drops nothing and writes no count
    Fake f; f.caps = ct::nominal_caps(); ct::Runner t(f); t.start(f.caps, all, f.in, true);
    CHECK_EQ(unsigned(t.evidence().plan_dropped), 0u);
    CHECK_EQ(unsigned(ct::Runner::preview(f.caps, all, f.in).dropped), 0u);
}
static void test_deep_legacy_sweeps_add_one_row_each() {
    Fake f; f.caps = ct::nominal_caps();
    for (const auto a : {A::Qc3, A::Ufcs}) {
        const auto med = ct::Runner::preview(f.caps, ct::with_level({.selected = ct::bit(a)}, ct::Level::Medium), f.in);
        const auto deep = ct::Runner::preview(f.caps, ct::with_level({.selected = ct::bit(a)}, ct::Level::Deep), f.in);
        const bool on = a == A::Qc3 ? ct::kQc3Sweep : ct::kUfcsSweep;
        CHECK_EQ(unsigned(deep.total), unsigned(med.total) + (on ? 1u : 0u));
    }
    const auto all = ct::with_level({.selected = ct::kAllAlgorithms}, ct::Level::Deep);
    ct::Runner r(f); const auto preview = ct::Runner::preview(f.caps, all, f.in);
    r.start(f.caps, all, f.in, true);
    CHECK_EQ(r.steps().size(), preview.total);
    CHECK_EQ(r.steps().size() < ct::kMaxSteps, true);
}
// ---- the Xiaomi unit at run time (SVID 0x2717 chain, the list before against the list re-announced after it) ----
// A list from raw PDO words (positions 1..n).
static pd::SourceCaps caps_of(std::initializer_list<uint32_t> words) {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.raw_header = 0x7181;
    size_t n = 0;
    for (const uint32_t w : words) c.pdos[n++] = pd::decode_pdo(w);
    c.num_pdos = uint8_t(n);
    return c;
}
// One run of `before` with the chain as given: svid listed, the chain finishing at auth_at (0 = never), and `after` announced
// the moment it finishes (nullptr = the list stays as it is).
static Fake* mi_run(Fake& f, ct::Runner& r, const pd::SourceCaps& before, bool svid, uint32_t auth_at, const pd::SourceCaps* after = nullptr) {
    f.caps = before; f.xiaomi_svid = svid; f.auth_at = auth_at;
    if (after) { f.auth_caps_on = true; f.auth_caps = *after; }
    r.start(f.caps, kPd, f.in, true);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    return &f;
}
static bool asked(const Fake& f, unsigned pos, unsigned mv, unsigned ma) {
    for (const auto& c : f.choices) if (c.pos == pos && c.mv == mv && c.ma == ma) return true;
    return false;
}
static void read_cable(Fake& f, unsigned ma) { f.in.cable_observed = true; f.in.cable_ma = uint16_t(ma); f.in.cable_mv = 20000; }
static bool text_is(const k2::step_label::Text& t, std::string_view s) { return t.view() == s; }
static void expect_rest_ran(const ct::Runner& r) {
    for (const auto& s : r.steps()) {
        if (s.hunt || over5_cable_skip(s)) continue;
        CHECK_EQ(s.verdict, ct::Verdict::Pass);
    }
}
// No SVID 0x2717: the chain row reads "no 0x2717 SVID" (a skip, not offered), no mode rows, no 6 A Request, the rest untouched.
static void test_mi_without_the_svid_reads_no_svid() {
    Fake f; ct::Runner r(f); mi_run(f, r, cuktech_caps(), false, 0);
    const ct::Step* c = mi_chain_row(r);
    CHECK_EQ(c != nullptr, true);
    if (c) {
        CHECK_EQ(c->verdict, ct::Verdict::Skip); CHECK_EQ(c->reason, ct::Reason::MiChain); CHECK_EQ(c->detail, k2::mi_unlock::kCodeNoSvid);
        CHECK_STR(ct::explanation(*c), "no 0x2717 SVID");
    }
    CHECK_EQ(mi_mode_rows(r).size(), 0u); CHECK_EQ(r.mi_modes().size(), 0u); CHECK_EQ(r.mi_chain(), k2::mi_unlock::kCodeNoSvid);
    for (const auto& ch : f.choices) { CHECK_EQ(ch.hunt, false); CHECK_EQ(ch.ma <= 5000, true); }
    expect_rest_ran(r);
}
// Case c (CUKTECH 120 W): PPS 5-11 V and 5-20 V re-announced at 6 A. With a cable vouched above 5 A both modes are asked at their
// top voltage and new current and pass; the chain row passes with the chain's outcome.
static void test_mi_cuktech_6a_modes_are_tested() {
    const auto before = cuktech_caps(5000), after = cuktech_caps(6000);
    Fake f; read_cable(f, 6000); ct::Runner r(f); mi_run(f, r, before, true, 1, &after);
    const ct::Step* c = mi_chain_row(r);
    CHECK_EQ(c && c->verdict == ct::Verdict::Pass && c->detail == k2::mi_unlock::kCodeVerified, true);
    const auto m = mi_mode_rows(r);
    CHECK_EQ(m.size(), 2u);
    for (const auto& s : m) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(s.ma, 6000); CHECK_EQ(s.algorithm, A::Pps); }
    CHECK_EQ(asked(f, 6, 11000, 6000), true); CHECK_EQ(asked(f, 7, 20000, 6000), true);
    const auto modes = r.mi_modes();
    CHECK_EQ(modes.size(), 2u);
    if (modes.size() == 2) {
        CHECK_EQ(text_is(k2::mi_unlock::mode_text(modes[0]), "PPS 5-11V 5A\xE2\x86\x92" "6A"), true);
        CHECK_EQ(text_is(k2::mi_unlock::mode_text(modes[1]), "PPS 5-20V 5A\xE2\x86\x92" "6A"), true);
        CHECK_EQ(r.mi_mode(m[0]) == &modes[0], true);
    }
    for (const auto& ch : f.choices) CHECK_EQ(ch.hunt, false);   // asked as the advertised offer it is, never an over-ask
    // The mode rows sit right behind the chain row.
    const auto st = r.steps();
    for (size_t i = 0; i < st.size(); ++i) if (ct::is_mi_chain(st[i])) { CHECK_EQ(ct::is_mi_mode(st[i + 1]), true); CHECK_EQ(ct::is_mi_mode(st[i + 2]), true); }
}
// The cable decides as for the full-current rows (rule of e3cffbe3): a 5 A cable, read or a spoofed identity, cannot carry 6 A,
// so the modes are skipped "cable limit" (never "not unlocked") and no 6 A Request goes out.
static void test_mi_mode_above_the_cable_is_a_cable_limit_skip() {
    const auto before = cuktech_caps(5000), after = cuktech_caps(6000);
    Fake f; read_cable(f, 5000); ct::Runner r(f); mi_run(f, r, before, true, 1, &after);
    Fake g; g.in.spoof_on = true; g.in.spoof_ma = 5000; g.in.spoof_mv = 20000; ct::Runner rg(g); mi_run(g, rg, before, true, 1, &after);
    for (const ct::Runner* x : {&r, &rg}) {
        const auto m = mi_mode_rows(*x);
        CHECK_EQ(m.size(), 2u);
        for (const auto& s : m) {
            CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::CableLimit);
            CHECK_STR(ct::explanation(s), "cable limit");   // the Detail page's 16-cell Reason value (name() is "physical cable limit")
        }
        CHECK_EQ(x->mi_modes().size(), 2u);
    }
    for (const auto& ch : f.choices) CHECK_EQ(ch.ma <= 5000, true);
    for (const auto& ch : g.choices) CHECK_EQ(ch.ma <= 5000, true);
}
static void test_xiaomi_builtin_enables_over5_pps_and_6a_modes() {
    const auto facts = ctcable::facts(emrec::builtin_cable(emrec::kXiaomi6aId));
    CHECK_EQ(facts.max_ma, 5000);
    CHECK_EQ(facts.over5_ma, 6000);
    // >5 A PPS APDO runs (not skipped as CableLimit)
    {
        Fake f; f.caps = pps_caps(20000, 6000); f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = facts.max_mv; f.in.spoof_ma = facts.max_ma; f.in.spoof_over5_ma = facts.over5_ma;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        const auto rows = full_rows_any(r);
        CHECK_EQ(rows.size(), 1u);
        if (rows.size() == 1) { CHECK_EQ(rows[0].mv, 20000); CHECK_EQ(rows[0].ma, 6000); CHECK_EQ(rows[0].verdict, ct::Verdict::Pending); }
        f.tick(r, 200000);
        CHECK_EQ(asked(f, 2, 20000, 6000), true);
    }
    // Unlocked 6 A Xiaomi modes run under the built-in Xiaomi 6 A cable (spoof_ma = 5000, spoof_over5_ma = 6000)
    {
        const auto before = cuktech_caps(5000), after = cuktech_caps(6000);
        Fake f; f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = facts.max_mv; f.in.spoof_ma = facts.max_ma; f.in.spoof_over5_ma = facts.over5_ma;
        ct::Runner r(f); mi_run(f, r, before, true, 1, &after);
        const auto m = mi_mode_rows(r);
        CHECK_EQ(m.size(), 2u);
        for (const auto& s : m) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(s.ma, 6000); }
        CHECK_EQ(asked(f, 6, 11000, 6000), true); CHECK_EQ(asked(f, 7, 20000, 6000), true);
    }
}
// A one-wire cable nobody can read (pattern ra-on-the-cable-cc, the identity dropped; user 2026-12-17 Q3): the modes the chain unlocked
// run at their offered level (6 A asked, no load). The rule for a normal cable stays (the test above).
static void test_mi_mode_over_a_one_wire_cable_runs_at_the_offered_level() {
    const auto before = cuktech_caps(5000), after = cuktech_caps(6000);
    Fake f; f.in.one_wire = true; ct::Runner r(f); mi_run(f, r, before, true, 1, &after);
    const auto m = mi_mode_rows(r);
    CHECK_EQ(m.size(), 2u);
    for (const auto& s : m) CHECK_EQ(s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::CableLimit, false);
    bool six = false;
    for (const auto& ch : f.choices) six |= ch.ma == 6000;
    CHECK_EQ(six, true);
    CHECK_EQ((r.evidence().flags & ct::SpoofOn) != 0, false);
}
// Case a (Xiaomi 20K bank): PPS 5-11 V 3 A re-announced at 5 A (PDO 1 changes only flag bits). One mode, asked at 11 V 5 A.
static void test_mi_bank_pps_3a_to_5a() {
    const auto before = caps_of({0x0201912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000640C8, 0xC0DC323C, 0xC1903228});
    const auto after = caps_of({0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000640C8, 0xC0DC3264, 0xC1903228});
    Fake f; read_cable(f, 5000); ct::Runner r(f); mi_run(f, r, before, true, 1, &after);
    const auto m = mi_mode_rows(r);
    CHECK_EQ(m.size(), 1u);
    if (m.size() == 1) { CHECK_EQ(m[0].pos, 6); CHECK_EQ(m[0].mv, 11000); CHECK_EQ(m[0].ma, 5000); CHECK_EQ(m[0].verdict, ct::Verdict::Pass); }
    CHECK_EQ(asked(f, 6, 11000, 5000), true);
    CHECK_EQ(r.mi_modes().size() == 1 && text_is(k2::mi_unlock::mode_text(r.mi_modes()[0]), "PPS 5-11V 3A\xE2\x86\x92" "5A"), true);
    // Behind a 3 A cable the bank keeps its list (no 5 A identity): done, no new modes.
    Fake g; ct::Runner rg(g); mi_run(g, rg, before, true, 1);
    CHECK_EQ(mi_mode_rows(rg).size(), 0u);
    const ct::Step* c = mi_chain_row(rg);
    CHECK_EQ(c && c->verdict == ct::Verdict::Pass && k2::mi_unlock::chain_done(c->detail), true);
}
// Case b (Baseus FH22): the chain completes and nothing changes: "done, no new modes", no mode row, no 6 A row of any kind.
// The chain's finishing step names the payload shape: verified at 0x27170208, or finished through 0x2717020A.
static void test_mi_fh22_done_no_new_modes() {
    const auto fh22 = caps_of({0x0A81912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9A43264});
    Fake f; ct::Runner r(f); mi_run(f, r, fh22, true, 1);
    CHECK_EQ(r.mi_chain(), k2::mi_unlock::kCodeVerified);
    CHECK_EQ(mi_mode_rows(r).size(), 0u); CHECK_EQ(r.mi_modes().size(), 0u);
    const ct::Step* c = mi_chain_row(r);
    CHECK_EQ(c && c->verdict == ct::Verdict::Pass, true);
    Fake g; g.xm_finish = 0x0A; ct::Runner rg(g); mi_run(g, rg, fh22, true, 1);
    CHECK_EQ(rg.mi_chain(), k2::mi_unlock::kCodeFinished);
    expect_rest_ran(r);
}
// The chain row waits for a chain still running (bounded, kXiaomiAuthWaitMs once per attach); one that never finishes ends as "no
// answer" or "failed at step N" (a skip), and nothing is diffed.
static void test_mi_chain_waits_then_reads_how_it_ended() {
    // Reference: when the chain row's turn comes on a source with no SVID.
    Fake b; ct::Runner rb(b); mi_run(b, rb, cuktech_caps(), false, 0);
    const uint32_t t0 = b.mi_chain_at;
    CHECK_EQ(t0 > 0, true);
    // The chain finishes 1 s after that turn and raises the APDOs: the row waits, then finds the modes.
    const auto after = cuktech_caps(6000);
    Fake a; read_cable(a, 6000); ct::Runner ra(a); mi_run(a, ra, cuktech_caps(), true, t0 + 1000, &after);
    CHECK_EQ(a.mi_chain_at >= t0 + 1000, true);
    CHECK_EQ(mi_mode_rows(ra).size(), 2u);
    // Never finished: no answer at all, or a stall at step 4.
    Fake n; ct::Runner rn(n); mi_run(n, rn, cuktech_caps(), true, 0);
    CHECK_EQ(rn.mi_chain(), k2::mi_unlock::kCodeNoAnswer);
    CHECK_EQ(n.mi_chain_at <= t0 + ct::kXiaomiAuthWaitMs + 600, true);
    const ct::Step* c = mi_chain_row(rn);
    CHECK_EQ(c && c->verdict == ct::Verdict::Skip, true);
    Fake s; s.xm_last_step = 4; ct::Runner rs(s); mi_run(s, rs, cuktech_caps(), true, 0);
    CHECK_EQ(k2::mi_unlock::chain_step(rs.mi_chain()), 4u);
    CHECK_EQ(mi_mode_rows(rs).size(), 0u);
}
// A Light run asks nothing above 5 V: the unlocked modes are listed (Advertised), the chain outcome is read all the same.
static void test_mi_light_run_lists_the_modes() {
    const auto before = cuktech_caps(5000), after = cuktech_caps(6000);
    Fake f; read_cable(f, 6000); f.caps = before; f.xiaomi_svid = true; f.auth_at = 1; f.auth_caps_on = true; f.auth_caps = after;
    ct::Runner r(f);
    r.start(f.caps, ct::with_level(kPd, ct::Level::Light), f.in, true);
    f.tick(r, 200000);
    CHECK_EQ(r.mi_chain(), k2::mi_unlock::kCodeVerified);
    const auto m = mi_mode_rows(r);
    CHECK_EQ(m.size(), 2u);
    for (const auto& s : m) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Advertised); }
    for (const auto& ch : f.choices) CHECK_EQ(ch.mv, 5000);
}
static Fake* hunt_reset_run(Fake& f, ct::Runner& r, bool svid = true, unsigned short_ms = 640, unsigned dark_ms = 1000,
                            uint32_t auth_at = 1, unsigned cable_seen = 0) {
    f.caps = cuktech_caps(6000); f.xiaomi_svid = svid; f.auth_at = svid ? auth_at : 0;   // 6 A advertised: the rows go out (they would not at 5 A)
    f.hunt_hr = true; f.hr_short_ms = short_ms; f.reset_dark_ms = dark_ms;
    f.in.cable_observed = cable_seen != 0; f.in.cable_ma = cable_seen ? cable_seen : 3000; f.in.cable_mv = 20000;
    r.start(f.caps, kPd, f.in, true);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    return &f;
}
static void test_preauth_list_after_a_hunt_reset_is_not_offers_changed() {
    Fake f; ct::Runner r(f); hunt_reset_run(f, r);
    CHECK_EQ(f.in.pd.source_hard_resets >= 1, true);
    CHECK_EQ(f.in.pd.hard_resets, 0u);   // the K2 sent none: the source's reset is not its own
    // The truncated list is the source recovering, not another charger: no row is skipped for it.
    for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::CapsChanged, false);
    // Every ordinary row (the 20 V PPS APDO the cut-off tail belongs to included) still ran and passed.
    unsigned pps = 0;
    for (const auto& s : r.steps()) {
        if (s.hunt || over5_cable_skip(s)) continue;
        CHECK_EQ(s.verdict, ct::Verdict::Pass);
        pps += s.algorithm == A::Pps && s.pos == 7;
    }
    CHECK_EQ(pps >= 1, true);
}
static bool any_caps_changed(const ct::Runner& r) {
    for (const auto& s : r.steps()) if (s.reason == ct::Reason::CapsChanged) return true;
    return false;
}
static unsigned count_reason_all(const ct::Runner& r, ct::Reason why) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.reason == why;
    return n;
}
static bool only_pass_or_skip(const ct::Runner& r) {
    for (const auto& s : r.steps()) if (s.verdict != ct::Verdict::Pass && s.verdict != ct::Verdict::Skip) return false;
    return true;
}
static void test_a_cut_short_list_that_never_grows_is_still_offers_changed() {
    // The tolerance is bounded: a list that stays cut short past kXiaomiAuthWaitMs is no longer tolerated. Since 2026-11-17 the rows
    // above the cut are withdrawn by the source (a re-split like any other) - not "offers changed" - and the unit waits
    // kWithdrawnWaitMs for the full list: it is back after 6 s here, so the withdrawn rows run again.
    Fake f; ct::Runner r(f); hunt_reset_run(f, r, true, ct::kXiaomiAuthWaitMs + 4000);
    CHECK_EQ(any_caps_changed(r), false);
    CHECK_EQ(r.evidence().rebalanced > 0, true);   // the cut-short list was a re-split
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);   // ... and the full list brought every row back
    // The rows below the cut are untouched.
    for (const auto& s : r.steps()) if (s.pos <= 5 && !ct::is_mi_chain(s)) CHECK_EQ(s.verdict, ct::Verdict::Pass);
}
static void test_a_cut_short_list_without_a_xiaomi_chain_is_still_offers_changed() {
    // The pattern belongs to a source that listed SVID 0x2717: any other source that comes back with fewer PDOs withdrew the rows
    // above the cut (a re-split, 2026-11-17), with no tolerance window of its own; its full list, back 640 ms later, revives them.
    Fake f; ct::Runner r(f); hunt_reset_run(f, r, false);
    CHECK_EQ(any_caps_changed(r), false);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
}
static pd::SourceCaps without_pps(pd::SourceCaps c) { c.num_pdos = 5; c.pdos[5] = c.pdos[6] = {}; return c; }
static void test_an_unsolicited_list_change_during_a_normal_row_replans_per_row() {
    Fake f; f.caps = cuktech_caps(); ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests == 1; }), true);
    f.caps = without_pps(f.caps);   // nobody was Rejected: the source simply re-announced without the APDOs
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    // The row in flight (its own slot still offers it) finished; the APDO rows it no longer offers are withdrawn by the
    // source, not "offers changed"; the unit went on and the run completed.
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn) > 0, true);
    CHECK_EQ(only_pass_or_skip(r), true);
    CHECK_EQ(f.replans.empty(), false);   // the re-plan was logged once, with its counts
    // A later unsolicited change is re-planned the same way - also when no pending PD row can be placed at all (here only APDO
    // rows are left and the APDOs are gone): a re-split since 2026-11-17, the rows are withdrawn, not "offers changed".
    // (the change lands while the first PPS row is asking)
    Fake g; g.caps = cuktech_caps(); ct::Runner rg(g); rg.start(g.caps, kPd, g.in, true);
    CHECK_EQ(run_until(g, rg, [&] { return rg.state() == ct::State::Requesting && rg.steps()[rg.index()].algorithm == A::Pps; }), true);
    g.caps = without_pps(g.caps);
    g.tick(rg, 3000);
    CHECK_EQ(any_caps_changed(rg), false);
    g.tick(rg, 200000);
    CHECK_EQ(count_reason_all(rg, ct::Reason::Withdrawn) > 0, true);
}
// ---- hunt evidence: why a refused 6 A row was refused ----
// One refused hunt scenario against a scripted CUKTECH-like sink: `svid`/`auth_at` the chain, `reannounce` the caps after the auth,
// `cable` the cable's current when read (0 = unread), `apdo_ma` the limit of the PPS APDOs in force, `fixed_only` a list with no APDO
// (the fixed 20 V hunt row), `mode` how the source meets the Request (Reject / never answers / the chain guard holds it back).
enum class Meet { Reject, Silent, Held };
static void test_unread_cable_limit_follows_the_source_offers() {
    // A far-end sink never reads the cable. A source that offers more than 3 A has seen a 5 A e-marker (USB PD caps a 3 A cable at
    // 3 A), so the run's cable current limit is 5 A, not the 3 A default; the voltage default stays 20 V.
    Fake f; f.caps = cuktech_caps(); f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(r.evidence().flags & ct::PhysicalCable, 0);
    CHECK_EQ(r.evidence().cable_mv, 20000); CHECK_EQ(r.evidence().cable_ma, 5000);
    // 3 A offers prove nothing: the default stays.
    Fake g; g.in.cable_observed = false; g.in.cable_mv = 20000; g.in.cable_ma = 3000;
    for (auto& p : g.caps.pdos) if (p.raw && p.type == pd::PdoType::Fixed) p = pd::decode_pdo(((p.max_mv / 50) << 10) | 300);
    g.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (50u << 8) | 60); g.caps.pdos[6] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 60);
    ct::Runner s(g); s.start(g.caps, kPd, g.in, true);
    CHECK_EQ(s.evidence().cable_ma, 3000);
    // A cable that was read keeps its own limit.
    Fake h; h.caps = cuktech_caps(); h.in.cable_observed = true; h.in.cable_mv = 20000; h.in.cable_ma = 3000;
    ct::Runner t(h); t.start(h.caps, kPd, h.in, true);
    CHECK_EQ(t.evidence().cable_ma, 3000);
}
static void test_refusals() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {}, f.in, false), ct::Reason::NeedConfirm);
    f.in.inline_load = true; CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::Inline);
    f.in.inline_load = false; f.in.fake = true; CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::Fake);
    f.in.fake = false; f.in.vbus_mv = -1; CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::NoMonitor);
    f.in.vbus_mv = 0; CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::NoSource);
    f.in.vbus_mv = 5000; f.in.busy = true; CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::Busy);
    CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
}
// The page arms the journal (the whole plan is written in pieces) before the first row: hold(true) keeps the run in its Baseline,
// nothing is requested and no phase marker written, and the 500 ms of vSafe5V is counted from the release, not from the start.
static void test_hold_keeps_the_baseline_until_released() {
    Fake f; f.in.vbus_mv = 5100;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    r.hold(true);
    f.tick(r, 20000);                                    // far longer than any Baseline
    CHECK_EQ(r.state(), ct::State::Baseline);
    CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
    CHECK_EQ(f.phases.size(), 0u);
    r.hold(false);
    f.tick(r, 100);
    CHECK_EQ(r.state(), ct::State::Detach);              // the 5 V seen while held counts: nothing is left to wait for
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests == 1; }), true);
    // A cancel while held ends the run as it always does (the release runs, then the run is over).
    Fake g; g.in.vbus_mv = 5100;
    ct::Runner c(g);
    CHECK_EQ(c.start(g.caps, kPd, g.in, true), ct::Reason::None);
    c.hold(true); g.tick(c, 1000);
    c.cancel(g.in);
    g.tick(c, 20000);
    CHECK_EQ(c.busy(), false);
}
// What the held Baseline counts: only 5 V from the first good sample on. Returns the ms from the release to the end of the Baseline.
static unsigned baseline_after_hold(Fake& f, ct::Options o, void (*spoil)(Fake&)) {
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    r.hold(true); f.tick(r, 1000);
    if (spoil) { spoil(f); f.tick(r, 100); f.in.vbus_mv = 5000; f.tick(r, 200); }
    CHECK_EQ(r.state(), ct::State::Baseline);   // held: a dip is not judged
    r.hold(false);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() != ct::State::Baseline; }), true);
    return f.in.now - t0;
}
static void test_the_held_baseline_counts_steady_5v_only() {
    { Fake f; CHECK_EQ(baseline_after_hold(f, kPd, nullptr) <= 100u, true); }
    { Fake f; CHECK_EQ(baseline_after_hold(f, kPd, [](Fake& x) { x.in.vbus_mv = 4400; }) >= 300u, true); }        // a dip starts it over
    { Fake f; CHECK_EQ(baseline_after_hold(f, kPd, [](Fake& x) { ++x.in.session; }) >= 200u, true); }
    { Fake f; CHECK_EQ(baseline_after_hold(f, kPd, [](Fake& x) { ++x.in.pd.hard_resets; }) >= 200u, true); }
    { Fake f; f.in.self_powered = true; CHECK_EQ(baseline_after_hold(f, kPd, nullptr) >= 500u, true); }         // no detach follows: the full wait
    if (ct::kDividerCheck) {
        ct::Options deep = kPd; deep.level = ct::Level::Deep;
        { Fake f; CHECK_EQ(baseline_after_hold(f, deep, nullptr) >= 500u, true); }                               // no divider reading yet
        { Fake f; f.in.divider = ct::Divider::None; CHECK_EQ(baseline_after_hold(f, deep, nullptr) <= 100u, true); }
    }
    for (const bool self : {false, true}) {   // the 5 V START watched before the run counts too, not on a self-powered run
        Fake f; f.in.safe5_ms = 400; f.in.self_powered = self; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 100);
        CHECK_EQ(r.state() == ct::State::Baseline, self);
    }
}

static void test_safe5_baseline() {
    for (int mv : {4750, 5269, 5500}) {
        Fake f; f.in.vbus_mv = mv;
        const auto preview = ct::Runner::preview(f.caps, kPd, f.in);
        CHECK_EQ(preview.refusal, ct::Reason::None);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(r.state(), ct::State::Baseline);
        CHECK_EQ(run_until(f, r, [&] { return f.pd_requests == 1; }), true);   // every unit starts with its own detach and attach
    }
    {   // above vSafe5V: never waited for; under it (a dip: the fall of a port cut) the Baseline waits, and a dip that stays is unsafe
        Fake f; f.in.vbus_mv = 5501;
        CHECK_EQ(ct::Runner::preview(f.caps, kPd, f.in).refusal, ct::Reason::Release);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::Release);
        CHECK_EQ(r.state(), ct::State::Unsafe);
        CHECK_EQ(f.pd_requests + f.fc_requests, 0);
        Fake g; g.in.vbus_mv = 4749;
        CHECK_EQ(ct::Runner::preview(g.caps, kPd, g.in).refusal, ct::Reason::Release);
        ct::Runner q(g);
        CHECK_EQ(q.start(g.caps, kPd, g.in, true), ct::Reason::None);
        CHECK_EQ(q.state(), ct::State::Baseline);
        g.tick(q, ct::kCutWindowMs + 500);
        CHECK_EQ(q.state(), ct::State::Unsafe);
        CHECK_EQ(q.reason(), ct::Reason::Release);
        CHECK_EQ(g.pd_requests + g.fc_requests, 0);
    }
    Fake fixed;
    fixed.in.vbus_mv = 5269;
    fixed.caps.num_pdos = 1;   // the 5 V row alone (it runs last in a full list)
    ct::Runner r(fixed);
    CHECK_EQ(r.start(fixed.caps, kPd, fixed.in, true), ct::Reason::None);
    CHECK_EQ(run_until(fixed, r, [&] { return fixed.pd_requests == 1; }), true);
    fixed.in.vbus_mv = 5269;
    fixed.tick(r, 1700);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(r.steps()[0].measured_mv, 5269);
}
// ms from start until the first request goes out, ticking in 100 ms steps.
static uint32_t first_request_ms(Fake& f, ct::Runner& r) {
    const uint32_t t0 = f.in.now;
    for (unsigned n = 0; n < 100 && f.pd_requests == 0; ++n) f.tick(r, 100);
    return f.in.now - t0;
}
static void test_source_probe_costs_at_most_a_second() {
    // The probe runs after the last row, back at a settled 5 V contract: no row waits for it.
    Fake base; base.in.pd.state = pd::SinkState::Ready; ct::Runner rb(base);
    CHECK_EQ(rb.start(base.caps, kPd, base.in, true), ct::Reason::None);
    const uint32_t plain = first_request_ms(base, rb);
    base.tick(rb, 60000);
    CHECK_EQ(rb.state(), ct::State::Done); CHECK_EQ(base.probe_starts, 1); CHECK_EQ(base.probe_stops, 0);   // no probe available

    for (int mode : {1, 2}) {
        Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = mode; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(first_request_ms(f, r), plain);                 // the first row is not delayed
        f.tick(r, 60000);
        CHECK_EQ(r.state(), ct::State::Done);                    // finishes normally, probe answered or capped
        CHECK_EQ(f.probe_starts, 1); CHECK_EQ(f.probe_stops, 1);
        CHECK_EQ(f.in.pd.hard_resets + f.in.pd.source_hard_resets, 0u);
        for (const auto& st : r.steps()) { CHECK_EQ(st.reason == ct::Reason::HardReset, false); CHECK_EQ(st.verdict == ct::Verdict::Fail, false); }
    }
}
static void test_source_probe_only_in_a_pd_contract_and_once() {
    Fake f; f.probe_mode = 1; f.caps.active_cc = 0; f.in.pd_traffic = false;   // no PD contract: nothing to ask
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Qc2)}, f.in, true), ct::Reason::None);
    f.tick(r, 30000);
    CHECK_EQ(f.probe_starts, 0);

    Fake g; g.in.pd.state = pd::SinkState::Ready; g.probe_mode = 2; ct::Runner rg(g);
    CHECK_EQ(rg.start(g.caps, kPd, g.in, true), ct::Reason::None);
    for (unsigned n = 0; n < 4000 && g.probe_starts == 0; ++n) g.tick(rg, 100);
    CHECK_EQ(g.probe_starts, 1);                                // started only after the last row
    for (const auto& st : rg.steps()) if (!ct::is_mi_chain(st)) CHECK_EQ(st.verdict, ct::Verdict::Pass);
    rg.cancel(g.in);                                            // cancel while probing stops the probe
    g.tick(rg, 3000);
    CHECK_EQ(g.probe_stops >= 1, true);
}
// The vendor question's turn: after the run's own identity probe, never before or beside it, no Request while it runs, and at most
// kProbeVendorMaxMs. A run that asked no identity gives no turn.
static uint32_t vendor_turn(Fake& f, ct::Runner& r) {   // ticks until the turn opens; 0 = it never did
    for (unsigned n = 0; n < 60000 && !r.vendor_window(); ++n) {
        f.tick(r, 20);
        if (r.state() == ct::State::Done) return 0;
    }
    return f.in.now;
}
static void test_the_vendor_turn_follows_the_identity_probe() {
    for (const int mode : {1, 2, 0}) {   // answered, ignored, no probe
        Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = mode; f.in.vendor_busy = true;
        f.step_ms = 20;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        const uint32_t at = vendor_turn(f, r);
        CHECK_EQ(at != 0, mode != 0);
        if (!mode) continue;
        CHECK_EQ(f.probe_starts, 1); CHECK_EQ(f.probe_stops, 1);                       // the probe is over before the turn
        CHECK_EQ(at - f.probe_at >= (mode == 1 ? f.probe_answer_ms : ct::kProbeMaxMs), true);
        const unsigned asked = f.pd_requests;
        f.tick(r, ct::kProbeVendorMaxMs - 40);
        CHECK_EQ(r.vendor_window(), true); CHECK_EQ(r.probing(), true);
        CHECK_EQ(f.pd_requests, asked);                                                // the question is not cut by a Request
        f.tick(r, 60);
        CHECK_EQ(r.vendor_window(), false);                                            // capped
        f.tick(r, 60000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.probe_starts, 1);
    }
    Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = 1; f.step_ms = 20;   // nothing to ask: one tick, no extra time
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    const uint32_t at = vendor_turn(f, r);
    CHECK_EQ(at != 0, true);
    f.tick(r, 20);
    CHECK_EQ(r.vendor_window(), false);
}
static void test_the_vendor_turn_ends_with_the_run() {
    for (const int how : {0, 1, 2}) {   // cancel, VBUS gone, the charger's Hard Reset
        Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = 1; f.in.vendor_busy = true; f.step_ms = 20;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(vendor_turn(f, r) != 0, true);
        if (how == 0) r.cancel(f.in);
        else if (how == 1) { f.in.vbus_mv = 0; f.caps.valid = false; f.caps.active_cc = 0; f.in.pd.state = pd::SinkState::Idle; }
        else { f.in.vendor_busy = false; ++f.in.pd.source_hard_resets; }
        f.tick(r, 100);
        CHECK_EQ(r.vendor_window(), false);
    }
}
static void test_variable_and_battery_pdo_run_in_range() {
    const uint32_t var_pdo = 0x80000000u | (300u << 20) | (180u << 10) | 300u;   // Variable 9-15 V 3 A
    const uint32_t bat_pdo = 0x40000000u | (300u << 20) | (100u << 10) | 120u;   // Battery 5-15 V 30 W
    {
        Fake f; f.caps = caps_of({0x0001912Cu, var_pdo, bat_pdo});
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
        for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::NotImplemented, false);
        const ct::Step* sv = nullptr; const ct::Step* sb = nullptr;
        for (const auto& s : r.steps()) {
            if (s.pdo == var_pdo) sv = &s;
            if (s.pdo == bat_pdo) sb = &s;
        }
        CHECK_EQ(sv != nullptr && sv->verdict == ct::Verdict::Pending, true);
        CHECK_EQ(sb != nullptr && sb->verdict == ct::Verdict::Pending, true);
        if (sv) {
            CHECK_EQ(ct::in_pass_band(*sv, 9000), true);
            CHECK_EQ(ct::in_pass_band(*sv, 15000), true);
            CHECK_EQ(ct::in_pass_band(*sv, 8000), false);
        }
        if (sb) {
            CHECK_EQ(ct::in_pass_band(*sb, 5000), true);
            CHECK_EQ(ct::in_pass_band(*sb, 15000), true);
            CHECK_EQ(ct::in_pass_band(*sb, 16500), false);
        }
        f.tick(r, 400000);
        CHECK_EQ(r.state(), ct::State::Done);
    }
    {
        Fake f; f.caps = caps_of({0x0001912Cu, var_pdo, bat_pdo}); f.in.cap_mv = 12000;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
        for (const auto& s : r.steps())
            if (s.pdo == var_pdo || s.pdo == bat_pdo) {
                CHECK_EQ(s.verdict, ct::Verdict::Skip);
                CHECK_EQ(s.reason, ct::Reason::OverCap);
            }
    }
}
static void test_qc_svid_latches_across_hard_reset() {
    Fake f; f.in.pd.qc_svid = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.tick(r, 500);
    f.in.pd.qc_svid = false;
    ++f.in.pd.source_hard_resets;
    f.tick(r, 500);
    CHECK_EQ((r.evidence().seen & ct::SeenQcSvid) != 0, true);
}
// The input is read before the poll that starts the probe, so it still says the idle probe is done: the runner must not
// end the probe in the tick that started it (every run's card had vid 0: the probe never sent a frame).
static void test_source_probe_not_ended_in_the_tick_it_starts() {
    Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = 1; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.probe_starts, 1); CHECK_EQ(f.probe_stops, 1);
    CHECK_EQ(f.probe_stop_at - f.probe_at >= f.probe_answer_ms, true);   // waited for the answer
}
// A source that never gives a contract back at the end: the probe is skipped after the bound and the run is Done.
static void test_source_probe_skipped_without_a_contract() {
    Fake f; f.probe_mode = 1;   // pd.state stays Idle
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
}
static void test_cancel_and_failed_release() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
    CHECK_EQ(f.pd_requests, 2);
    CHECK_EQ(f.in.vbus_mv, 15000);   // the second row, top-down
    f.release_ok = false; r.cancel(f.in); f.tick(r, 9000);
    CHECK_EQ(r.state(), ct::State::Unsafe);
    read_only(r, f);
    CHECK_EQ(r.busy(), true);
    CHECK_EQ(r.start(f.caps, {}, f.in, true), ct::Reason::Busy);
    const int requests = f.pd_requests; f.tick(r, 30000); CHECK_EQ(f.pd_requests, requests);
    f.in.vbus_mv = 5269; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    f.tick(r, 700); CHECK_EQ(r.state(), ct::State::Stopped);
    read_only(r, f);
}
// A 5 V release that failed (hardware 2026-12-04: VBUS stayed at 15 V / 9 V): the sink is asked again, then the K2 opens the CC so the
// source drops VBUS. Never silently: the run ends Stopped with the release as its reason, or stays Unsafe when the CC cannot open.
static void test_a_failed_release_opens_the_cc_as_the_last_resort() {
    auto unsafe_at_15v = [](Fake& f, ct::Runner& r) {
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        CHECK_EQ(f.in.vbus_mv, 15000);
        f.release_ok = false; r.cancel(f.in); f.tick(r, 8100);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    };
    {   // retried first, then the CC opens, VBUS falls and the run ends
        Fake f; ct::Runner r(f); f.port_off_ok = true; unsafe_at_15v(f, r);
        const int releases = f.releases;
        CHECK_EQ(f.port_offs, 0);
        f.tick(r, ct::kPortOffMs - 500);
        CHECK_EQ(f.port_offs, 0);
        CHECK_COND(f.releases > releases);   // still asking
        f.tick(r, 1000);
        CHECK_EQ(f.port_offs, 1);
        f.tick(r, ct::kUnsafeGoneMs + 500);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.reason(), ct::Reason::Release);
        CHECK_EQ(f.port_offs, 1);
    }
    {   // the sink is still verifying: its own ladder goes first
        Fake f; ct::Runner r(f); f.port_off_ok = true; unsafe_at_15v(f, r);
        f.in.pd.verifying = true; f.tick(r, 20000);
        CHECK_EQ(f.port_offs, 0);
        f.in.pd.verifying = false; f.tick(r, 200);
        CHECK_EQ(f.port_offs, 1);
    }
    {   // the CC cannot open (a self-powered K2, a sink inline): asked once, the Unsafe alert stays
        Fake f; ct::Runner r(f); unsafe_at_15v(f, r);
        f.tick(r, 30000);
        CHECK_EQ(f.port_offs, 1);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    }
    {   // a stop on an Unsafe run with VBUS still up opens the CC before it ends
        Fake f; ct::Runner r(f); f.port_off_ok = true; unsafe_at_15v(f, r);
        r.cancel(f.in);
        CHECK_EQ(f.port_offs, 1);
        CHECK_EQ(r.state(), ct::State::Stopped);
    }
    {   // a sink behind the K2: its supply is never cut
        Fake f; ct::Runner r(f); f.port_off_ok = true; unsafe_at_15v(f, r);
        f.in.inline_load = true; f.tick(r, 20000);
        CHECK_EQ(f.port_offs, 0);
        CHECK_EQ(r.state(), ct::State::Unsafe);
        r.cancel(f.in); CHECK_EQ(f.port_offs, 0);
    }
    {   // a START refused on a port already above 5 V is not the K2's voltage: nothing is opened
        Fake f; ct::Runner r(f); f.port_off_ok = true; f.in.vbus_mv = 9000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::Release);
        f.tick(r, 20000); CHECK_EQ(f.port_offs, 0);
    }
}
// Pattern budget-reannounce-mid-run (Anker 2-way splitter): the sink verifies the 5 V release against VBUS, retries, and as the
// last step sends a Hard Reset of its own. While it verifies the release window stays open (no Unsafe after 8 s); its own Hard Reset
// is a recovery (VBUS dips and returns), never "source lost".
static void test_release_waits_for_the_sink_verification_and_its_hard_reset() {
    auto at_9v = [](Fake& f, ct::Runner& r) {
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        CHECK_EQ(f.in.vbus_mv, 15000);   // the second row, top-down
        f.release_ok = false;   // the fake source does not follow the release: VBUS stays up
        f.in.pd.verifying = true; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
        r.cancel(f.in);
    };
    {   // verification running: the window stays open far past 8 s, then the sink's Hard Reset brings the port to 5 V
        Fake f; ct::Runner r(f); at_9v(f, r);
        f.tick(r, 20000);
        CHECK_EQ(r.state(), ct::State::Releasing);
        ++f.in.pd.hard_resets; f.in.pd.verifying = false; f.in.pd.state = pd::SinkState::Failed;
        f.in.vbus_mv = 0; f.tick(r, 500);
        CHECK_EQ(r.state() != ct::State::Unsafe, true);
        f.in.vbus_mv = 5000; f.tick(r, 3000);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.reason() != ct::Reason::Lost, true);
    }
    {   // verification over without a result (no Hard Reset allowed): the old 8 s window then ends it as Unsafe
        Fake f; ct::Runner r(f); at_9v(f, r);
        f.tick(r, 20000); CHECK_EQ(r.state(), ct::State::Releasing);
        f.in.pd.verifying = false; f.in.pd.state = pd::SinkState::Failed;
        f.tick(r, 1000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    }
}
// Unsafe is acknowledged by the unplug: VBUS absent (under 1 V) for kUnsafeGoneMs ends it (Stopped, a new run may start). VBUS present
// and outside vSafe5V never does, and a dark blip shorter than the debounce does not either (GaN3 65W, 2026-11-08: unplug and replug
// left "unsafe" until a reboot).
static void test_unsafe_clears_when_vbus_is_gone_for_the_debounce() {
    auto unsafe_at_9v = [](Fake& f, ct::Runner& r) {
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        f.release_ok = false; r.cancel(f.in); f.tick(r, 9000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    };
    {   // unplugged: 0 V for the debounce
        Fake f; ct::Runner r(f); unsafe_at_9v(f, r);
        f.in.vbus_mv = 0;
        f.tick(r, ct::kUnsafeGoneMs - 300); CHECK_EQ(r.state(), ct::State::Unsafe);
        f.tick(r, 600);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.busy(), false);
        f.in.vbus_mv = 5000; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    }
    {   // a blip of darkness shorter than the debounce, then 7 V: still unsafe
        Fake f; ct::Runner r(f); unsafe_at_9v(f, r);
        f.in.vbus_mv = 0; f.tick(r, ct::kUnsafeGoneMs - 400);
        f.in.vbus_mv = 7000; f.tick(r, 5000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
        f.in.vbus_mv = 0; f.tick(r, ct::kUnsafeGoneMs - 400);   // the debounce restarts: the earlier dark time does not add up
        CHECK_EQ(r.state(), ct::State::Unsafe);
    }
    {   // present and outside vSafe5V: stays
        Fake f; ct::Runner r(f); unsafe_at_9v(f, r);
        f.in.vbus_mv = 7000; f.tick(r, 20000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
        CHECK_EQ(r.busy(), true);
    }
}
// Unsafe protects the user from a source left above vSafe5V. A failed 5 V release with VBUS under vSafe5V (REMAX 10K USB-A,
// 2026-11-08: the port drops to a 2.05 V standby after the reset) holds no elevated voltage: it ends as a lost source, not as
// "unplug; verify measured 5 V" forever (the unplug clear only looked for VBUS under 1 V).
static void test_failed_release_at_low_vbus_is_a_lost_source_not_unsafe() {
    for (int mv : {2050, 1200, 4749}) {
        Fake f; ct::Runner r(f);
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        f.release_ok = false; r.cancel(f.in);
        f.in.vbus_mv = mv; f.in.pd.state = pd::SinkState::Idle; f.in.pd.held = false;
        f.tick(r, 9000);
        CHECK_EQ(r.state() == ct::State::Unsafe, false);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.busy(), false);
    }
    for (int mv : {5501, 7000, 9000}) {   // stuck above vSafe5V: still unsafe
        Fake f; ct::Runner r(f);
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        f.release_ok = false; r.cancel(f.in);
        f.in.vbus_mv = mv;
        f.tick(r, 9000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    }
}
// Unsafe entered with the source high, then the source falls to a standby level under vSafe5V and stays there: the unplug
// clear accepts any VBUS under vSafe5V, not only a dark port.
static void test_unsafe_clears_when_vbus_stays_under_vsafe5() {
    auto unsafe_at_9v = [](Fake& f, ct::Runner& r) {
        r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
        f.release_ok = false; r.cancel(f.in); f.tick(r, 9000);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    };
    {
        Fake f; ct::Runner r(f); unsafe_at_9v(f, r);
        f.in.vbus_mv = 2050;
        f.tick(r, ct::kUnsafeGoneMs - 300); CHECK_EQ(r.state(), ct::State::Unsafe);
        f.tick(r, 600);
        CHECK_EQ(r.state(), ct::State::Stopped);
    }
    {   // bouncing back above the low end restarts the debounce
        Fake f; ct::Runner r(f); unsafe_at_9v(f, r);
        f.in.vbus_mv = 2050; f.tick(r, ct::kUnsafeGoneMs - 400);
        f.in.vbus_mv = 9000; f.tick(r, 2000);
        f.in.vbus_mv = 2050; f.tick(r, ct::kUnsafeGoneMs - 400);
        CHECK_EQ(r.state(), ct::State::Unsafe);
    }
}
static void test_faults() {
    for (unsigned mode = 0; mode < 5; ++mode) {   // the 5 V legacy rows pass on one reading and have no hold
        Fake f; f.noise_mv = 25; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);   // not flat: the row has a hold
        run_until(f, r, [&] { return f.pd_requests >= 1; }); f.tick(r, 600);
        if (mode == 0) f.in.inline_load = true;
        if (mode == 1) { ++f.in.session; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Idle; }   // a new attach: the sink starts over
        if (mode == 2) f.in.vbus_mv = -1;
        if (mode == 3) { ++f.in.pd.source_hard_resets; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Idle; }   // as Sink::on_hard_reset_rx
        if (mode == 4) --f.caps.pdos[4].raw;   // current limit dropped on the row's own PDO (the 20 V one runs first)
        if (mode == 5) f.in.vbus_mv = 5501;
        f.tick(r, 100);
        // A source loss or hard reset mid-row costs one retry of the row (see the hard-reset tests); everything else fails it.
        // mode 4 is the exception (user decision 2026-11-09): a fixed offer whose current drops keeps its row - the row in
        // flight runs on at the new, lower current word, not withdrawn (only a voltage no longer offered is), not failed.
        CHECK_EQ(r.steps()[0].verdict,
                 (mode == 1 || mode == 3) ? ct::Verdict::Pending : mode == 4 ? ct::Verdict::Running : ct::Verdict::Fail);
        if (mode == 4) {
            CHECK_EQ(int(r.steps()[0].reason), int(ct::Reason::None));
            CHECK_EQ(pd::decode_pdo(r.steps()[0].pdo).max_ma, 3240u);   // the word was refreshed to the lower current
        }
        CHECK_EQ(f.releases > 0, mode != 1 && mode != 3 && mode != 4);
    }
}
// The HID-cable loop 5 V lock (k2/core/loop_guard.hpp): a run never starts (ahead of the confirm, so the screen names the lock
// first), and a lock that appears mid-run fails the row in flight, hands the contract back and ends the run with the reason.
static void test_loop_lock_refuses_and_aborts() {
    {
        Fake f; ct::Runner r(f);
        f.in.loop_lock = true;
        CHECK_EQ(r.start(f.caps, kPd, f.in, false), ct::Reason::Loop);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::Loop);
        CHECK_EQ(ct::Runner::preview(f.caps, kPd, f.in).refusal, ct::Reason::Loop);
        CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
        CHECK_STR(ct::name(ct::Reason::Loop), "HID-cable loop: 5V lock");
        CHECK_STR(ct::refusal_words(ct::Reason::Loop), "HID-cable loop: 5V lock");
    }
    {   // mid-row
        Fake f; f.noise_mv = 25; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        run_until(f, r, [&] { return f.pd_requests >= 1; }); f.tick(r, 600);
        const int requests = f.pd_requests;
        f.in.loop_lock = true;
        f.tick(r, 100);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
        CHECK_EQ(int(r.steps()[0].reason), int(ct::Reason::Loop));
        CHECK_EQ(f.releases > 0, true);
        f.tick(r, 20000);
        CHECK_EQ(r.busy(), false);
        CHECK_EQ(int(r.reason()), int(ct::Reason::Loop));
        CHECK_EQ(f.pd_requests, requests);   // no row after the lock
    }
    {   // in the Baseline (5 V, before the first row): the run ends without a row
        Fake f; f.in.vbus_mv = 5100; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        r.hold(true); f.tick(r, 200);
        f.in.loop_lock = true;
        r.hold(false); f.tick(r, 20000);
        CHECK_EQ(r.busy(), false);
        CHECK_EQ(int(r.reason()), int(ct::Reason::Loop));
        CHECK_EQ(f.pd_requests + f.fc_requests, 0);
    }
}
static void test_timeouts_and_skips() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    run_until(f, r, [&] { return f.pd_requests >= 1; });
    f.in.pd.state = pd::SinkState::Requesting; f.tick(r, 12500);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[0].reason, ct::Reason::Timeout);
    Fake limited; limited.in.cap_mv = 15000; ct::Runner lr(limited);
    lr.start(limited.caps, kPd, limited.in, true);
    bool skipped20 = false, cappedPps = false;
    for (const auto& s : lr.steps()) {
        if (s.pos == 5) skipped20 = s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::OverCap;
        if (s.pos == 7 && s.mv == 15000) cappedPps = true;
        if (s.verdict == ct::Verdict::Pending) CHECK_EQ(s.mv <= 15000, true);
    }
    CHECK_EQ(skipped20, true); CHECK_EQ(cappedPps, true);
}
// A D+/D- row closes on its evidence (Runner::legacy_proven): the 5 V row 100 ms after the handshake when VBUS never moved, a raised row
// after 250 ms when its last 100 ms are flat. Anything else keeps the whole kLegacyHoldMs.
static void test_a_legacy_row_closes_on_its_evidence() {
    enum Case { Flat, Noisy, Moved, Climbing, AfterCut };
    auto hold = [](Case c, int mv) {   // ms from the row's request to its pass
        Fake f; f.caps = {}; f.step_ms = 20; ct::Runner r(f);
        if (c == Noisy) f.noise_mv = 15;
        if (c == AfterCut) { f.cut_on_requests = {1}; f.cut_delay_ms = 40; }   // the first row is the cut's casualty and passes at its retry
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Qc2)}, f.in, true), ct::Reason::None);
        const size_t row = mv == 5000 ? 0 : 1;
        uint32_t t0 = 0;
        for (unsigned n = 0; n < 60000 && r.steps()[row].verdict != ct::Verdict::Pass; n += 20) {
            const bool running = r.index() == row && r.steps()[row].verdict == ct::Verdict::Running;
            if (running && !t0) t0 = f.in.now;
            if (!running) t0 = 0;
            if (running && c == Moved) f.in.vbus_mv = 5150;
            if (running && c == Climbing) f.in.vbus_mv = std::min(9000, 8700 + int(f.in.now - t0));   // in the band, still rising for 300 ms
            f.tick(r, 20);
        }
        CHECK_EQ(int(r.steps()[row].verdict), int(ct::Verdict::Pass));
        if (c == Climbing) CHECK_EQ(int(r.steps()[row].measured_mv), 9000);   // never a level read on the way up
        return f.in.now - t0;
    };
    const auto shorter = [](uint32_t ms, uint32_t want) { return ms >= want && ms <= want + 80; };
    CHECK_EQ(shorter(hold(Flat, 5000), ct::kLegacyHold5vMs), true);
    CHECK_EQ(shorter(hold(Flat, 9000), ct::kLegacyHoldRaisedMs), true);
    CHECK_EQ(hold(Moved, 5000) >= ct::kLegacyHoldMs, true);
    CHECK_EQ(hold(Noisy, 9000) >= ct::kLegacyHoldMs, true);
    CHECK_EQ(hold(Climbing, 9000) >= 380u, true);
    CHECK_EQ(hold(AfterCut, 5000) >= ct::kLegacyHoldMs, true);   // a port that cut its output in this run
    CHECK_EQ(hold(AfterCut, 9000) >= ct::kLegacyHoldMs, true);
}
// A PD row closes on its evidence (Runner::pd_proven) kPdFlatMs after the band's stable start. What is not proven takes the whole way: an
// output that slews behind an early PS_RDY, ripples (burst mode at 20 V) or sits on a plateau beside its level, a PS_RDY that never came, a
// new list, a level under 5 V. Each case runs twice, the second time with the rule off (a HoldMs knob above its default): the verdict and the
// measured level are the same. A slewing output closes only behind its slew; a dip out of the band starts the clock over, no more.
static void low_pps_caps(Fake&);
static void test_a_pd_row_closes_on_its_evidence() {
    enum Case { Flat, Dip, Ripple, EarlyPsRdy, Plateau, Inferred, NewList, Low };
    for (const Case c : {Flat, Dip, Ripple, EarlyPsRdy, Plateau, Inferred, NewList, Low}) {
        uint32_t took[2] = {}, post[2] = {}; int level[2] = {}; ct::Verdict verdict[2] = {};
        for (const int full : {0, 1}) {
            Fake f; f.step_ms = 5;   // a fast loop: 300 ms is counted, not a number of samples
            if (full) CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), ct::kLegacyHoldMs + 100), true);
            if (c == Low) low_pps_caps(f);
            if (c == Inferred) f.ps_rdy_inferred_fake = true;
            ct::Runner r(f);
            CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
            const unsigned mv = c == Ripple ? 20000u : 9000u;
            const auto want = [&](const ct::Step& s) { return s.group == ct::Group::Pd && (c == Low ? s.mv < 5000 : s.mv == mv && s.algorithm == A::Pd3Fixed); };
            const auto asked = [&] { return r.steps()[r.index()].verdict == ct::Verdict::Running && want(r.steps()[r.index()]); };
            for (unsigned n = 0; n < 200000 && !asked(); n += 5) f.tick(r, 5);
            CHECK_EQ(asked(), true);
            const size_t row = r.index(); const uint32_t t0 = f.in.now;
            for (unsigned n = 0; n < 5000 && r.steps()[row].verdict == ct::Verdict::Running; n += 5) {
                if (c == Dip) f.in.vbus_mv = n >= 200 && n < 220 ? 7500 : 9000;                // past the gross limit
                if (c == Ripple) f.in.vbus_mv = n / 20 % 2 ? 20650 : 19350;                    // no load, 25 Hz: the band is judged on the mean
                if (c == EarlyPsRdy) f.in.vbus_mv = std::min(9000, 7000 + int(n) * 2);         // Ready from the start, 1 s of slew behind it
                if (c == Plateau) f.in.vbus_mv = 9090;                                         // flat, in the band, 90 mV off
                if (c == NewList && n == 100) f.caps.pdos[4] = pd::decode_pdo(((20000u / 50) << 10) | 300);
                f.tick(r, 5);
            }
            took[full] = f.in.now - t0; verdict[full] = r.steps()[row].verdict; level[full] = int(r.steps()[row].measured_mv);
            CHECK_EQ(f.posts.empty(), false);
            if (!f.posts.empty()) post[full] = f.posts.back();
        }
        CHECK_EQ(int(verdict[0]), int(ct::Verdict::Pass)); CHECK_EQ(int(verdict[0]), int(verdict[1]));
        CHECK_EQ(std::abs(level[0] - level[1]) <= 10, true);
        CHECK_EQ(post[1], ct::progcheck::kPostMs);
        const bool early = c == Flat || c == Dip || c == EarlyPsRdy;
        CHECK_EQ(post[0], early ? ct::progcheck::kPostProvenMs : ct::progcheck::kPostMs);
        if (!early) { CHECK_EQ(level[0], level[1]); CHECK_EQ(took[0], took[1]); continue; }
        const uint32_t moved = c == Dip ? 220 : c == EarlyPsRdy ? 990 : 0;
        CHECK_EQ(took[0] >= moved + ct::kPdFlatMs - 5 && took[0] <= moved + ct::kPdFlatMs + 25, true);
        CHECK_EQ(took[1] > took[0], true);
    }
    ct::legacy_tune_reset();
}
// Between two PD rows VBUS settles at 5 V for kPdBackMs once the 5 V contract's PS_RDY came (Runner::back_at_5v); everything else keeps 500 ms.
static void test_the_way_back_to_5v_between_pd_rows() {
    enum Case { Ready, Slow, NoPsRdy, Dip, NewList, Reset };
    for (const Case c : {Ready, Slow, NoPsRdy, Dip, NewList, Reset}) {
        Fake f; f.step_ms = 20; f.release_ps_rdy = true; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        // the release behind the 9 V row, with the 12 V row still to come
        const auto nine = [&] { return r.state() == ct::State::Releasing && r.steps()[r.index()].mv == 9000 && r.steps()[r.index()].verdict == ct::Verdict::Pass; };
        for (unsigned n = 0; n < 200000 && !nine(); n += 20) f.tick(r, 20);
        CHECK_EQ(nine(), true);
        const uint32_t t0 = f.in.now;
        if (c == Slow) {   // the output takes 220 ms down, so the runner asks for the release a second time before it is over
            f.in.vbus_mv = 7000; f.in.pd.state = pd::SinkState::Transition; f.tick(r, 220);
            f.in.vbus_mv = 5000; f.in.pd.state = pd::SinkState::Ready; f.in.pd.back_at = f.in.now;
        }
        if (c == NoPsRdy) f.in.pd.back_at = t0 - 900;
        if (c == NewList) f.caps.pdos[4] = pd::decode_pdo(((20000u / 50) << 10) | 300);
        if (c == Reset) ++f.in.pd.source_hard_resets;
        f.tick(r, 60);
        if (c == Dip) { f.in.vbus_mv = 4600; f.tick(r, 20); f.in.vbus_mv = 5000; }
        for (unsigned n = 0; n < 10000 && r.state() == ct::State::Releasing; n += 20) f.tick(r, 20);
        const uint32_t took = f.in.now - t0;
        const uint32_t down = c == Slow ? 220 : 0;
        if (c == Ready || c == Slow) CHECK_EQ(took >= down + ct::kPdBackMs && took <= down + ct::kPdBackMs + 60, true);
        else CHECK_EQ(took >= 480, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        if (c != Reset && c != NewList) CHECK_EQ(only_pass_or_skip(r), true);
    }
}
// The same way back with the real sink's status: its release stamps the 5 V PS_RDY (SinkStatus::back_at), and every SPR row that
// follows another one asks kPdBackMs behind it. (With a hand-set stamp the rule passed here and never took effect on a K2.)
static void test_the_way_back_with_the_real_sink() {
    Fake f; f.step_ms = 5;
    pd::Sink sink; sink.bind(&f.caps); sink.set_cap_mv(36000); sink.set_proactive_discover(false);
    f.real = &sink;
    ct::Runner r(f);
    sink.trigger({1, 0, 0}, f.in.now);
    f.tick(r, 1000);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.back_times.clear(); f.req_times.clear();
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(only_pass_or_skip(r), true);
    unsigned raised = 0, flat = 0;   // the gaps behind a raised row, and behind a 5 V PPS row
    for (size_t i = 1; i < f.req_times.size(); ++i) for (const uint32_t b : f.back_times) {
        if (b <= f.req_times[i - 1] || b >= f.req_times[i]) continue;
        const uint32_t gap = f.req_times[i] - b;
        if (f.choices[i - 1].mv == 5000) { if (f.choices[i - 1].pos > 1 && b - f.req_times[i - 1] > 300) { ++flat; CHECK_EQ(gap >= ct::kPdBackMs && gap <= ct::kPdBackMs + 40, true); } continue; }
        ++raised;
        CHECK_EQ(gap >= ct::kPdBackMs && gap <= ct::kPdBackMs + 40, true);
    }
    CHECK_EQ(raised >= 4, true); CHECK_EQ(flat >= 1, true);
}
// An EPR row behind an SPR one enters kPdBackMs after the 5 V PS_RDY. The source that refuses that entry, says nothing or resets is asked once more behind
// the wait a row has without the rule, and every later entry of the run has that wait. The rows read what they read when no entry is early
// (full, no PS_RDY stamps): a source that refuses for good, or resets every time, too.
static Fake epr_run_fake();
static void test_an_early_epr_entry_that_fails_leaves_no_trace() {
    using E = Fake::RowEntry;
    struct Case { std::vector<E> early, full; bool off; uint32_t wait; };
    const Case cases[] = {
        {{}, {}, false, 0},
        {{E::Refused, E::Ok}, {}, true, 500},
        {{E::Silent}, {}, true, 500},
        {{E::Reset}, {}, true, ct::kEprSettleMs},
        {{E::Refused}, {E::Refused}, true, 500},                                                                  // for good
        {{E::Reset, E::Reset}, {E::Reset}, true, ct::kEprSettleMs},                                               // the second result has today's retries
        {{E::Reset, E::Reset, E::Reset, E::Reset}, {E::Reset, E::Reset, E::Reset}, true, ct::kEprSettleMs},
    };
    for (const Case& c : cases) {
        std::vector<ct::Step> rows[2];
        for (const int full : {0, 1}) {
            Fake f = epr_run_fake(); f.step_ms = 20; f.release_ps_rdy = !full; f.no_stamps = full; f.row_entries = full ? c.full : c.early;
            ct::Runner r(f);
            CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr) | ct::bit(A::Pps) | ct::bit(A::EprAvs)}, f.in, true), ct::Reason::None);
            std::vector<uint32_t> gaps;   // each EPR row's entry: ms since VBUS came back to 5 V
            uint32_t back = 0; size_t seen = 0;
            for (unsigned n = 0; n < 900000 && r.state() != ct::State::Done; n += 20) {
                const bool low = f.in.vbus_mv == 5000 && !f.in.pd.held && !f.in.pd.epr_mode;
                if (!low) back = 0; else if (!back) back = f.in.now;
                const uint32_t b = back;
                f.tick(r, 20);
                if (f.entry_times.size() > seen) {
                    seen = f.entry_times.size();
                    if (f.choices.back().pos >= 8) gaps.push_back(b ? f.entry_times.back() - b : 0);
                }
            }
            CHECK_EQ(r.state(), ct::State::Done);
            rows[full].assign(r.steps().begin(), r.steps().end());
            CHECK_EQ(gaps.size() >= 2, true);
            if (gaps.size() < 2) continue;
            if (full) { for (const uint32_t g : gaps) CHECK_EQ(g >= 460, true); continue; }
            CHECK_EQ(gaps[0] >= ct::kPdBackMs - 20 && gaps[0] <= ct::kPdBackMs + 60, true);
            if (!c.off) {   // the first entry is behind the fixed 5 V row (its own PS_RDY), the last behind the 5 V PPS row; the second behind an EPR exit without a second PS_RDY
                CHECK_EQ(gaps.size(), size_t(3)); CHECK_EQ(gaps[1] >= 460, true); CHECK_EQ(gaps.back() <= ct::kPdBackMs + 60, true);
                continue;
            }
            for (size_t n = 1; n < gaps.size(); ++n) CHECK_EQ(gaps[n] >= (n == 1 ? c.wait - 40 : 460u), true);
        }
        CHECK_EQ(rows[0].size(), rows[1].size());
        for (size_t n = 0; n < std::min(rows[0].size(), rows[1].size()); ++n) {
            const ct::Step &a = rows[0][n], &b = rows[1][n];
            CHECK_EQ(a.mv, b.mv); CHECK_EQ(int(a.verdict), int(b.verdict)); CHECK_EQ(int(a.reason), int(b.reason));
            CHECK_EQ(a.detail, b.detail); CHECK_EQ(a.tries, b.tries); CHECK_EQ(a.ma, b.ma); CHECK_EQ(a.measured_mv, b.measured_mv);
        }
    }
}
// Behind the fixed 5 V row the release asks for nothing: the row's own PS_RDY is the evidence, in front of an EPR entry only. An inferred PS_RDY, a dip
// and an SPR row next keep the 500 ms.
static void test_an_epr_entry_behind_the_fixed_5v_row() {
    enum Case { Ready, Inferred, Dip, SprNext };
    for (const Case c : {Ready, Inferred, Dip, SprNext}) {
        Fake f = epr_run_fake(); f.step_ms = 20; f.release_ps_rdy = true; f.ps_rdy_inferred_fake = c == Inferred;
        ct::Runner r(f);
        const uint32_t next = c == SprNext ? ct::bit(A::Pps) : ct::bit(A::Epr);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | next}, f.in, true), ct::Reason::None);
        const auto five = [&] { const auto& s = r.steps()[r.index()]; return r.state() == ct::State::Releasing && s.algorithm == A::Pd3Fixed && s.mv == 5000 && s.verdict == ct::Verdict::Pass; };
        for (unsigned n = 0; n < 200000 && !five(); n += 20) f.tick(r, 20);
        CHECK_EQ(five(), true);
        const uint32_t t0 = f.in.now; const size_t asks = f.req_times.size();
        f.tick(r, 40);
        if (c == Dip) { f.in.vbus_mv = 4600; f.tick(r, 20); f.in.vbus_mv = 5000; }
        for (unsigned n = 0; n < 10000 && f.req_times.size() == asks; n += 20) f.tick(r, 20);
        CHECK_EQ(f.req_times.size() > asks, true);
        if (f.req_times.size() <= asks) continue;
        const uint32_t took = f.req_times[asks] - t0;
        CHECK_EQ(f.choices[asks].pos >= 8, c != SprNext);
        if (c == Ready) CHECK_EQ(took >= ct::kPdBackMs - 20 && took <= ct::kPdBackMs + 40, true);
        else CHECK_EQ(took >= 480, true);
    }
}
// Behind our own EPR exit the first PS_RDY proves nothing (the source has yet to give its SPR list again); the PS_RDY of the contract on that list lets the
// next row ask kPdBackMs behind it. An ask refused, unanswered or reset on is made once more behind the whole wait, leaves nothing on its row,
// and every later row behind an exit has the whole wait. Without the second PS_RDY, with a dip or with another list: the whole wait, as before.
static void test_the_way_back_behind_an_epr_exit() {
    using E = Fake::RowEntry;
    enum Ev { Rdy, NoRdy, Dip, List, Late };
    struct Case { Ev ev; std::vector<E> early, full; uint32_t second; };   // second: the least wait of the second ask (0 = no miss)
    const Case cases[] = {
        {Rdy, {}, {}, 0}, {NoRdy, {}, {}, 0}, {Dip, {}, {}, 0}, {List, {}, {}, 0}, {Late, {}, {}, 0},   // Late: the list comes 200 ms behind the exit's own PS_RDY
        {Rdy, {E::Refused}, {}, 500}, {Rdy, {E::Silent}, {}, 500}, {Rdy, {E::Reset}, {}, 500},
        {Rdy, {E::Refused, E::Refused, E::Refused}, {E::Refused, E::Refused}, 500},   // for good: the maximum, then 1 A
        {Rdy, {E::Reset, E::Reset}, {E::Reset}, 500}, {Rdy, {E::Reset, E::Reset, E::Reset}, {E::Reset, E::Reset}, 500},
    };
    constexpr uint32_t kRdy = 80;
    for (const Case& c : cases) {
        std::vector<ct::Step> rows[2];
        for (const int full : {0, 1}) {
            if (full && c.ev != Rdy) continue;
            Fake f = epr_run_fake(); f.step_ms = 20; f.release_ps_rdy = true; f.exit_rdy_ms = full || c.ev == NoRdy ? 0 : kRdy;
            f.entry_resets_base = 1;   // the settle behind it makes the SPR list a known one (Runner::known_return) before the first exit
            if (c.ev == Late) { f.exit_list_ms = 200; f.pd_slew_ms = 1500; }   // rows long enough for the EPR list to be a settled one
            f.exit_asks = full ? c.full : c.early;
            ct::Runner r(f);
            CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr) | ct::bit(A::Pps) | ct::bit(A::EprAvs)}, f.in, true), ct::Reason::None);
            std::vector<uint32_t> gaps; uint32_t back = 0; size_t seen = 0; bool was = false; int shake = 0;
            for (unsigned n = 0; n < 900000 && r.state() != ct::State::Done; n += 20) {
                if (was && !f.in.pd.epr_mode && f.exited && c.ev == Dip) shake = 6;
                if (was && !f.in.pd.epr_mode && f.exited && c.ev == List) f.caps.pdos[4] = pd::decode_pdo(f.caps.pdos[4].raw ^ 2);
                was = f.in.pd.epr_mode;
                if (shake && --shake == 1) f.in.vbus_mv = 4600; else if (shake == 0 && f.in.vbus_mv == 4600) f.in.vbus_mv = 5000;
                const bool low = pd::is_vsafe5(f.in.vbus_mv) && !f.in.pd.held && !f.in.pd.epr_mode;
                if (!low) back = 0; else if (!back) back = f.in.now;
                const uint32_t b = back;   // the source's 5 V, before its PS_RDY
                f.tick(r, 20);
                if (f.exit_times.size() > seen) { seen = f.exit_times.size(); gaps.push_back(b ? f.exit_times.back() - b : 0); }
            }
            CHECK_EQ(r.state(), ct::State::Done);
            rows[full].assign(r.steps().begin(), r.steps().end());
            CHECK_EQ(gaps.size() >= 2, true);
            if (gaps.size() < 2) continue;
            if (c.ev == Late) { for (const uint32_t g : gaps) CHECK_EQ(g >= 200 + kRdy + ct::kPdBackMs - 40 && g <= 200 + kRdy + ct::kPdBackMs + 60, true); continue; }
            if (full || c.ev != Rdy) { for (const uint32_t g : gaps) CHECK_EQ(g >= 460, true); continue; }
            CHECK_EQ(gaps[0] >= kRdy + ct::kPdBackMs - 40 && gaps[0] <= kRdy + ct::kPdBackMs + 60, true);
            for (size_t n = 1; n < gaps.size(); ++n)
                CHECK_EQ(c.second ? gaps[n] >= 460 : gaps[n] <= kRdy + ct::kPdBackMs + 60, true);
        }
        if (c.ev != Rdy) continue;
        CHECK_EQ(rows[0].size(), rows[1].size());
        for (size_t n = 0; n < std::min(rows[0].size(), rows[1].size()); ++n) {
            const ct::Step &a = rows[0][n], &b = rows[1][n];
            CHECK_EQ(a.mv, b.mv); CHECK_EQ(int(a.verdict), int(b.verdict)); CHECK_EQ(int(a.reason), int(b.reason));
            CHECK_EQ(a.detail, b.detail); CHECK_EQ(a.tries, b.tries); CHECK_EQ(a.ma, b.ma); CHECK_EQ(a.measured_mv, b.measured_mv);
        }
    }
}
// A PD row's hold: kHoldMs behind an output that still moves (noise_mv), closed 300 ms into a flat level (Runner::pd_proven).
// The run's last QC session: no unit follows, so its release waits kLastBackMs of 5 V before the exit. A dip, an FCP level in the same attach,
// another protocol and a unit still to come keep the 500 ms.
static void test_the_last_qc_release_is_short() {
    enum { Last, Dip, AfterFcp, Ufcs, NotLast, Cases };
    for (int k = 0; k < Cases; ++k) {
        Fake f; f.step_ms = 20;
        ct::Runner r(f);
        const ct::Unit u = k == Ufcs ? ct::Unit::Ufcs : ct::Unit::Qc2;
        const auto units = k == AfterFcp ? std::vector{ct::Unit::Fcp, u} : k == NotLast ? std::vector{u, ct::Unit::Pd} : std::vector{u};
        ct::Options o = {.selected = (k == Ufcs ? ct::bit(A::Ufcs) : ct::bit(A::Qc2)) | (k == AfterFcp ? ct::bit(A::Fcp) : 0u) | (k == NotLast ? ct::bit(A::Pd3Fixed) : 0u)};
        o.units = {}; for (const auto x : units) o.units.u[o.units.n++] = x;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const auto last_release = [&] {
            for (const auto& s : r.steps()) if (s.group != ct::Group::Pd && (s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running)) return false;
            return r.state() == ct::State::Releasing;
        };
        CHECK_EQ(run_until(f, r, last_release, 200000), true);
        const uint32_t t0 = f.in.now;
        if (k == Dip) { f.tick(r, 60); f.in.vbus_mv = 4600; f.tick(r, 20); f.in.vbus_mv = 5000; }
        while (r.state() == ct::State::Releasing && f.in.now - t0 < 5000) f.tick(r, 20);
        const uint32_t took = f.in.now - t0;
        CHECK_EQ(k == Last ? took >= ct::kLastBackMs - 20 && took <= ct::kLastBackMs + 100 : took >= 400, true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        if (k != Last && took < 400) std::printf("last release case %d: %u ms\n", k, unsigned(took));
    }
}
static void test_one_second_holds() {
    for (unsigned mode = 0; mode < 6; ++mode) for (const bool flat : {false, true}) {
        Fake f; if (!flat) f.noise_mv = 25;
        if (mode >= 4 && flat) continue;
        A algorithm = A::Pd3Fixed;
        if (mode == 0) f.caps.num_pdos = 1;
        if (mode == 1) algorithm = A::Pps;
        if (mode == 2 || mode == 3) {
            f.caps.epr = true; f.caps.num_pdos = 8;
            f.caps.pdos[7] = mode == 2 ? pd::decode_pdo((560u << 10) | 300) :
                pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
            algorithm = mode == 2 ? A::Epr : A::EprAvs;
        }
        if (mode >= 4) {
            f.caps = {};
            algorithm = A::Afc;
        }
        ct::Runner r(f);
        const ct::Options options{.selected = ct::bit(algorithm)};
        const auto preview = ct::Runner::preview(f.caps, options, f.in);
        if (mode >= 4)   // a raised D+/D- row: its hold + 600 ms; the unit's attach, its first wait and its handshake
            CHECK_EQ(preview.estimate_ms, 500 + preview.runnable * (ct::kLegacyHoldRaisedMs + 600) + 1500 + ct::kLegacyFirstWaitMs + 700);
        else CHECK_EQ(preview.estimate_ms, 500 + preview.runnable * 850 + ct::kEstPdUnitMs);   // a PD row: 300 ms flat + 550; plus one detach and attach for the unit
        CHECK_EQ(r.start(f.caps, options, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Running; }), true);
        // A D+/D- row's hold (kLegacyHoldMs) is over once its band has held: it passes at the first poll of the hold.
        f.tick(r, mode >= 4 ? ct::kLegacyHoldMs + 100 : flat ? 300 : 1000);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Running);
        if (mode >= 4) { f.tick(r, 100); CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass); continue; }
        f.in.now += 99; r.poll(f.in, f.caps);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Running);
        ++f.in.now; r.poll(f.in, f.caps);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    }
}
// A poll between two UI ticks (Input::between): it ends a wait on the reading that ends it, judges nothing and adds no sample.
static void between(Fake& f, ct::Runner& r, unsigned ms, int vbus = -2) {
    f.in.now += ms;
    ct::Input in = f.in; in.between = true;
    if (vbus != -2) in.vbus_mv = vbus;
    r.poll(in, f.caps);
}
static void test_a_poll_between_ticks_ends_a_hold_and_fails_nothing() {
    Fake f; f.step_ms = 20; ct::Runner r(f);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), ct::kLegacyHoldMs + 100), true);   // a PD row holds, it does not close on its evidence
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
    CHECK_EQ(r.state(), ct::State::Baseline);
    between(f, r, 5, 9000); between(f, r, 5, 0);   // off 5 V between ticks: no verdict
    CHECK_EQ(r.state(), ct::State::Baseline);
    for (unsigned n = 0; n < 20000 && r.state() != ct::State::Holding; n += 20) f.tick(r, 20);
    CHECK_EQ(r.state(), ct::State::Holding);
    const size_t row = r.index();
    const int level = f.in.vbus_mv;
    // Gone, over the limit, out of band, not ready: none of it fails the row between ticks.
    between(f, r, 1, 0); between(f, r, 1, 60000); between(f, r, 1, 4000);
    const auto pd = f.in.pd; f.in.pd.state = pd::SinkState::Transition; between(f, r, 1); f.in.pd = pd;
    CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Running); CHECK_EQ(r.state(), ct::State::Holding);
    between(f, r, r.hold_left_ms(f.in.now) - 1);
    CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Running);
    between(f, r, 1);   // the hold is over on this very millisecond
    CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Pass);
    CHECK_EQ(int(r.steps()[row].measured_mv), level);
    ct::legacy_tune_reset();
}
// A PD row closed on its evidence (pd_proven) counts and closes on the ticks alone: no reading between them enters or breaks its window.
static void test_a_proven_pd_row_ignores_the_polls_between_ticks() {
    uint32_t closed[2] = {};
    for (const bool mid : {false, true}) {
        Fake f; f.step_ms = 20; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
        const auto row = [&] { return r.index() < r.steps().size() && r.steps()[r.index()].mv == 9000 && r.state() == ct::State::Requesting; };
        for (unsigned n = 0; n < 60000 && !row(); n += 20) f.tick(r, 20);
        const size_t at = r.index();
        const uint32_t t0 = f.in.now;
        for (unsigned n = 0; n < 200 && r.steps()[at].verdict == ct::Verdict::Running; ++n) {
            if (mid) { between(f, r, 10, 9000 + ct::kPdFlatMv + 5); f.step_ms = 10; f.tick(r, 10); } else f.tick(r, 20);
        }
        CHECK_EQ(r.steps()[at].verdict, ct::Verdict::Pass); CHECK_EQ(int(r.steps()[at].measured_mv), 9000);
        closed[mid] = f.in.now - t0;
    }
    CHECK_EQ(closed[1] <= closed[0], true);
}
// The evidence closes (legacy_proven, sweep_settled) take their window from the ticks' samples alone; a poll between two ticks
// recognises it, holding its own reading against the same band.
static void test_a_raised_row_is_proven_between_ticks_only_on_a_flat_reading() {
    uint32_t held = 0;   // the tick on which ticks alone prove it (the first one kLegacyHoldRaisedMs into the window)
    for (const int bump : {-1, 0, ct::kLegacyFlatMv + 10}) {
        Fake f; f.caps = {}; f.step_ms = 20; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Qc2)}, f.in, true), ct::Reason::None);
        const auto proven = [&] { return r.index() == 1 && r.state() == ct::State::Holding; };
        for (unsigned n = 0; n < 60000 && !proven() && !(bump >= 0 && f.in.now + 20 == held); n += 20) f.tick(r, 20);
        if (bump < 0) { CHECK_EQ(proven(), true); held = f.in.now; continue; }
        CHECK_EQ(r.state(), ct::State::Requesting);
        between(f, r, 10, 9000 + bump);   // 250 ms in, half a tick early
        CHECK_EQ(proven(), bump == 0);
    }
}
static ct::Options with_units(uint32_t selected, std::initializer_list<ct::Unit> l);
static fc::Caps scp_caps_of(int min_mv, int max_mv, int min_ma, int max_ma);
static ufcs::Cap ufcs_mode(int pos, int min_mv, int max_mv, int min_ma, int max_ma);
static fc::Caps ufcs_caps_of(std::initializer_list<ufcs::Cap> modes);
static void test_a_sweep_point_closes_between_ticks_on_the_ticks_samples() {
    if (!ct::kQc3Sweep) return;
    for (const int bump : {0, 40}) {
        Fake f; f.caps = {}; f.step_ms = 20; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.index() < r.steps().size() && ct::is_sweep(r.steps()[r.index()]) && f.fc_mvs.size() > 3; }, 120000), true);
        size_t n = f.fc_mvs.size();
        for (unsigned k = 0; k < 100 && f.fc_mvs.size() == n; ++k) f.tick(r, 20);
        n = f.fc_mvs.size();                       // the next point is asked
        f.tick(r, 100);                            // five ticks on it: the window's samples (the first starts it)
        CHECK_EQ(f.fc_mvs.size(), n);
        const int level = f.in.vbus_mv;
        between(f, r, 19);
        CHECK_EQ(f.fc_mvs.size(), n);              // 99 ms: not yet
        between(f, r, 1, level + bump);
        CHECK_EQ(f.fc_mvs.size(), n + (bump ? 0 : 1));
    }
}
// The early window of LegacyKnob::SweepEarly: ten conversions over 60 ms within 3 mV, no drift, the output moved.
static void test_the_early_window_counts_fresh_flat_moved_samples() {
    const auto closes = [](auto mv, unsigned step = ct::kEarlyFreshMs, int from = 5000, int ask = 100) {   // the ms at which it closes, 0 = never in 300
        ct::SweepEarly e; e.ask(from, ask);
        for (uint32_t t = step; t <= 300; t += step) if (e.add(1000 + t, mv(t)) && e.done()) return t;
        return 0u;
    };
    const auto flat = [](uint32_t) { return 5100; };
    CHECK_EQ(closes(flat), 66u);                      // the first sample is the window's start
    CHECK_EQ(closes(flat, 3), 63u);                   // reads 3 ms apart: every second one counts
    CHECK_EQ(closes(flat, 20), 200u);                 // too sparse for ten in 60 ms: ten all the same
    CHECK_EQ(closes(flat, 6, 5100), 0u);              // still at the level it had when the point was asked
    CHECK_EQ(closes(flat, 6, 5049), 66u); CHECK_EQ(closes(flat, 6, 5051), 0u);
    CHECK_EQ(closes(flat, 6, 5100, 0), 66u);          // the same level asked again
    CHECK_EQ(closes([](uint32_t t) { return 5100 + int(t / 6 % 2) * 3; }), 66u);
    CHECK_EQ(closes([](uint32_t t) { return 5100 + int(t / 6 % 2) * 4; }), 0u);
    CHECK_EQ(closes([](uint32_t t) { return t < 36 ? 5100 : 5102; }) > 66u, true);   // inside 3 mV, the halves 2 mV apart
    CHECK_EQ(closes([](uint32_t t) { return 5100 + int(t) / 10; }), 0u);              // a slew of 0.1 V/s
    CHECK_EQ(closes([](uint32_t t) { return t < 60 ? 5060 : 5100; }), 120u);          // the ramp's end starts it over
    {   // the newest 16: a long wait keeps a full window, a drift that is over leaves it
        ct::SweepEarly e; e.ask(5000, 100);
        for (uint32_t t = 0; t < 100; ++t) { e.add(1000 + t * 6, t < 40 ? 5098 : 5100); if (t >= 10 && t < 40) CHECK_EQ(e.done(), true); }
        CHECK_EQ(e.done(), true); CHECK_EQ(e.mean(), 5100); CHECK_EQ(int(e.n), 16); CHECK_EQ(e.last - e.since, 90u);
    }
    ct::SweepEarly e; e.ask(0, 0);
    for (uint32_t t = 0; t < 10; ++t) e.add(t * 7, 5098 + int(t % 2) * 3);
    CHECK_EQ(e.done(), true); CHECK_EQ(e.mean(), 5100);   // 5099.5
    CHECK_EQ(e.holds(5101), true); CHECK_EQ(e.holds(5102), false);
}
// One build, both ways (LegacyKnob::SweepEarly): the same points, verdict and levels, sooner where the output is flat and at the same time
// where it is not. Passes every 6 ms between 20 ms ticks, as ChargerTestSession::pass makes them. On is the default.
static void test_the_sweep_early_knob_closes_flat_points_sooner_and_no_other() {
    enum Case { Flat, Ripple, LateMove };
    static const auto ufcs = ufcs_caps_of({ufcs_mode(1, 5000, 11000, 1000, 3000)});
    static const auto scp = scp_caps_of(5000, 11000, 300, 3000);
    for (const bool is_scp : {false, true}) {
        if (!is_scp && !ct::kUfcsSweep) continue;
        for (const Case c : {Flat, Ripple, LateMove}) {
            uint32_t took[2] = {}; std::vector<int> pts[2]; int worst[2] = {}, min_err[2] = {}, max_err[2] = {}; ct::Step row[2];
            for (const int on : {0, 1}) {
                Fake f; f.caps = {}; f.serve_caps = is_scp ? &scp : &ufcs; ct::Runner r(f);
                CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::SweepEarly), uint32_t(on)), true);
                const auto o = is_scp ? with_units(ct::bit(A::Scp), {ct::Unit::Scp}) : with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs});
                CHECK_EQ(r.start(f.caps, ct::with_level(o, ct::Level::Deep), f.in, true), ct::Reason::None);
                const auto sweeping = [&] { return r.index() < r.steps().size() && ct::is_sweep(r.steps()[r.index()]) && r.state() == ct::State::Requesting; };
                f.step_ms = 20;
                for (unsigned n = 0; n < 900000 && !sweeping(); n += 20) f.tick(r, 20);
                CHECK_EQ(sweeping(), true);
                if (!sweeping()) return;
                const size_t at = r.index();
                const uint32_t t0 = f.in.now;
                size_t asked = f.fc_mvs.size(); uint32_t ask_t = t0; int old = f.in.vbus_mv, now_mv = old;
                const auto level = [&] {   // what the monitor reads now
                    if (f.fc_mvs.size() != asked) { asked = f.fc_mvs.size(); ask_t = f.in.now; old = now_mv; }
                    now_mv = f.fc_mvs.back() + 7;
                    if (c == Ripple) return now_mv + (f.in.now / 6 % 2 ? 4 : -4);
                    return c == LateMove && f.in.now - ask_t < 80 ? old : now_mv;
                };
                while (r.steps()[at].verdict == ct::Verdict::Running && f.in.now - t0 < 200000) {
                    for (unsigned k = 0; k < 3; ++k) { f.in.now += 6; f.in.vbus_mv = level(); between(f, r, 0); }
                    f.in.now += 2; f.in.vbus_mv = level(); r.poll(f.in, f.caps);
                }
                took[on] = f.in.now - t0; row[on] = r.steps()[at];
                pts[on].assign(f.fc_mvs.begin(), f.fc_mvs.end());
                if (is_scp) {
                    const auto* rw = r.sweep_view().find(uint8_t(A::Scp), row[on].pos, ct::sweep_low(row[on]));
                    CHECK_EQ(rw != nullptr, true);
                    if (rw) { worst[on] = rw->sum.worst_err; min_err[on] = rw->sum.min_err; max_err[on] = rw->sum.max_err; }
                }
            }
            ct::legacy_tune_reset();
            std::printf("[sweep-early] %s case %d: %u -> %u ms\n", is_scp ? "scp" : "ufcs", int(c), took[0], took[1]);
            CHECK_EQ(row[0].verdict, ct::Verdict::Pass); CHECK_EQ(int(row[0].verdict), int(row[1].verdict)); CHECK_EQ(int(row[0].reason), int(row[1].reason));
            CHECK_EQ(pts[0] == pts[1], true);
            CHECK_EQ(std::abs(worst[0] - worst[1]) <= 1, true); CHECK_EQ(std::abs(min_err[0] - min_err[1]) <= 1, true); CHECK_EQ(std::abs(max_err[0] - max_err[1]) <= 1, true);
            if (is_scp && c != Ripple) { CHECK_EQ(min_err[1], 7); CHECK_EQ(max_err[1], 7); }
            if (c == Ripple) CHECK_EQ(took[0], took[1]);
            else CHECK_EQ(took[1] < took[0], true);
        }
    }
}
// The window runs from the ask: an output on its level before the grant (Power_Ready, SCP's own proof) closes the point sooner, never before the
// grant. Where it ramps, pauses under the target before or across the grant, or stays off the error of the point before, the levels are those
// of the 100 ms path and nothing closes sooner than 60 ms behind the grant or the last move.
static void test_the_early_window_runs_from_the_ask() {
    enum Case { Quick, AtGrant, Ramp, Pause, LongPause, LateGrant, Dip };
    static const auto scp = scp_caps_of(5000, 11000, 300, 3000);
    static const auto ufcs = ufcs_caps_of({ufcs_mode(1, 5000, 11000, 1000, 3000)});
    for (const bool is_scp : {true, false}) for (const Case c : {Quick, AtGrant, Ramp, Pause, LongPause, LateGrant, Dip}) {
        if (!is_scp && !ct::kUfcsSweep) continue;
        const uint32_t grant = c == LateGrant ? 200 : 60;
        std::vector<int> pts[2]; std::vector<uint32_t> close; int lo[2] = {}, hi[2] = {};
        for (const int on : {0, 1}) {
            Fake f; f.caps = {}; f.serve_caps = is_scp ? &scp : &ufcs; f.step_ms = 20; ct::Runner r(f);
            CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::SweepEarly), uint32_t(on)), true);
            const auto o = is_scp ? with_units(ct::bit(A::Scp), {ct::Unit::Scp}) : with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs});
            CHECK_EQ(r.start(f.caps, ct::with_level(o, ct::Level::Deep), f.in, true), ct::Reason::None);
            const auto sweeping = [&] { return r.index() < r.steps().size() && ct::is_sweep(r.steps()[r.index()]) && r.state() == ct::State::Requesting; };
            CHECK_EQ(run_until(f, r, sweeping, 900000), true);
            if (!sweeping()) return;
            const size_t at = r.index();
            const uint32_t t0 = f.in.now;
            size_t asked = f.fc_mvs.size(); uint32_t ask_t = t0; int from = f.in.vbus_mv, mv = from;
            const auto step = [&](uint32_t ms) {
                f.in.now += ms;
                const uint32_t t = f.in.now - ask_t;
                const int to = f.fc_mvs.back() + 7;
                switch (c) {
                case Ramp: mv = from + (to - from) * int(std::min(t, 150u)) / 150; break;
                case Pause: mv = t < 20 ? from : t < 100 ? from + (to - from) * 7 / 10 : to; break;       // 40 ms past the grant
                case LongPause: mv = t < 20 ? from : t < 118 ? from + (to - from) * 7 / 10 : to; break;  // 98 ms flat, 58 past the grant
                case AtGrant: mv = t < grant ? from : to; break;
                case Dip: mv = t < 20 ? from : t >= 50 && t < 56 ? to - 30 : to; break;
                default: mv = t < 20 ? from : to; break;
                }
                f.in.vbus_mv = mv;
                f.in.fc_state = t < grant ? fc::State::Negotiating : fc::State::Active;
            };
            const auto moved_on = [&] {
                if (f.fc_mvs.size() == asked) return;
                if (on && asked > 1) close.push_back(f.in.now - ask_t);
                asked = f.fc_mvs.size(); ask_t = f.in.now; from = mv;
            };
            while (r.steps()[at].verdict == ct::Verdict::Running && f.in.now - t0 < 200000) {
                for (unsigned k = 0; k < 3 && r.steps()[at].verdict == ct::Verdict::Running; ++k) { step(6); between(f, r, 0); moved_on(); }
                if (r.steps()[at].verdict != ct::Verdict::Running) break;
                step(2); r.poll(f.in, f.caps); moved_on();
            }
            CHECK_EQ(r.steps()[at].verdict, ct::Verdict::Pass);
            pts[on].assign(f.fc_mvs.begin(), f.fc_mvs.end());
            if (is_scp) if (const auto* rw = r.sweep_view().find(uint8_t(A::Scp), r.steps()[at].pos, ct::sweep_low(r.steps()[at]))) { lo[on] = rw->sum.min_err; hi[on] = rw->sum.max_err; }
        }
        ct::legacy_tune_reset();
        CHECK_EQ(pts[0] == pts[1], true);
        CHECK_EQ(close.size() > 20, true);
        if (is_scp) { CHECK_EQ(lo[1], lo[0]); CHECK_EQ(hi[1], hi[0]); CHECK_EQ(lo[0] >= 6 && hi[0] == 7, true); }   // the ramp's first point ends 1 mV short
        if (close.size() <= 20) continue;
        std::sort(close.begin() + 2, close.end());   // the row's first points come from any level
        const uint32_t first = close[2], last = close.back();
        std::printf("[sweep-ask] %s case %d: %u..%u ms\n", is_scp ? "scp" : "ufcs", int(c), first, last);
        const uint32_t flat_at = c == Ramp ? 146 : c == Pause ? 100 : c == LongPause ? 118 : c == AtGrant ? grant : c == Dip ? 56 : 20;
        CHECK_EQ(first >= std::max(grant, flat_at + ct::kEarlySpanMs), true);
        CHECK_EQ(last <= std::max(grant, flat_at + ct::kEarlySpanMs) + 26, true);
    }
}
static void test_the_reading_in_hand_must_lie_in_the_window_band() {
    ct::WalkSteady w;
    for (uint32_t t = 1000; t <= 1040; t += 20) w.add(t, 5000);
    CHECK_EQ(w.tail_steady(1055, 100, ct::kWalkSteadyMv, 5000 + ct::kWalkSteadyMv), true);
    CHECK_EQ(w.tail_steady(1055, 100, ct::kWalkSteadyMv, 5000 + ct::kWalkSteadyMv + 1), false);
    CHECK_EQ(w.tail_steady(1055, 100), true);
    CHECK_EQ(w.count(), 3u);
}
// A held START and the identity question count on ticks alone: core/survey.cpp opens the vendor's turn on its own round.
static void test_a_held_start_and_the_identity_question_wait_for_ticks() {
    { Fake f; f.step_ms = 20; ct::Runner r(f);
      CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true), ct::Reason::None);
      r.hold(true);
      for (unsigned n = 0; n < 200; ++n) between(f, r, 5);
      r.hold(false); f.tick(r, 20);
      CHECK_EQ(r.state(), ct::State::Baseline); }
    Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = 1; f.probe_answer_ms = 60000; f.step_ms = 20; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    for (unsigned n = 0; n < 20000 && !f.probe_starts; n += 20) f.tick(r, 20);
    CHECK_EQ(f.probe_starts, 1);
    f.in.probe_done = true; f.in.vendor_busy = true;
    between(f, r, 5);
    CHECK_EQ(r.vendor_window(), false);
    f.tick(r, 0); f.in.probe_done = true; r.poll(f.in, f.caps);
    CHECK_EQ(r.vendor_window(), true);
}
static void test_qc2_settles_within_two_percent() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc2)}, f.in, true);
    for (unsigned n = 0; n < 150 && f.fc_requests < 2; ++n) f.tick(r, 100);   // the 5 V row asks the engine first, then the 9 V row
    CHECK_EQ(f.fc_requests, 2);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(r.steps()[1].mv, 9000);
    f.in.fc_state = fc::State::Negotiating;
    f.tick(r, 1000);
    CHECK_EQ(r.state(), ct::State::Requesting);
    f.in.fc_state = fc::State::Active;
    f.in.vbus_mv = 8819; f.tick(r, 700);
    CHECK_EQ(r.state(), ct::State::Requesting);
    f.in.vbus_mv = 9271; f.tick(r, 700);
    CHECK_EQ(r.state(), ct::State::Requesting);
    f.in.vbus_mv = 8820; f.tick(r, 500);
    f.in.vbus_mv = 8819; f.tick(r, 100);
    f.in.vbus_mv = 9180; f.tick(r, 100);
    f.tick(r, 500);   // the band's 500 ms is the legacy hold: it passes at the next poll
    CHECK_EQ(r.steps()[1].verdict, ct::Verdict::Running);
    f.tick(r, 100);
    CHECK_EQ(r.steps()[1].verdict, ct::Verdict::Pass);

    Fake slow; slow.caps = {};
    ct::Runner sr(slow);
    sr.start(slow.caps, {.selected = ct::bit(A::Qc2)}, slow.in, true);
    run_until(slow, sr, [&] { return slow.fc_requests >= 2; });
    slow.in.fc_state = fc::State::Negotiating;
    slow.tick(sr, 12500);
    CHECK_EQ(sr.state(), ct::State::Requesting);
    slow.in.fc_state = fc::State::Active;
    slow.tick(sr, 1100);
    CHECK_EQ(sr.steps()[1].verdict, ct::Verdict::Pass);

    Fake stuck; stuck.caps = {};
    ct::Runner tr(stuck);
    tr.start(stuck.caps, {.selected = ct::bit(A::Qc2)}, stuck.in, true);
    run_until(stuck, tr, [&] { return stuck.fc_requests >= 2; });
    stuck.in.fc_state = fc::State::Negotiating;
    stuck.tick(tr, 14900);
    CHECK_EQ(tr.state(), ct::State::Requesting);
    stuck.tick(tr, 100);
    CHECK_EQ(tr.steps()[1].verdict, ct::Verdict::Fail);
    CHECK_EQ(tr.steps()[1].reason, ct::Reason::Timeout);
}
// A source at 5.12 V (CJ21 on a real cable, 2.4 % over) is a valid 5 V QC2 baseline; the 2 % band is for 9 V and up.
static void test_qc2_5v_accepts_vsafe5_reading() {
    Fake f; f.caps = {}; f.fc_5v_mv = 5120;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc2)}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass; }), true);
    CHECK_EQ(r.steps()[0].mv, 5000);
    CHECK_EQ(r.steps()[0].measured_mv, 5120);
}

// A 5 V step of any legacy group passes on a vSafe5V reading (Baseus idles at 5.19 V, 3.8 % off 5 V).
static void test_legacy_5v_accepts_vsafe5_reading() {
    for (auto a : {A::Qc3, A::Qc3Plus}) {
        Fake f; f.caps = {}; f.fc_5v_mv = 5190;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass; }), true);
        CHECK_EQ(r.steps()[0].mv, 5000);
        CHECK_EQ(r.steps()[0].measured_mv, 5190);
    }
}
// The QC3 rows pass in an asymmetric band: 300 mV below the level, 150 mV above (the loop aims below, an overshoot is the risk).
static void test_qc3_rows_use_an_asymmetric_band() {
    struct Case { int offset; bool pass; };
    for (auto a : {A::Qc3, A::Qc3Plus}) {
        for (const Case c : {Case{140, true}, Case{-280, true}, Case{-300, true}, Case{160, false}, Case{-320, false}, Case{250, false}}) {
            Fake f; f.caps = {}; f.fc_offset_mv = c.offset;
            ct::Runner r(f);
            r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
            size_t row = 0;
            for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].mv == 9000) { row = n; break; }
            CHECK_EQ(run_until(f, r, [&] { return r.steps()[row].verdict == ct::Verdict::Pass || r.steps()[row].verdict == ct::Verdict::Fail; }, 60000), true);
            CHECK_EQ(r.steps()[row].verdict == ct::Verdict::Pass, c.pass);
        }
    }
}
// The AFC / FCP / UFCS / SCP rows above 5 V pass within 5 % of the level (150 mV at least), not 85..110 %: a 9 V row that settles
// at 8.0 V or 9.8 V is a miss (docs/features/CHARGER_QUIRKS.md, pattern legacy-row-wide-band).
static void test_legacy_rows_use_a_five_percent_band() {
    struct Case { int offset; bool pass; };
    for (auto a : {A::Afc, A::Fcp, A::Ufcs}) {
        for (const Case c : {Case{430, true}, Case{-430, true}, Case{470, false}, Case{-470, false}, Case{-1000, false}, Case{800, false}}) {
            Fake f; f.caps = {}; f.fc_offset_mv = c.offset;
            ct::Runner r(f);
            r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
            size_t row = 0;
            for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].mv == 9000) { row = n; break; }
            CHECK_EQ(r.steps()[row].mv, 9000);
            CHECK_EQ(run_until(f, r, [&] { return r.steps()[row].verdict == ct::Verdict::Pass || r.steps()[row].verdict == ct::Verdict::Fail; }, 60000), true);
            CHECK_EQ(r.steps()[row].verdict == ct::Verdict::Pass, c.pass);
            if (!c.pass) CHECK_EQ(r.steps()[row].reason, ct::Reason::Timeout);   // never inside the band: the row times out
        }
    }
}
// A 5 V row of those groups keeps the vSafe5V window (a 5 V charger idles at 5.1-5.2 V) but no longer passes at 4.5 V.
static void test_legacy_5v_row_uses_the_vsafe5_window() {
    struct Case { int mv; bool pass; };
    for (auto a : {A::Fcp, A::Scp, A::Ufcs}) {
        for (const Case c : {Case{5195, true}, Case{4800, true}, Case{4600, false}, Case{5600, false}}) {
            Fake f; f.caps = {}; f.fc_5v_mv = c.mv;
            ct::Runner r(f);
            r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
            CHECK_EQ(r.steps()[0].mv, 5000);
            CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass || r.steps()[0].verdict == ct::Verdict::Fail; }, 60000), true);
            CHECK_EQ(r.steps()[0].verdict == ct::Verdict::Pass, c.pass);
        }
    }
}
// The SCP 4.5 V row sits below the 5 V the session starts from: an unloaded output cannot sink down, so the band is 5 % below and
// the unloaded ceiling above (target + max(10 %, 600 mV), the programmable rule). Its proof is the adapter's own readback, which
// must read the request within 150 mV whenever the protocol provides it.
static void test_scp_4v5_row_judges_the_adapter_readback() {
    struct Case { int vbus; int adapter; bool pass; };
    for (const Case c : {Case{4500, 4500, true}, Case{5090, 4500, true}, Case{4290, 4480, true}, Case{5090, 0, true},
                         Case{5150, 4500, false}, Case{4250, 4500, false}, Case{4500, 4700, false}, Case{5090, 5000, false}, Case{4500, 4349, false}}) {
        Fake f; f.caps = {}; f.fc_low_mv = c.vbus; f.scp_adapter_mv = c.adapter;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Scp)}, f.in, true);
        size_t row = SIZE_MAX;
        for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].mv == 4500) { row = n; break; }
        CHECK_EQ(row != SIZE_MAX, true);
        if (row == SIZE_MAX) continue;
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[row].verdict == ct::Verdict::Pass || r.steps()[row].verdict == ct::Verdict::Fail; }, 120000), true);
        CHECK_EQ(r.steps()[row].verdict == ct::Verdict::Pass, c.pass);
    }
}
// QC3+ whose output never leaves 5 V: "no QC3+ response", a skip (not a fail) for the 9 V row and the rows chained after it.
// The same engine failure on a QC3 row stays a failed request.
static void test_qc3plus_without_response_is_a_distinct_skip() {
    Fake f; f.caps = {}; f.no_response_proto = fc::Proto::Qc3Plus;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc3Plus)}, f.in, true);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned skipped = 0, failed = 0;
    for (const auto& s : r.steps()) {
        if (s.group != ct::Group::Qc3Plus) continue;
        failed += s.verdict == ct::Verdict::Fail;
        if (s.mv == 5000 && s.verdict == ct::Verdict::Pass) continue;   // the baseline row
        CHECK_EQ(s.verdict, ct::Verdict::Skip);
        CHECK_EQ(s.reason, ct::Reason::NoQc3Plus);
        ++skipped;
    }
    CHECK_EQ(failed, 0u);
    CHECK_EQ(skipped > 0, true);
    CHECK_STR(ct::name(ct::Reason::NoQc3Plus), "no QC3+ response");

    Fake g; g.caps = {}; g.no_response_proto = fc::Proto::Qc3;
    ct::Runner q(g);
    q.start(g.caps, {.selected = ct::bit(A::Qc3)}, g.in, true);
    g.tick(q, 200000);
    bool failed_request = false;
    for (const auto& s : q.steps()) failed_request |= s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Request;
    CHECK_EQ(failed_request, true);
}
// A QC-only bank (Xiaomi 20K, 2026-11-07) never answers FCP / SCP / AFC: the first row of the protocol ends Unsupported and the
// rest of that protocol's rows are skipped the same way, no engine session for them. The other protocols are untouched.
static void test_unsupported_protocol_skips_its_other_rows() {
    for (auto a : {A::Afc, A::Fcp, A::Scp}) {
        const auto p = a == A::Afc ? fc::Proto::Afc : a == A::Fcp ? fc::Proto::Fcp : fc::Proto::Scp;
        Fake f; f.caps = {}; f.unsupported_proto = p;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 120000);
        CHECK_EQ(r.state(), ct::State::Done);
        size_t rows = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != a) continue;
            ++rows;
            CHECK_EQ(s.verdict == ct::Verdict::Pass, false);
            CHECK_EQ(s.reason, ct::Reason::Request);
            CHECK_EQ(s.detail, static_cast<uint8_t>(fc::Fail::Unsupported));
            CHECK_EQ(s.verdict, ct::Verdict::Skip);   // the first row too: a protocol the charger never spoke is not a failed one
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        CHECK_EQ(rows > 1, true);
        CHECK_EQ(f.fc_requests, 1);   // only the first row asked the engine
        for (const auto& s : r.steps()) CHECK_EQ(s.algorithm == a && s.verdict == ct::Verdict::Fail, false);
        for (const auto& s : r.steps()) CHECK_EQ(s.algorithm == a && s.verdict == ct::Verdict::Pending, false);
    }
    // A charger that speaks the protocol still passes every row.
    for (auto a : {A::Afc, A::Fcp, A::Scp}) {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 120000);
        for (const auto& s : r.steps()) if (s.algorithm == a) CHECK_EQ(s.verdict, ct::Verdict::Pass);
    }
}
// A plain 5 V source (no handshake answers at all, a bank or a PD-only port) must not pass ANY legacy row: a row passes only
// with the charger's own answer. The 5 V row of QC2 / QC3 / QC3+ is no exception (CUKTECH 120 W C1, 2026-11-06: those three
// passed 5 V on a bare vSafe5V reading while their 9 V and 12 V rows said "no handshake"). With the same plain source
// every row asks the engine and the engine says no. (request_ok = false is the request path's own refusal: a Fail. The engine's
// silence on a unit's first handshake is a skip, test_silent_first_handshake_is_no_reply.)
static void test_silent_source_fails_every_handshake_row() {
    for (auto a : {A::Qc2, A::Qc3, A::Qc3Plus, A::Vooc, A::SuperVooc, A::SuperVooc65, A::Ufcs, A::Vivo, A::Fcp, A::Scp}) {
        Fake f; f.caps = {}; f.request_ok = false;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 60000);
        CHECK_EQ(r.steps()[0].mv, 5000);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
        CHECK_EQ(f.fc_requests > 0, true);   // the 5 V row asked the engine; it was not decided from VBUS alone
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass, false);
    }
}
// QC2 / QC3 / QC3+ / UFCS whose first handshake the engine ends "no handshake" (a PD-only port, a bank that answers no D+/D-): the unit
// was never offered, so every row is a skip "no reply" (dim, not a fail), the other levels get no session, and the Class B 20 V row
// reads the same, never "Class A only". Nothing the engine did not answer may pass.
static void test_silent_first_handshake_is_no_reply() {
    struct U { A alg; fc::Proto proto; size_t rows; };
    for (const auto& u : {U{A::Qc2, fc::Proto::Qc2, 4}, U{A::Qc3, fc::Proto::Qc3, 6}, U{A::Qc3Plus, fc::Proto::Qc3Plus, 0}, U{A::Ufcs, fc::Proto::Ufcs, 0}}) {
        Fake f; f.caps = {}; f.no_handshake_proto = u.proto;
        ct::Runner r(f);
        const uint32_t sel = ct::bit(u.alg) | (u.alg == A::Qc2 ? ct::bit(A::Qc2ClassB) : u.alg == A::Qc3 ? ct::bit(A::Qc3ClassB) : 0u);
        r.start(f.caps, {.selected = sel}, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
        CHECK_EQ(f.fc_requests, 1);   // the detection step asked once; the rest of the unit never got a session
        CHECK_EQ(r.steps().size() > 1, true);
        for (const auto& s : r.steps()) {
            CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Request);
            CHECK_EQ(int(s.detail), int(fc::Fail::NoHandshake));
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        (void)u.rows;
    }
}
// A unit whose handshake answered and whose next level then gets nothing back did offer the mode: that row stays a real fail (the
// levels after it skip with it), only a first step that never heard the charger is "no reply".
static void test_a_handshake_that_answered_then_fails_stays_a_fail() {
    for (const auto& [alg, proto] : {std::pair{A::Qc2, fc::Proto::Qc2}, std::pair{A::Qc3, fc::Proto::Qc3}, std::pair{A::Ufcs, fc::Proto::Ufcs}}) {
        (void)proto;
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(alg)}, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass && f.fc_requests >= 2; }, 60000), true);
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoHandshake; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
        CHECK_EQ(r.steps()[1].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[1].reason, ct::Reason::Request);
        CHECK_EQ(int(r.steps()[1].detail), int(fc::Fail::NoHandshake));
        CHECK_EQ(result_layout::is_no_answer(r.steps()[1]), false);
    }
}
// pattern usb-a-dpdm-open (2026-11-23, A-to-C cable the wrong way round): the DCP check found D+/D- open on a port that never spoke PD and the
// first D+/D- unit got no reply. One cause for the whole family, one confirming attempt: every other D+/D- row is a skip LinesOpen, no unit
// after the first asks the engine, and the run's evidence names the lines.
static const uint32_t kDpdmUnits = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3) | ct::bit(A::Qc3Plus) | ct::bit(A::Ufcs) | ct::bit(A::Vivo);
static size_t lines_open_rows(const ct::Runner& r) {
    size_t n = 0;
    for (const auto& s : r.steps()) n += s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::LinesOpen;
    return n;
}
// The divider signature (Deep only): the passive reading at vSafe5V with nothing on the lines lands in the evidence once; Light and Medium
// read none. A handshake or a PD verdict is never a divider reading.
static void test_divider_signature_is_deep_only() {
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        Fake f; f.in.divider = ct::Divider::Apple24;
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, l), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.divider), int(l == ct::Level::Deep && ct::kDividerCheck ? ct::Divider::Apple24 : ct::Divider::Unknown));
    }
    using P = fastcharge::Protocol;
    CHECK_EQ(int(ct::divider_of(P::Apple21)), int(ct::Divider::Apple21));
    CHECK_EQ(int(ct::divider_of(P::Sam20)), int(ct::Divider::Samsung2A));
    CHECK_EQ(int(ct::divider_of(P::Dcp5V)), int(ct::Divider::Short));
    CHECK_EQ(int(ct::divider_of(P::NoQuick)), int(ct::Divider::None));
    for (const auto p : {P::Pending, P::NoInput, P::Qc2_9V, P::Qc3, P::Scp, P::Pd, P::PdLikely, P::Svooc})
        CHECK_EQ(int(ct::divider_of(p)), int(ct::Divider::Unknown));
}
// The cable check (user 2026-12-15): a Deep run with a Pd unit reads the list under three identities before the unit (no e-marker, 3 A,
// 5 A EPR), one attach each; the unit's own attach follows with the run's identity. Medium and a legacy-only run read none.
static pd::SourceCaps cc_list(unsigned top_ma, bool epr) {
    pd::SourceCaps c{}; c.valid = true; c.num_pdos = 2; c.active_cc = 1; c.spec_rev = 2;
    c.pdos[0] = pd::decode_pdo((5000 / 50 << 10) | 300 | (epr ? (1u << 23) : 0u));
    c.pdos[1] = pd::decode_pdo((20000 / 50 << 10) | (top_ma / 10));
    return c;
}
static void test_cable_check_reads_three_identities() {
    const auto l3 = cc_list(3000, false), l5 = cc_list(5000, true);
    std::string medium;
    for (const auto l : {ct::Level::Medium, ct::Level::Deep}) {
        Fake f; f.caps = l3;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        f.cc_caps = {&l3, &l3, &l5};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, l), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        const auto& c = r.evidence().deep.cable;
        if (l != ct::Level::Deep || !ct::kCableCheck) {
            CHECK_STR(f.cable_log.c_str(), "");
            CHECK_EQ(int(c[0].st), int(ct::CableSkip::NotRun));
            medium = std::string(f.seq.begin(), f.seq.end());
            continue;
        }
        CHECK_STR(f.cable_log.c_str(), "012");
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), ("DPDPDP" + medium).c_str());   // three reads, then the unit's own attaches
        for (unsigned i = 0; i < 3; ++i) CHECK_EQ(int(c[i].st), int(ct::CableSkip::Ran));
        CHECK_EQ(unsigned(c[0].top_50ma) * 50u, 3000u); CHECK_EQ(c[0].epr, false);
        CHECK_EQ(unsigned(c[2].top_50ma) * 50u, 5000u); CHECK_EQ(c[2].epr, true);
        CHECK_EQ(c[0].fp, c[1].fp); CHECK_EQ(c[0].fp != c[2].fp, true);
        CHECK_EQ(c[0].fp, ct::caps_fingerprint(l3));
        CHECK_EQ(unsigned(ct::cable_flags(c, 100)), 0u);    // the list follows the cable
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Skip, true);   // no row failed for it
    }
    {   // a legacy-only Deep run: nothing to read for
        Fake f; f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Qc2)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_STR(f.cable_log.c_str(), "");
    }
}
// The run's identity is the 5 A EPR one: the Pd unit goes on in the last read's attach, with the same record, plan and rows. Another
// identity, a one-wire cable and a self-powered K2 give the unit an attach of its own as before.
static void test_the_last_cable_read_is_the_units_attach_under_the_same_identity() {
    if constexpr (!ct::kCableCheck) return;
    const auto l3 = cc_list(3000, false), l5 = cc_list(5000, true);
    enum { Other, Same, OneWire, SelfPowered };
    std::string seq[4], rows[4]; uint16_t fp[4]{};
    for (const int k : {Other, Same, OneWire, SelfPowered}) {
        Fake f; f.caps = l5;
        f.read3_is_runs = k != Other;
        f.in.one_wire = k == OneWire; f.in.self_powered = k == SelfPowered;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        f.cc_caps = {&l3, &l3, &l5};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        seq[k] = std::string(f.seq.begin(), f.seq.end());
        for (const auto& s : r.steps()) rows[k] += std::to_string(s.mv) + ":" + std::to_string(int(s.verdict)) + ":" + std::to_string(s.measured_mv) + " ";
        fp[k] = r.evidence().deep.cable[2].fp;
        if (k != SelfPowered) CHECK_STR(f.cable_log.c_str(), "012");
        if (k <= Same) CHECK_EQ(int(r.evidence().deep.cable[2].st), int(ct::CableSkip::Ran));
    }
    CHECK_EQ(seq[Other].rfind("DPDPDPDP", 0), 0u);
    CHECK_STR(seq[Same].c_str(), seq[Other].substr(2).c_str());   // one detach and attach fewer
    CHECK_STR(rows[Same].c_str(), rows[Other].c_str());
    CHECK_EQ(fp[Same], fp[Other]);
    CHECK_STR(seq[OneWire].c_str(), seq[Other].c_str());
}
// A reboot inside the cable check: the resumed run reads no more; what it had not read says Resumed, what it read stays.
static void test_cable_check_is_not_read_again_after_a_reboot() {
    if constexpr (!ct::kCableCheck) return;
    const auto o = ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep);
    Fake f; f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
    ct::Runner r(f);
    r.start(f.caps, o, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.evidence().deep.cable[0].st == ct::CableSkip::Ran; }, 600000), true);
    f.k2_rebooted();
    ct::Runner r2(f);
    r2.restore(o, r.evidence(), r.run_id(), r.steps(), ct::Phase::None, 0, 1, SIZE_MAX, 0);
    const auto& c = r2.evidence().deep.cable;
    CHECK_EQ(int(c[0].st), int(ct::CableSkip::Ran));
    CHECK_EQ(int(c[1].st), int(ct::CableSkip::Resumed)); CHECK_EQ(int(c[2].st), int(ct::CableSkip::Resumed));
}
// An older journal can hold a pending PPS / AVS sweep row or step-walk row (planned before 2026-12-19, when they moved to PD Spec):
// the resumed run skips them as "disabled" and runs nothing for them; the other pending rows stay pending.
static void test_a_resumed_old_pd_sweep_or_walk_row_skips() {
    const auto o = ct::with_level({.selected = ct::bit(A::Pps) | ct::bit(A::Pd3Fixed)}, ct::Level::Deep);
    Fake f;
    ct::Runner r(f);
    r.start(f.caps, o, f.in, true);
    std::array<ct::Step, ct::kMaxSteps> st{};
    const size_t n = std::min(r.steps().size(), st.size());
    std::copy_n(r.steps().begin(), n, st.begin());
    size_t walk = SIZE_MAX, sweep = SIZE_MAX, other = SIZE_MAX;
    for (size_t i = 0; i < n; ++i) {
        if (st[i].verdict != ct::Verdict::Pending) continue;
        if (st[i].algorithm == A::Pps && walk == SIZE_MAX) { walk = i; st[i].detail = ct::kDetailStepWalk; }
        else if (st[i].algorithm == A::Pps && sweep == SIZE_MAX) { sweep = i; st[i].detail = ct::kDetailSweep; }
        else if (other == SIZE_MAX) other = i;
    }
    CHECK_EQ(walk != SIZE_MAX && sweep != SIZE_MAX && other != SIZE_MAX, true);
    if (walk == SIZE_MAX || sweep == SIZE_MAX || other == SIZE_MAX) return;
    CHECK_EQ(ct::is_step_walk(st[walk]), true); CHECK_EQ(ct::is_pd_sweep(st[sweep]), true);
    f.k2_rebooted();
    ct::Runner r2(f);
    // the power went while the sweep row was asking (its journal marker): the row still skips, it is never asked again
    r2.restore(o, r.evidence(), r.run_id(), {st.data(), n}, ct::Phase::Request, sweep, 1, SIZE_MAX, 0);
    for (const size_t i : {walk, sweep}) {
        CHECK_EQ(int(r2.steps()[i].verdict), int(ct::Verdict::Skip));
        CHECK_EQ(int(r2.steps()[i].reason), int(ct::Reason::Disabled));
    }
    CHECK_EQ(int(r2.steps()[walk].detail), 0);   // the walk marker is cleared like a finished row's
    CHECK_EQ(int(r2.steps()[other].verdict), int(ct::Verdict::Pending));
    CHECK_EQ(int(r2.resume(f.in, true)), int(ct::Reason::None));
    bool swept = false;
    CHECK_EQ(run_until(f, r2, [&] { swept |= r2.sweep_live().active; return r2.state() == ct::State::Done; }, 900000), true);
    CHECK_EQ(swept, false);
    for (const size_t i : {walk, sweep}) CHECK_EQ(int(r2.steps()[i].reason), int(ct::Reason::Disabled));
}
// pattern ra-on-the-cable-cc: the session drops the cable check's identity mid-read on a one-wire cable. The list the plain Rd brings
// next is not that identity's, so the read ends "one-wire cable"; the later read is refused the same way and the unit still runs.
static void test_a_one_wire_cable_ends_the_cable_check_read() {
    const auto l3 = cc_list(3000, false), l5 = cc_list(5000, false);
    Fake f; f.caps = l3;
    f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
    f.cc_caps = {&l3, &l5, &l5};
    ct::Runner r(f);
    r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
    CHECK_EQ(run_until(f, r, [&] {
        if (!f.in.one_wire && f.cable_log.size() >= 2 && r.attaching()) { f.in.one_wire = true; f.cc_ret[2] = ct::CableSkip::OneWire; }
        return r.state() == ct::State::Done;
    }, 600000), true);
    const auto& c = r.evidence().deep.cable;
    CHECK_EQ(int(c[0].st), int(ct::CableSkip::Ran));
    CHECK_EQ(int(c[1].st), int(ct::CableSkip::OneWire)); CHECK_EQ(int(c[2].st), int(ct::CableSkip::OneWire));
    CHECK_EQ(unsigned(ct::cable_flags(c, 100)), 0u);   // no "no 5 A" note from a read nobody presented
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
}
// The flags (notes, never a fail): an offer above 3 A or EPR with no e-marker or the 3 A identity; a 5 A identity with no offer above 3 A
// on a charger whose PDP is above 60 W. A read the K2 cannot present is skipped with its reason and the others still run.
static void test_cable_check_flags_and_skips() {
    const auto l3 = cc_list(3000, false), l5 = cc_list(5000, false);
    {   // the list ignores the cable: 5 A with no e-marker
        Fake f; f.caps = l5;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        f.cc_caps = {&l5, &l3, &l3};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        const auto& c = r.evidence().deep.cable;
        CHECK_EQ(unsigned(ct::cable_flags(c, 100)), unsigned(ct::CableOver3A | ct::CableNo5A));
        CHECK_EQ(unsigned(ct::cable_flags(c, 60)), unsigned(ct::CableOver3A));   // a 60 W charger needs no more than 3 A
        CHECK_EQ(unsigned(ct::cable_flags(c, 0)), unsigned(ct::CableOver3A));    // PDP unknown: no 5 A note
        CHECK_EQ(ct::cable_cell_flagged(c, 0, 100), true); CHECK_EQ(ct::cable_cell_flagged(c, 1, 100), false);
        CHECK_EQ(ct::cable_cell_flagged(c, 2, 100), true);
    }
    {   // a real e-marker answers: no "no e-marker" read, the other two run
        Fake f; f.caps = l3;
        f.cc_ret = {ct::CableSkip::EMarker, ct::CableSkip::Ran, ct::CableSkip::Ran};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        const auto& c = r.evidence().deep.cable;
        CHECK_EQ(int(c[0].st), int(ct::CableSkip::EMarker));
        CHECK_EQ(int(c[1].st), int(ct::CableSkip::Ran)); CHECK_EQ(int(c[2].st), int(ct::CableSkip::Ran));
        CHECK_EQ(f.attaches_pd >= 3, true);   // two reads, then the unit
    }
    {   // the read's attach brings no list: a skip, the unit still runs on its own attach
        Fake f; f.caps = l3;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        static pd::SourceCaps none{};
        f.cc_caps = {&l3, &none, &l3};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
        const auto& c = r.evidence().deep.cable;
        CHECK_EQ(int(c[1].st), int(ct::CableSkip::NoCaps));
        CHECK_EQ(int(c[2].st), int(ct::CableSkip::Ran));
        unsigned pass = 0;
        for (const auto& s : r.steps()) pass += s.verdict == ct::Verdict::Pass;
        CHECK_EQ(pass > 0, true);
    }
    {   // self-powered: no "no e-marker" read (the pinned Rd), the other two through holds
        Fake f; f.caps = l3; f.in.self_powered = true; f.keep_vbus = true;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        f.cc_caps = {&l3, &l3, &l5};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        const auto& c = r.evidence().deep.cable;
        CHECK_EQ(int(c[0].st), int(ct::CableSkip::SelfPowered));
        CHECK_STR(f.cable_log.c_str(), "12");
        CHECK_EQ(int(c[2].st), int(ct::CableSkip::Ran));
        CHECK_EQ(f.detaches, 0);
    }
}
// PD -> legacy -> PD (Deep, part C): the Pd attach after a passed legacy unit brings the list back; a run that ends on a legacy unit adds
// one Pd attach with no rows for it. Light and Medium never add it.
static void test_switching_is_a_deep_check() {
    using S = ct::Switching;
    for (const auto l : {ct::Level::Medium, ct::Level::Deep}) {
        Fake f; ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, l), f.in, true);
        const size_t rows = r.steps().size();
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        const bool on = l == ct::Level::Deep && ct::kSwitchCheck;
        CHECK_EQ(int(r.evidence().deep.switching), int(on ? S::Back : S::NotRun));
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), "DPDLhD");   // the exit's 5 V contract is the proof: no attach behind the last unit's detach
        CHECK_EQ(r.steps().size(), rows);                    // no row of its own
    }
    // The Pd unit after the vendor units is the attach that counts; the standard units after it are proven by their own exit.
    {
        Fake f; ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2) | ct::bit(A::Afc)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::Back));
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), "DLhDPDLhD");
        CHECK_EQ(int(r.evidence().deep.sw_unit), 1 + int(ct::Unit::Qc2));
    }
    // An exit that proves nothing keeps the run's last Pd attach: a silent one (the charger answers again behind the detach), and a contract
    // that took a Hard Reset.
    for (const bool reset : {false, true}) {
        Fake f; f.step_ms = 10; if (reset) f.contract_delay_ms = 1200;
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy > 0; }, 600000), true);
        f.silent_after_rd = !reset;
        CHECK_EQ(run_until(f, r, [&] { return f.holds > 0; }, 600000), true);
        if (reset) f.source_hard_reset();
        const int before = f.attaches_pd;
        CHECK_EQ(run_until(f, r, [&] { return f.seq.back() == 'D'; }, 600000), true);
        f.silent_after_rd = false;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(f.attaches_pd, before + 1);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::Back));
    }
    // The charger stays silent from the legacy unit on: PD never came back.
    {
        Fake f; ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy > 0; }, 600000), true);
        f.silent_after_rd = true;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::NoPd));
        CHECK_EQ(r.reason() == ct::Reason::None, true);
    }
    // Not a PD source, and a charger whose legacy units never passed: the reason, no extra attach.
    {
        Fake f; f.caps = {}; ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::NoPdSource));
    }
    for (const uint32_t sel : {ct::bit(A::Qc2), ct::bit(A::Pd3Fixed)}) {   // one side only: the check does not apply
        Fake f; ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = sel}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::NotRun));
        CHECK_EQ(f.seq.size() <= 4u, true);   // no extra attach
    }
    {
        Fake f; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), ct::kLegacyQuietMs), true);
        f.stays_pd = true;   // keeps PD alive: the legacy unit is blocked by PD
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(int(r.evidence().deep.switching), int(S::LegacyBlocked));
        CHECK_EQ(f.seq.back(), 'D'); CHECK_EQ(f.fc_requests, 0);
        CHECK_EQ(f.attaches_pd, 1);   // the Pd unit; the run ends detached, with no attach
        ct::legacy_tune_reset();
    }
}
static unsigned count_unit_verdict(const ct::Runner& r, ct::Unit u, ct::Verdict v, ct::Reason why, bool any);
// A reboot inside the tail attach leaves no row to resume (nothing attaches again). A reboot inside the legacy unit: the resumed run
// counts only the passes after it, so the tail runs once at most.
static void test_switching_tail_is_not_repeated_after_a_reboot() {
    if constexpr (!ct::kSwitchCheck) return;
    const auto o = ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)}, ct::Level::Deep);
    {
        Fake f; ct::Runner r(f);
        r.start(f.caps, o, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy > 0; }, 600000), true);
        f.silent_after_rd = true;   // a silent exit: the run attaches once more
        CHECK_EQ(run_until(f, r, [&] { return f.seq.size() >= 7 && r.state() == ct::State::Attach; }, 600000), true);
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), "DPDLhDP");   // the tail's attach
        f.k2_rebooted();
        ct::Runner r2(f);
        r2.restore(o, r.evidence(), r.run_id(), r.steps(), ct::Phase::None, 0, 1, SIZE_MAX, 0);
        CHECK_EQ(r2.resumable(), false);
    }
    {
        Fake f; ct::Runner r(f);
        r.start(f.caps, o, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass, ct::Reason::None, true) >= 1; }, 600000), true);
        f.k2_rebooted();
        ct::Runner r2(f);
        r2.restore(o, r.evidence(), r.run_id(), r.steps(), ct::Phase::None, 0, 1, SIZE_MAX, 0);
        const size_t before = f.seq.size();
        CHECK_EQ(int(r2.resume(f.in, true)), int(ct::Reason::None));
        CHECK_EQ(run_until(f, r2, [&] { return r2.state() == ct::State::Done; }, 600000), true);
        const auto sw = r2.evidence().deep.switching;
        CHECK_EQ(sw == ct::Switching::Back || sw == ct::Switching::Resumed, true);
        CHECK_EQ(std::count(f.seq.begin() + std::ptrdiff_t(before), f.seq.end(), 'P') <= 2, true);   // the tail once, then the end
    }
}
static void test_open_lines_give_one_cause_after_one_attempt() {
    Fake f; f.caps = {}; f.silent_legacy = true; f.in.lines = ct::Lines::Open;
    ct::Runner r(f);
    r.start(f.caps, {.selected = kDpdmUnits}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(f.fc_requests, 1);   // the confirming attempt; the other units never got a session
    CHECK_EQ(int(r.evidence().dpdm), int(ct::Lines::Open));
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::LinesOpen);
        CHECK_EQ(int(s.detail), int(ct::silent_code(s.group)));   // an old decoder still reads "no reply"
        CHECK_EQ(result_layout::is_no_answer(s), false);
    }
    CHECK_EQ(lines_open_rows(r), r.steps().size());
}
// The verdict comes late (the check runs on its own after the PD attach): the units that already ran read "no reply", the first unit after
// the verdict is the confirming attempt and takes them all with it.
static void test_late_open_verdict_relabels_the_earlier_no_reply_rows() {
    Fake f; f.caps = {}; f.silent_legacy = true;
    ct::Runner r(f);
    r.start(f.caps, {.selected = kDpdmUnits}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Skip; }, 300000), true);
    CHECK_EQ(int(r.steps()[0].reason), int(ct::Reason::Request));   // judged before the verdict: a plain "no reply"
    f.in.lines = ct::Lines::Open;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(lines_open_rows(r), r.steps().size());
    CHECK_EQ(f.fc_requests, 2);   // the unit before the verdict and the confirming one; the late verdict ended the family at the next unit
}
// A port whose lines read short (or unread) that gets no reply is a plain "no reply" per unit, every unit tried: unchanged.
static void test_short_or_unknown_lines_keep_the_no_reply_rows() {
    for (const auto lines : {ct::Lines::Short, ct::Lines::Unknown}) {
        Fake f; f.caps = {}; f.silent_legacy = true; f.in.lines = lines;
        ct::Runner r(f);
        r.start(f.caps, {.selected = kDpdmUnits}, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
        CHECK_EQ(lines_open_rows(r), 0u);
        CHECK_EQ(f.fc_requests >= 4, true);
        for (const auto& s : r.steps()) CHECK_EQ(result_layout::is_no_answer(s), true);
        CHECK_EQ(int(r.evidence().dpdm), int(lines));
    }
}
// A source that sent PD is not a D+/D- port: open lines are no cause there, whatever the lines read.
static void test_open_lines_on_a_pd_source_give_no_hint() {
    Fake f; f.silent_legacy = true; f.in.lines = ct::Lines::Open;   // the fixture's source lists PDOs
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc3)}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(lines_open_rows(r), 0u);
}
// A unit that answered proves the lines carry data: no hint, whatever the verdict said.
static void test_open_lines_but_an_answering_unit_give_no_hint() {
    Fake f; f.caps = {}; f.in.lines = ct::Lines::Open; f.no_handshake_proto = fc::Proto::Qc3;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc3)}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(lines_open_rows(r), 0u);
    CHECK_EQ(int(r.steps()[0].verdict), int(ct::Verdict::Pass));
}
// The same units against a charger that answers the handshake: the 5 V row passes, and only because the engine ran.
static void test_answered_handshake_passes_the_5v_row() {
    for (auto a : {A::Qc2, A::Qc3, A::Qc3Plus, A::Vooc, A::SuperVooc, A::SuperVooc65, A::Ufcs, A::Vivo, A::Fcp, A::Scp}) {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass || r.steps()[0].verdict == ct::Verdict::Fail; }, 60000);
        CHECK_EQ(r.steps()[0].mv, 5000);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
        CHECK_EQ(f.fc_requests >= 1, true);
    }
}
// An SVOOC adapter that accepted the cable check and ramped passes at the raised voltage; one that handshook but
// never ramped ("handshake ok") passes too, with that code; one that never clocked ("no answer") is skipped, not failed.
static void test_svooc_row_follows_the_adapter_ramp() {
    {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::SuperVooc)}, f.in, true);
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        f.in.fc_state = fc::State::Active; f.in.vbus_mv = 9000;
        f.tick(r, 1100);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    }
    for (auto why : {fc::Fail::NoVoltage, fc::Fail::NoAnswer}) {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::SuperVooc65)}, f.in, true);
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = why; f.in.fc_tries = 3; f.in.vbus_mv = 5000;
        f.tick(r, 1100);
        CHECK_EQ(r.steps()[0].verdict, why == fc::Fail::NoVoltage ? ct::Verdict::Pass : ct::Verdict::Skip);
        CHECK_EQ(r.steps()[0].reason, why == fc::Fail::NoVoltage ? ct::Reason::None : ct::Reason::Request);
        CHECK_EQ(int(r.steps()[0].detail), int(why));
        CHECK_EQ(int(r.steps()[0].tries), 3);   // the row keeps how many wake trains it took
    }
}
// An SVOOC adapter that clocked and answered SVOOC frames but stops before the cable check passes as "detected".
static void test_svooc_detected_is_a_pass() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::SuperVooc)}, f.in, true);
    run_until(f, r, [&] { return f.fc_requests >= 1; });
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
    f.tick(r, 1100);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(int(r.steps()[0].detail), int(fc::Fail::Detected));
}
// pattern vooc-family-same-wake: the VOOC, SVOOC and SVOOC65 units open with the same wake and end on the same ident (the K2
// answers nothing, so nothing after the ident can tell the variants apart). One session decides all three rows: a detected
// family passes all three as "detected", a session that heard nothing (no answer: all three skip, no fail) or no ident (no response:
// the first row fails) skips the other two with the first row's reason. The rows keep their names; only the first unit of the family runs an engine session.
static void test_vooc_family_shares_one_session() {
    for (const auto why : {fc::Fail::NoAnswer, fc::Fail::NoResponse, fc::Fail::Detected}) {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65)}, f.in, true);
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        CHECK_EQ(int(f.protocols[0]), int(fc::Proto::Vooc));
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = why; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(f.fc_requests, 1);
        const bool pass = why == fc::Fail::Detected;
        const auto first = pass ? ct::Verdict::Pass : why == fc::Fail::NoAnswer ? ct::Verdict::Skip : ct::Verdict::Fail;
        unsigned vooc_rows = 0, svooc_rows = 0;
        for (const auto& s : r.steps()) {
            if (s.group == ct::Group::Vooc) {
                ++vooc_rows;
                CHECK_EQ(s.verdict, first); CHECK_EQ(int(s.detail), int(why));
            }
            if (s.group != ct::Group::SuperVooc && s.group != ct::Group::SuperVooc65) continue;
            ++svooc_rows;
            CHECK_EQ(s.verdict, pass ? ct::Verdict::Pass : ct::Verdict::Skip);
            CHECK_EQ(s.reason, pass ? ct::Reason::None : ct::Reason::Request);
            CHECK_EQ(int(s.detail), int(why));
            CHECK_EQ(int(s.tries), 1);
        }
        CHECK_EQ(vooc_rows == 1 && svooc_rows == 2, true);
    }
    // Without the VOOC unit the first family unit that runs decides for the other.
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65)}, f.in, true);
    run_until(f, r, [&] { return f.fc_requests >= 1; });
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 2; f.in.vbus_mv = 5000;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.fc_requests, 1);
    for (const auto& s : r.steps()) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(int(s.detail), int(fc::Fail::Detected)); }
}
// The SVOOC ceiling stage (svooc_ceiling.hpp): the OPPO test (Medium and Deep), after a detected VOOC family, no load. The guarded trigger asks the
// adapter 1.5 / 4 / 6.3 / 10.9 A and the highest ask it went on under is the result (Evidence::svooc_*).
namespace sc = k2::svooc_ceiling;
static ct::Reason ceiling_run(Fake& f, ct::Runner& r, sc::Mode mode, bool detected = true, ct::Level lv = ct::Level::Deep) {
    const ct::Reason started = r.start(f.caps, {.selected = ct::bit(A::SuperVooc), .svooc_cap = mode, .level = lv}, f.in, true);
    if (started != ct::Reason::None) return started;
    run_until(f, r, [&] { return f.fc_requests >= 1; });
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = detected ? fc::Fail::Detected : fc::Fail::NoAnswer; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
    return started;
}
// Light is detection only: no trigger. The svooc_cap switch no longer gates the stage (the OPPO test runs from Medium up), so a run
// that carries Off below Light's ceiling still follows its level.
static void test_ceiling_off_runs_no_stage() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::Off, true, ct::Level::Light);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.ceil_starts, 0); CHECK_EQ(f.ceil_stops, 0);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::None)); CHECK_EQ(int(r.evidence().svooc_word), 0);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
// Light stops at the detection and its ident (no trigger, whatever svooc_cap says); Medium and Deep run the guarded trigger once after
// the detection (the OPPO test); the ident of the passing row is the run's evidence at every level.
static void test_ceiling_runs_from_medium_and_the_ident_is_kept() {
    for (const auto lv : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::SuperVooc), .svooc_cap = sc::Mode::On, .level = lv}, f.in, true), ct::Reason::None);
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        // fc_tries 0 at Light: the ident does not hang on the wake count
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = lv == ct::Level::Light ? 0 : 1;
        f.in.fc_ident = 0x68; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        const bool deep = lv != ct::Level::Light;
        CHECK_EQ(f.ceil_starts, deep ? 1 : 0);
        CHECK_EQ(int(r.evidence().svooc_end), int(deep ? sc::End::Judged : sc::End::None));
        CHECK_EQ(int(r.evidence().vooc_ident), 0x68);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    }
    // No ident heard (a failed row, or an engine that did not say): nothing recorded.
    Fake f; f.caps = {};
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::Off, false);
    f.in.fc_ident = 0xA8;   // a stale ident beside a NoAnswer skip is not evidence
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(int(r.evidence().vooc_ident), 0);
}
// ---- the VOOC family attaches like every other Legacy unit (user decision 2026-12-29) -----------------------------------------------
// No cable identity of its own: the spoof needs Auto-CRC, which GoodCRCs the caps of a PD port, and the source then Hard Resets
// every ~1 s for want of a Request. The family shares the PD-silent session with its Legacy neighbours, identity off.
static ct::Options with_units(uint32_t selected, std::initializer_list<ct::Unit> l);   // defined with the unit-list tests below
static void test_vooc_units_attach_like_every_legacy_unit() {
    Fake f; f.caps = {}; f.ra_on = true; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Vooc) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Vooc, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(f.ra_log == "r", true);                                  // identity(false) once: no re-attach at the family's borders
    CHECK_EQ(f.attaches_legacy, 1);
}
// A VOOC unit first in the plan: identity off before its attach, the run's own choice back for the Pd unit after it.
static void test_a_first_vooc_unit_attaches_with_the_identity_off() {
    Fake f; f.caps = {}; f.ra_on = true; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Vooc) | ct::bit(A::Pd3Fixed), {ct::Unit::Vooc, ct::Unit::Pd});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    CHECK_EQ(f.ra_log == "rR", true);
    CHECK_EQ(f.ra_at_attach.substr(0, 2) == "-R", true);
}
static void test_ceiling_judged_ladder_is_the_result() {
    for (const bool usb_a : {false, true}) {
        Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
        ct::Runner r(f);
        ceiling_run(f, r, usb_a ? sc::Mode::UsbA : sc::Mode::On);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
        CHECK_EQ(r.busy(), true);                       // the stage is part of the run
        CHECK_EQ(r.quiet(), true);                      // the trigger's wire is timed: no journal flash write, no heavy paint
        CHECK_EQ(f.ceil_starts, 1);                      // UsbA (the retired waiver, kept on the wire) runs as On
        CHECK_EQ(f.ceil_stops, 0);                      // nothing stops it before it is judged
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(f.ceil_stops, 1);                      // the judged ladder asks the trigger to stop, once
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Judged));
        CHECK_EQ(int(r.evidence().svooc_word), 0x06D);
        CHECK_EQ(int(r.evidence().svooc_asks), 4);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);   // the stage changes no row
        CHECK_EQ(int(r.steps()[0].detail), int(fc::Fail::Detected));
    }
}
static void test_ceiling_refusal_is_recorded_and_the_run_goes_on() {
    Fake f; f.caps = {}; f.ceil_refuse = 9;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.ceil_starts, 1); CHECK_EQ(f.ceil_stops, 0);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Refused)); CHECK_EQ(int(r.evidence().svooc_why), 9);
    CHECK_EQ(int(r.evidence().svooc_word), 0);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
static void test_ceiling_no_adapter_and_early_abort() {
    {   // the adapter never spoke to the wake: no word at all
        Fake f; f.caps = {}; f.ceil_end_ms = 1500; f.ceil_abort = uint8_t(svooc::Abort::NoAdapter); f.ceil_commands = 0;
        ct::Runner r(f);
        ceiling_run(f, r, sc::Mode::On);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::NoAdapter)); CHECK_EQ(int(r.evidence().svooc_word), 0);
        CHECK_EQ(f.ceil_stops, 0);                      // it was over by itself
    }
    {   // a guard ends it after the 4.0 A ask: the partial ceiling stays
        Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_end_ms = 4000;
        f.ceil_abort = uint8_t(svooc::Abort::OffScript);
        ct::Runner r(f);
        ceiling_run(f, r, sc::Mode::On);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Aborted));
        CHECK_EQ(int(r.evidence().svooc_why), int(svooc::Abort::OffScript));
        CHECK_EQ(int(r.evidence().svooc_word), 0x028); CHECK_EQ(int(r.evidence().svooc_asks), 2);
    }
}
static void test_ceiling_cap_stops_a_session_that_is_never_judged() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x03F;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.in.now - t0 >= sc::kCapMs, true);        // the stage is bounded by the cap, not earlier
    CHECK_EQ(f.ceil_stops, 1);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Cap)); CHECK_EQ(int(r.evidence().svooc_word), 0x03F);
}
static void test_ceiling_cancel_stops_the_trigger() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 1000; f.ceil_partial_word = 0x00F;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
    f.tick(r, 2000);
    r.cancel(f.in);
    CHECK_EQ(f.ceil_stops, 1);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped; }, 60000), true);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Cancelled)); CHECK_EQ(int(r.evidence().svooc_word), 0x00F);
    CHECK_EQ(f.ceil_stops, 1);                          // idempotent: the cancel is the only stop
}
static void test_ceiling_needs_a_detected_svooc_family() {
    {   // the family heard nothing: no adapter to ask
        Fake f; f.caps = {};
        ct::Runner r(f);
        ceiling_run(f, r, sc::Mode::On, false);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(f.ceil_starts, 0); CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::None));
    }
    {   // the plain VOOC unit alone is not an SVOOC test
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Vooc), .svooc_cap = sc::Mode::On, .level = ct::Level::Deep}, f.in, true);
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
        CHECK_EQ(f.ceil_starts, 0);
    }
}
// The stage takes D+/D- only once they are free: the family session's release holds them at 0 V for 500 ms (the engine's
// discharge) and the trigger refuses "D+/D- busy" inside that hold (hardware 2026-11-15: refused 20 ms after the release).
static void test_ceiling_waits_for_the_lines_after_the_family_release() {
    Fake f; f.caps = {}; f.ceil_judged_ms = 3000; f.lines_hold_ms = 500;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.ceil_starts, 1);
    CHECK_EQ(f.ceil_start_at - f.fc_released_at >= 500, true);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Judged));
    CHECK_EQ(int(r.evidence().svooc_word), 0x06D);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
// Lines that never come free (another owner): the wait is bounded, the refusal is recorded and the run ends normally.
static void test_ceiling_lines_never_free_is_a_recorded_refusal() {
    Fake f; f.caps = {}; f.lines_stuck = true;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.ceil_starts, 1);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Refused));
    CHECK_EQ(int(r.evidence().svooc_why), int(svooc::Refusal::Busy));
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
// USB-A (a legacy A-to-C cable on the bottom port, top port empty): the cable's CC can read as a far sink, but a CC level is no
// longer evidence (user decision 2026-11-15: the inline latch keeps certain evidence only), so the link never latches on it and
// the stage needs no waiver. The retired mode UsbA stays on the wire and behaves exactly like On: a latch on certain evidence
// refuses the START in both, and a load that appears while the stage runs still ends the run.
static void test_ceiling_usb_a_mode_is_the_plain_on() {
    for (const auto mode : {sc::Mode::On, sc::Mode::UsbA}) {
        {   // no latch: nothing to waive
            Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
            ct::Runner r(f);
            CHECK_EQ(int(ceiling_run(f, r, mode)), int(ct::Reason::None));
            CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
            CHECK_EQ(f.ceil_starts, 1);
            CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Judged));
            CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
        }
        {   // a latch on certain evidence refuses, whatever the mode
            Fake f; f.caps = {}; f.in.inline_load = true;
            ct::Runner r(f);
            CHECK_EQ(int(r.start(f.caps, {.selected = ct::bit(A::SuperVooc), .svooc_cap = mode, .level = ct::Level::Deep}, f.in, true)), int(ct::Reason::Inline));
        }
    }
    {   // a load that appears in the stage still ends the run
        Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
        ct::Runner r(f);
        CHECK_EQ(int(ceiling_run(f, r, sc::Mode::UsbA)), int(ct::Reason::None));
        f.in.inline_load = true;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Unsafe || r.state() == ct::State::Done ||
                                              r.state() == ct::State::Stopped; }, 120000), true);
        CHECK_EQ(r.reason() != ct::Reason::None, true);
    }
}
// The no-load stop (every hardware session so far: the adapter goes quiet ~3.3 s after the wake, the trigger itself keeps
// listening): the stage notices the quiet adapter, stops the trigger long before the cap and records "stopped at" with the
// highest claimed ask, the highest VBUS and the time of the adapter's last edge. A normal outcome: the row stays a pass.
static void test_ceiling_quiet_adapter_is_stopped_at() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_quiet_at_ms = 3300; f.ceil_vmax_mv = 9100;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return f.ceil_stops > 0; }, 20000), true);
    CHECK_EQ(f.in.now - t0 >= 3300 + sc::kQuietMs, true);     // not before the adapter had been quiet that long
    CHECK_EQ(f.in.now - t0 < sc::kCapMs, true);                // and well before the cap
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Stopped));
    CHECK_EQ(int(r.evidence().svooc_word), 0x028);
    CHECK_EQ(int(r.evidence().svooc_vmax_mv), 9100);
    CHECK_EQ(int(r.evidence().svooc_stop_ms), 3300);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
// The Runner's own guard (here a load behind the K2) stops the trigger: the record names that cause, not the trigger's
// "stopped" (hardware 2026-11-15 read end=aborted why=stopped, which hid the inline latch that ended the session).
static void test_ceiling_runner_guard_names_its_cause() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 1000; f.ceil_partial_word = 0x00F;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
    f.tick(r, 1500);
    f.in.inline_load = true;
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 120000), true);
    CHECK_EQ(f.ceil_stops, 1);
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Aborted));
    CHECK_EQ(int(r.evidence().svooc_why), int(svooc::Abort::Sink));
    CHECK_EQ(int(r.evidence().svooc_word), 0x00F);
}
// After the session the adapter may drop VBUS (hardware 2026-11-15, OnePlus 120 W: 7.98 V -> 0.74 V 80 ms after the release, the
// run then ended "source lost" 10 s later). The stage recovers like a unit boundary: Rd off, Rd on, VBUS back at 5 V, and the run
// goes on with the ceiling's result kept.
static void test_ceiling_vbus_lost_after_the_stage_is_recovered_by_an_rd_cycle() {
    for (const bool more : {false, true}) {
        Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_quiet_at_ms = 3300; f.ceil_vmax_mv = 7983;
        f.ceil_drop_ms = 80;
        ct::Runner r(f);
        const uint32_t sel = ct::bit(A::SuperVooc) | (more ? ct::bit(A::Ufcs) : 0u);
        CHECK_EQ(int(r.start(f.caps, {.selected = sel, .svooc_cap = sc::Mode::On, .level = ct::Level::Deep}, f.in, true)), int(ct::Reason::None));
        run_until(f, r, [&] { return f.fc_requests >= 1; });
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
        const int detaches = f.detaches, attaches = f.attaches_legacy;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        CHECK_EQ(r.reason() != ct::Reason::Lost, true);
        CHECK_EQ(f.detaches > detaches, true);                       // the Rd went off after the stage ...
        if (more) CHECK_EQ(f.attaches_legacy > attaches, true);      // ... and on again for the next unit, which ran
        if (more) CHECK_EQ(f.fc_requests >= 2, true);
        for (const auto& s : r.steps()) CHECK_EQ(s.reason != ct::Reason::Lost, true);
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Stopped));
        CHECK_EQ(int(r.evidence().svooc_word), 0x028);
        CHECK_EQ(int(r.evidence().svooc_vmax_mv), 7983);
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    }
}
// The adapter's own ramp during the stage (hardware: 7.98 V within 60 ms of the accept; 11.1 V with a higher ask) is no fault:
// the stage ends on its own rule and the run closes as without the ramp, with no extra Rd cycle.
static void test_ceiling_adapter_ramp_is_part_of_the_stage() {
    int plain_detaches = -1;
    for (const int ramp : {0, 9000}) {
        Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_quiet_at_ms = 3300; f.ceil_vmax_mv = 9000;
        f.ceil_ramp_mv = ramp;
        ct::Runner r(f);
        ceiling_run(f, r, sc::Mode::On);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
        f.tick(r, 1000);
        if (ramp) CHECK_EQ(f.in.vbus_mv, 9000);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 120000), true);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Stopped));
        CHECK_EQ(int(r.evidence().svooc_word), 0x028);
        if (ramp) CHECK_EQ(f.detaches, plain_detaches); else plain_detaches = f.detaches;
    }
}
// An adapter that stays above vSafe5V after the stop and its exit watch: nothing elevated may be left behind, the run ends
// "UNSAFE: unplug source" (VBUS not safe 5V), with the ceiling's record kept.
static void test_ceiling_vbus_stuck_high_after_the_stage_is_unsafe() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_quiet_at_ms = 3300; f.ceil_vmax_mv = 9000;
    f.ceil_ramp_mv = 9000; f.ceil_ramp_back_ms = 0;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Unsafe || !r.busy(); }, 120000), true);
    CHECK_EQ(int(r.state()), int(ct::State::Unsafe));
    CHECK_EQ(int(r.reason()), int(ct::Reason::Release));
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Stopped));
    CHECK_EQ(int(r.evidence().svooc_word), 0x028);
}
// The adapter never gives VBUS back, whatever the Rd does: the run still ends on its own, never Unsafe, the ceiling kept.
static void test_ceiling_vbus_that_never_returns_ends_the_run() {
    Fake f; f.caps = {}; f.ceil_partial_ms = 2000; f.ceil_partial_word = 0x028; f.ceil_quiet_at_ms = 3300; f.ceil_vmax_mv = 7983;
    f.ceil_drop_ms = 80; f.ceil_drop_forever = true;
    ct::Runner r(f);
    CHECK_EQ(int(r.start(f.caps, {.selected = ct::bit(A::SuperVooc) | ct::bit(A::Ufcs), .svooc_cap = sc::Mode::On, .level = ct::Level::Deep}, f.in, true)),
             int(ct::Reason::None));
    run_until(f, r, [&] { return f.fc_requests >= 1; });
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 1; f.in.vbus_mv = 5000;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 20000), true);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
    CHECK_EQ(f.in.now - t0 < 3300 + sc::kQuietMs + sc::kExitGraceMs + ct::kDetachDarkMs + ct::kRecoverMs + 2000, true);
    CHECK_EQ(int(r.state()), int(ct::State::Stopped));
    CHECK_EQ(int(r.reason()), int(ct::Reason::Lost));             // a dead output is a lost source, not "blocked by PD"
    for (const auto& s : r.steps()) if (s.group == ct::Group::Ufcs) CHECK_EQ(int(s.reason), int(ct::Reason::Lost));
    CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Stopped));
    CHECK_EQ(int(r.evidence().svooc_word), 0x028);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
// A VIVO charger that never answered its first row (no frame in the entry window) speaks nothing the other levels could
// prove: they are skipped with that reason and get no session, as AFC / FCP / SCP / UFCS do. The mode was never offered, so
// the first row is a skip too, never a fail (a Baseus 140 W has no VIVO and must not count one).
static void test_vivo_no_response_skips_the_other_vivo_rows() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Vivo)}, f.in, true);
    run_until(f, r, [&] { return f.fc_requests >= 1; });
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoResponse; f.in.vbus_mv = 5000;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(f.fc_requests, 1);
    CHECK_EQ(r.steps().size(), 4);
    for (size_t i = 0; i < r.steps().size(); ++i) {
        CHECK_EQ(r.steps()[i].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[i].reason, ct::Reason::Request);
        CHECK_EQ(int(r.steps()[i].detail), int(fc::Fail::NoResponse));
        CHECK_EQ(result_layout::is_no_answer(r.steps()[i]), true);
    }
}
// A VIVO charger that answered its 5 V row and then went silent at the next level did offer the mode: that row stays a real
// fail (and the levels after it are skipped), only a first row that never heard the charger is "no reply".
static void test_vivo_that_answered_then_fails_stays_a_fail() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Vivo)}, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[0].verdict == ct::Verdict::Pass && f.fc_requests >= 2; }, 60000), true);
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoResponse; f.in.vbus_mv = 5000;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(r.steps()[1].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[1].reason, ct::Reason::Request);
    CHECK_EQ(int(r.steps()[1].detail), int(fc::Fail::NoResponse));
    CHECK_EQ(result_layout::is_no_answer(r.steps()[1]), false);
    for (size_t i = 2; i < r.steps().size(); ++i) CHECK_EQ(r.steps()[i].verdict, ct::Verdict::Skip);
}
// Baseus 35 W: after a PPS 3.3 V request the unloaded output stops at 3.73 V (13 % over). The step is the source's
// best, so it passes; a source stuck at 4.5 V does not.
static void test_pps_min_step_accepts_unloaded_floor() {
    for (int stuck_mv : {3730, 4500}) {
        Fake f; f.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 60);
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
        for (int n = 0; n < 700; ++n) {
            f.tick(r, 100);
            if (f.in.pd.mv == 3300 && f.in.pd.held) f.in.vbus_mv = stuck_mv;
        }
        bool seen = false;
        for (const auto& st : r.steps())
            if (st.mv == 3300 && !seen) {   // the first one; a failed run skips the later ones
                seen = true;
                CHECK_EQ(st.verdict, stuck_mv == 3730 ? ct::Verdict::Pass : ct::Verdict::Fail);
            }
        CHECK_EQ(seen, true);
    }
}
// The wide unloaded ceiling (+10 %, min 600 mV) belongs to a DOWN-step: an unloaded source cannot sink its output down. An UP-step has no
// such excuse, the source drives the output up itself, so it is judged on the tight +-5 % / 100 mV band: a source that lands 8 % above
// the level it was asked to rise to is out of regulation and must not pass.
static void test_pps_up_step_uses_the_tight_band() {
    for (int over_pct : {3, 8}) {
        Fake f; f.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 60);
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
        bool saw_up = false;
        for (int n = 0; n < 900; ++n) {
            f.tick(r, 100);
            if (f.in.pd.held && f.in.pd.mv > 5000) { f.in.vbus_mv = int(f.in.pd.mv) + int(f.in.pd.mv) * over_pct / 100; saw_up = true; }
        }
        CHECK_EQ(saw_up, true);
        for (const auto& st : r.steps())
            if (st.mv > 5000) {   // the first up-step row
                CHECK_EQ(st.verdict, over_pct == 3 ? ct::Verdict::Pass : ct::Verdict::Fail);
                if (over_pct == 8) { CHECK_EQ(st.reason, ct::Reason::Voltage); CHECK_EQ(ct::over_spec(st), true); }   // 8 % is over vPpsNew + vPpsValid
                break;
            }
    }
}
// pattern output-capped-below-advertised (Baseus FH22 100 W, 2026-11-08): the PPS 5-21 V APDO is accepted at every level but the
// converter stops at 19.4 V. The top steps are Capped (a ceiling, not a silent timeout), the chain goes on to the lower levels, and
// the lower levels pass. Without the cap the same list passes every row.
static void run_pps_only(Fake& f, ct::Runner& r) {
    r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
    for (unsigned n = 0; n < 12000 && r.state() != ct::State::Done; ++n) f.tick(r, 100);
}
static void test_capped_pps_top_is_recorded_and_the_chain_goes_on() {
    Fake f; f.pd_max_mv = 19400; ct::Runner r(f);
    run_pps_only(f, r);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned capped = 0, ran_after = 0, skipped = 0; bool seen_capped = false;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Pps || ct::is_mi_chain(s)) continue;
        if (s.verdict == ct::Verdict::Skip) ++skipped;
        if (s.reason == ct::Reason::Capped) {
            ++capped; seen_capped = true;
            CHECK_EQ(s.verdict, ct::Verdict::Fail);
            CHECK_EQ(s.mv > 19400, true);
            CHECK_EQ(s.measured_mv >= 19300 && s.measured_mv <= 19500, true);   // the ceiling it measured, not a bare timeout
        } else if (seen_capped && s.verdict == ct::Verdict::Pass) ++ran_after;
        if (s.mv <= 19000 && !s.hunt) CHECK_EQ(s.verdict, ct::Verdict::Pass);
    }
    CHECK_EQ(capped >= 1, true);
    CHECK_EQ(ran_after >= 1, true);   // levels after the capped one still ran (and passed)
    CHECK_EQ(skipped, 0);
}
// Review item E: a capped row used to wait out the whole 12 s row timeout although the plateau it is named for was proven after
// kCappedPlateauMs. The verdict now comes when the output has stood on the plateau that long, not at the timeout.
static void test_a_capped_row_does_not_wait_the_full_timeout() {
    Fake f; f.pd_max_mv = 19400; ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
    uint32_t asked_at = 0, capped_at = 0; size_t seen = 0;
    for (unsigned n = 0; n < 12000 && r.state() != ct::State::Done && !capped_at; ++n) {
        f.tick(r, 100);
        for (; seen < f.choices.size(); ++seen) if (!asked_at && f.choices[seen].mv > 19400) asked_at = f.in.now;
        for (const auto& s : r.steps()) if (s.reason == ct::Reason::Capped && !capped_at) capped_at = f.in.now;
    }
    CHECK_EQ(asked_at != 0, true);
    CHECK_EQ(capped_at != 0, true);
    CHECK_EQ(capped_at - asked_at < 8000u, true);   // not the 12 s timeout
    CHECK_EQ(capped_at - asked_at >= ct::kCappedPlateauMs, true);   // but only after the plateau was proven
}
// Hardware 2026-11-11 (Baseus FH22, PPS 21 V row on a source that stops at 19.42 V): the sink's PPS keep-alive re-requests the same
// level every 5 s and `ready` drops for 20-140 ms between its Request and PS_RDY. That reset the plateau just before it reached
// kCappedPlateauMs, every time, so the row waited out the 12 s timeout. The keep-alive of the SAME level keeps the plateau.
struct KaRun { uint32_t asked_at = 0, capped_at = 0; ct::Verdict verdict = ct::Verdict::Pending; ct::Reason reason = ct::Reason::None; };
static KaRun run_21v_row(Fake& f, std::vector<std::pair<uint32_t, int>> script, std::vector<uint32_t> windows, uint32_t until_ms) {
    f.out_script_mv = 21000; f.out_script = std::move(script); f.ka_period_ms = 5000; f.ka_windows = std::move(windows); f.step_ms = 20;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
    KaRun k; size_t seen = 0;
    for (unsigned n = 0; n < 2000000 && r.state() != ct::State::Done; n += f.step_ms) {
        f.tick(r, f.step_ms);
        for (; seen < f.choices.size(); ++seen) if (!k.asked_at && f.choices[seen].mv == 21000) k.asked_at = f.in.now;
        if (!k.asked_at) continue;
        for (const auto& s : r.steps())
            if (s.mv == 21000 && !s.hunt && s.verdict >= ct::Verdict::Pass && !k.capped_at) { k.capped_at = f.in.now; k.verdict = s.verdict; k.reason = s.reason; }
        if (k.capped_at || f.in.now - k.asked_at > until_ms) break;
    }
    return k;
}
static void test_keep_alive_windows_do_not_restart_the_capped_plateau() {
    Fake f;
    const auto k = run_21v_row(f, {{0, 5000}, {2500, 19420}}, {20, 140}, 20000);
    CHECK_EQ(int(k.reason), int(ct::Reason::Capped));
    CHECK_EQ(k.capped_at != 0, true);
    CHECK_EQ(k.capped_at - k.asked_at >= ct::kCappedPlateauMs, true);   // only after the plateau was proven
    CHECK_EQ(k.capped_at - k.asked_at < 9500u, true);                   // ~2.5 s ramp + 5 s plateau, not the 12 s timeout
}
// A slow ramp that pauses on a ledge (3 s, under kCappedPlateauMs) and then rises still passes, keep-alive windows and all.
static void test_a_ledge_shorter_than_the_capped_plateau_still_passes_through_keep_alive() {
    Fake f;
    const auto k = run_21v_row(f, {{0, 5000}, {2000, 15000}, {5000, 15000}, {6000, 21000}}, {20, 140}, 20000);
    CHECK_EQ(int(k.verdict), int(ct::Verdict::Pass));
    CHECK_EQ(int(k.reason), int(ct::Reason::None));
}
// A keep-alive Request that stays unanswered for longer than the bound is not a renewal: the plateau restarts at its PS_RDY, so the
// verdict comes from the row timeout as it did.
static void test_a_long_unanswered_keep_alive_restarts_the_plateau() {
    Fake f;
    const auto k = run_21v_row(f, {{0, 5000}, {2500, 19420}}, {2500}, 20000);
    CHECK_EQ(int(k.reason), int(ct::Reason::Capped));
    CHECK_EQ(k.capped_at - k.asked_at >= 11500u, true);
}
static void test_an_uncapped_pps_run_has_no_capped_step() {
    Fake f; ct::Runner r(f);
    run_pps_only(f, r);
    for (const auto& s : r.steps())
        if (s.algorithm == A::Pps && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(s.reason != ct::Reason::Capped, true); }
}
// A source that never moves off 5 V did not answer the request: that stays a plain timeout (nothing is capped at vSafe5V), and the
// rest of the chain is skipped as before.
static void test_a_pps_stuck_at_5v_is_a_timeout_not_capped() {
    Fake f; f.pd_max_mv = 5000; ct::Runner r(f);
    run_pps_only(f, r);
    bool timeout = false;
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.reason != ct::Reason::Capped, true);
        timeout |= s.algorithm == A::Pps && s.reason == ct::Reason::Timeout;
    }
    CHECK_EQ(timeout, true);
}
// pattern burst-mode-ripple-at-20v: an unloaded charger in burst mode swings VBUS around its level (TOPADRE 65 W: 18.39-20.70 V,
// mean 19.80 V, 22 % of the 20 Hz samples outside +-5 %). The fixed PD band is judged on a short mean, not on every sample.
// Runs the Pd3Fixed 20 V row with vbus_at(n) applied once per 100 ms tick until the row has a verdict; returns its index.
template <class VbusAt>
static size_t drive_fixed_20v(Fake& f, ct::Runner& r, VbusAt vbus_at, unsigned max_ticks = 1500) {
    r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true);
    size_t row = SIZE_MAX;
    for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].algorithm == A::Pd3Fixed && r.steps()[n].mv == 20000 && !r.steps()[n].hunt && row == SIZE_MAX) row = n;
    CHECK_EQ(row != SIZE_MAX, true);
    unsigned k = 0;   // ticks since the 20 V contract: vbus_at(k)
    for (unsigned n = 0; n < max_ticks; ++n) {
        if (f.in.pd.held && f.in.pd.mv == 20000) f.in.vbus_mv = vbus_at(k++);
        f.tick(r, 100);
        const auto v = r.steps()[row].verdict;
        if (v == ct::Verdict::Pass || v == ct::Verdict::Fail || v == ct::Verdict::Skip) break;
    }
    return row;
}
static void test_fixed_band_judges_a_burst_mode_ripple_on_its_mean() {
    // +-1.2 V around 19.8 V, alternating per tick: 18.6 V is 7 % low, 21.0 V is in band; the mean is 19.5-20.1 V.
    Fake f; ct::Runner r(f);
    const size_t row = drive_fixed_20v(f, r, [](unsigned n) { return n % 2 ? 21000 : 18600; });
    CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Pass);
    CHECK_EQ(r.steps()[row].measured_mv >= 19400 && r.steps()[row].measured_mv <= 20200, true);   // the row records the window mean

    // The same ripple across a quiet hold: the 1 s hold is judged on the mean too.
    Fake g; ct::Runner gr(g);
    const size_t grow = drive_fixed_20v(g, gr, [](unsigned n) { return n < 8 ? 19900 : n % 2 ? 21000 : 18600; });
    CHECK_EQ(gr.steps()[grow].verdict, ct::Verdict::Pass);
}
static void test_fixed_band_still_fails_a_steady_low_or_high_level() {
    for (int mv : {18500, 21500}) {   // 7.5 % low / 7.5 % high: the mean is out of band
        Fake f; ct::Runner r(f);
        const size_t row = drive_fixed_20v(f, r, [mv](unsigned) { return mv; });
        CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Fail);
        CHECK_EQ(r.steps()[row].reason, ct::Reason::Timeout);
        CHECK_EQ(std::abs(int(r.steps()[row].measured_mv) - mv) < 100, true);
    }
    // In Holding a level that drops out of band fails as Voltage once the window mean follows it (a few samples: the cost of the mean).
    Fake g; ct::Runner gr(g);
    const size_t grow = drive_fixed_20v(g, gr, [](unsigned n) { return n < 4 ? 19900 : 18500; });
    CHECK_EQ(gr.steps()[grow].verdict, ct::Verdict::Fail); CHECK_EQ(gr.steps()[grow].reason, ct::Reason::Voltage);
}
static void test_fixed_band_keeps_the_per_sample_overvoltage_guards() {
    const auto ripple_then_spike = [](unsigned n) { return n < 6 ? 19900 : n == 6 ? 25000 : 19900; };   // 100 mV off: the whole hold
    {   // no cap or cable in the way: one 25 V sample is a gross excursion and fails the hold at once (it did before)
        Fake f; ct::Runner r(f);
        const size_t row = drive_fixed_20v(f, r, ripple_then_spike);
        CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[row].reason, ct::Reason::Voltage);
        CHECK_EQ(r.steps()[row].measured_mv, 25000);
    }
    {   // the K2's own monitor ceiling: OverCap, per sample, ends the run
        Fake f; f.in.cap_mv = 22000; ct::Runner r(f);   // abort line 23.1 V: the 25 V sample is over it
        const size_t row = drive_fixed_20v(f, r, ripple_then_spike);
        CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[row].reason, ct::Reason::OverCap);
    }
    {   // a 20 V cable (21 V measured limit): CableLimit, per sample
        Fake f; f.in.cable_mv = 20000; ct::Runner r(f);
        const size_t row = drive_fixed_20v(f, r, ripple_then_spike);
        CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[row].reason, ct::Reason::CableLimit);
    }
}
static void test_missing_samples_and_wrap() {
    Fake f; f.in.now = 0xfffffc00; f.noise_mv = 25; ct::Runner r(f);   // not flat: the row has a hold
    r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Holding; }), true);   // the 32-bit clock wraps while the unit attaches
    read_only(r, f);
    f.tick(r, 100);
    f.in.now += 1000; r.poll(f.in, f.caps);   // the gap starts the whole hold again
    f.tick(r, 900); CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Running);
    f.tick(r, 100); CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
static void test_pps_renewal() {
    Fake f; f.noise_mv = 25; ct::Runner r(f);   // not flat: the whole hold
    r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 300 && !(r.index() == 5 && r.state() == ct::State::Holding); ++n)
        f.tick(r, 100);
    CHECK_EQ(r.steps()[5].verdict, ct::Verdict::Running);
    CHECK_EQ(r.state(), ct::State::Holding);
    f.in.pd.state = pd::SinkState::Requesting;
    f.tick(r, 200);
    CHECK_EQ(r.steps()[5].verdict, ct::Verdict::Running);
    f.in.pd.state = pd::SinkState::Transition;
    f.tick(r, 200);
    CHECK_EQ(r.steps()[5].verdict, ct::Verdict::Running);
    f.in.pd.state = pd::SinkState::Ready;
    f.tick(r, 100);
    CHECK_EQ(r.steps()[5].verdict, ct::Verdict::Pass);
}
static void test_read_revision() {
    Fake f; f.noise_mv = 25; ct::Runner r(f);   // not flat: the first row has a hold
    CHECK_EQ(r.run_id(), 0); CHECK_EQ(r.revision(), 0);
    r.start(f.caps, kPd, f.in, false);
    CHECK_EQ(r.run_id(), 0); CHECK_EQ(r.revision(), 1);
    r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(r.run_id(), 1); CHECK_EQ(r.revision(), 2);
    const auto* storage = r.steps().data();
    const auto r0 = r.revision();
    f.tick(r, 100);
    CHECK_EQ(r.state(), ct::State::Baseline); CHECK_EQ(r.revision(), r0);   // the START settle is a timer only
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Detach; }), true);
    const auto detaching = r.revision();
    CHECK_EQ(detaching, r0 + 1);
    f.tick(r, 500);
    CHECK_EQ(r.state(), ct::State::Detach); CHECK_EQ(r.revision(), detaching);   // waiting for the source to drop is not a stored result
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Holding; }), true);
    const auto holding = r.revision();
    f.tick(r, 100);
    CHECK_EQ(r.revision(), holding);   // holding timers are not stored results
    r.cancel(f.in);
    read_only(r, f);
    CHECK_EQ(r.revision(), holding + 1);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped; }), true);
    const auto stopped = r.revision();
    f.tick(r, 1000);
    CHECK_EQ(r.revision(), stopped);
    r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(r.run_id(), 2); CHECK_EQ(r.revision(), stopped + 1);
    CHECK_EQ(r.steps().data() == storage, true);
}
static void test_selection() {
    ct::Options options;
    CHECK_EQ(options.selected, ct::kDefaultAlgorithms);
    CHECK_EQ(options.contains(A::Pd30Revision) || options.contains(A::Pd31Revision) || options.contains(A::Pd32Revision), false);
    options.selected = ct::kAllAlgorithms;
    for (unsigned i = 0; i < unsigned(A::Count); ++i) {
        const auto a = static_cast<A>(i);
        CHECK_EQ(options.contains(a), true);
        options.selected ^= ct::bit(a); CHECK_EQ(options.contains(a), false);
        Fake f; ct::Runner r(f); r.start(f.caps, options, f.in, true);
        for (const auto& s : r.steps()) CHECK_EQ(s.algorithm == a, false);
        options.selected ^= ct::bit(a); CHECK_EQ(options.contains(a), true);
    }
    CHECK_EQ(ct::bit(A::Count), 0); CHECK_EQ(options.contains(A::Count), false);
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = 0}, f.in, true), ct::Reason::EmptySelection);
    CHECK_EQ(r.start(f.caps, {.selected = 1u << 31}, f.in, true), ct::Reason::EmptySelection);
    CHECK_EQ(r.steps().empty(), true); CHECK_EQ(r.run_id(), 0);
    CHECK_EQ(ct::Runner::preview(f.caps, {.selected = 0}, f.in).refusal, ct::Reason::EmptySelection);
    CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Vivo) | (1u << 31)}, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }), true);
    const auto revision = r.revision(), run = r.run_id();
    CHECK_EQ(r.evidence().selected, ct::bit(A::Vivo));
    CHECK_EQ(r.start(f.caps, {.selected = 0}, f.in, true), ct::Reason::EmptySelection);
    CHECK_EQ(r.revision(), revision); CHECK_EQ(r.run_id(), run); CHECK_EQ(r.reason(), ct::Reason::None);
    CHECK_EQ(r.steps()[0].algorithm, A::Vivo); CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
}
static void test_selected_skip_without_operations() {
    Fake f; f.in.reported = {.valid = true, .rev_major = 3, .rev_minor = 2, .ver_major = 1, .ver_minor = 7};
    const uint32_t mask = ct::bit(A::Pd30Revision) | ct::bit(A::Pd31Revision) | ct::bit(A::Pd32Revision);
    ct::Runner r(f);
    const auto preview = ct::Runner::preview(f.caps, {.selected = mask}, f.in);
    CHECK_EQ(preview.total, 3); CHECK_EQ(preview.skipped, 3); CHECK_EQ(preview.runnable, 0);
    CHECK_EQ(f.records.size(), 0); CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
    r.start(f.caps, {.selected = mask}, f.in, true); f.tick(r, 5000);
    CHECK_EQ(r.state(), ct::State::Done); CHECK_EQ(r.steps().size(), 3);
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.verdict, ct::Verdict::Skip);
        CHECK_EQ(s.reason, ct::Reason::RevisionUntestable);
        CHECK_EQ(s.pos + s.mv + s.ma + s.measured_mv + s.pdo, 0);
        CHECK_EQ(std::string_view(ct::explanation(s)).empty(), false);
    }
    CHECK_STR(ct::explanation(r.steps()[0]), "no own PD3.0 test");
    CHECK_STR(ct::explanation(r.steps()[2]), "no own PD3.2 test");
    CHECK_EQ(f.records.size(), 3); CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
    CHECK_EQ(r.evidence().wire_rev, 2); CHECK_EQ(r.evidence().reported.rev_minor, 2);
    read_only(r, f);
}
static void test_wire_classes_and_feature_evidence() {
    for (unsigned wire : {1u, 2u, 3u}) {
        Fake f; f.caps.spec_rev = wire; ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pd2Fixed) | ct::bit(A::Pd3Fixed)}, f.in, true);
        f.tick(r, 50000);
        unsigned passed = 0;
        for (const auto& s : r.steps()) {
            if (ct::is_mi_chain(s)) continue;   // no SVID 0x2717 here: the chain row reads so
            passed += s.verdict == ct::Verdict::Pass;
            if (s.verdict == ct::Verdict::Pass) CHECK_EQ(s.algorithm, wire == 1 ? A::Pd2Fixed : A::Pd3Fixed);
            else { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::RevisionUntestable); }
        }
        CHECK_EQ(passed, wire == 3 ? 0 : 5);   // the 5 fixed rows; the 20 V 6 A hunt row (a fixed PDO never advertises 6 A) is dropped, 6 before 2026-11-07
        CHECK_EQ(f.pd_requests, passed); CHECK_EQ(f.fc_requests, 0);
    }
    Fake f; f.caps.pdos[0].raw |= 1u << 23;
    f.in.reported = {.valid = true, .rev_major = 3, .rev_minor = 1, .ver_major = 1, .ver_minor = 0};
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    CHECK_EQ(r.evidence().flags & ct::PpsOffer, ct::PpsOffer);
    CHECK_EQ(r.evidence().flags & ct::EprCapable, ct::EprCapable);
    CHECK_EQ(r.evidence().flags & ct::EprTable, 0);
    CHECK_EQ(r.evidence().flags & ct::SprAvsOffer, 0);
    CHECK_EQ(r.evidence().wire_rev, 2); CHECK_EQ(r.evidence().reported.rev_minor, 1);
    const auto e = r.evidence();
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests == 1; }), true);
    f.in.reported.rev_minor = 2; f.caps.spec_rev = 1;
    f.tick(r, 700);
    CHECK_EQ(f.pd_requests, 1); CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[0].reason, ct::Reason::CapsChanged);
    CHECK_EQ(r.evidence().reported.rev_minor, e.reported.rev_minor);
    CHECK_EQ(r.evidence().raw_header, e.raw_header); CHECK_EQ(r.evidence().session, e.session);
}
// Class B (20 V) is part of the default selection; its rows plan after the QC2 / QC3 rows of the same unit.
static void test_qc_class_b_is_in_the_default_selection() {
    CHECK_EQ(ct::Options{}.contains(A::Qc2ClassB), true);
    CHECK_EQ(ct::Options{}.contains(A::Qc3ClassB), true);
    CHECK_EQ((ct::kDefaultAlgorithms & ct::bit(A::Qc2ClassB)) != 0, true);
    Fake f; f.caps = {}; ct::Runner r(f);
    r.start(f.caps, {}, f.in, true);
    size_t last_qc2 = 0, first_qc2b = SIZE_MAX, last_qc3 = 0, first_qc3b = SIZE_MAX;
    for (size_t n = 0; n < r.steps().size(); ++n) {
        const auto a = r.steps()[n].algorithm;
        if (a == A::Qc2) last_qc2 = n;
        if (a == A::Qc2ClassB && first_qc2b == SIZE_MAX) first_qc2b = n;
        if (a == A::Qc3) last_qc3 = n;
        if (a == A::Qc3ClassB && first_qc3b == SIZE_MAX) first_qc3b = n;
    }
    CHECK_EQ(first_qc2b != SIZE_MAX && first_qc2b > last_qc2, true);
    CHECK_EQ(first_qc3b != SIZE_MAX && first_qc3b > last_qc3, true);
}
// A Class A charger (12 V top) never reaches 20 V: the Class B rows are neutral skips ("Class A only"), not failures. The rows
// below 20 V in the QC3 Class B ramp are real (they pass); the 12 V / 5 V rows that follow the missing 20 V are skipped the same way.
static void test_class_b_on_a_class_a_charger_is_a_neutral_skip() {
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {}; f.fc_max_mv = 12000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        unsigned skipped = 0, failed = 0, passed = 0;
        for (const auto& s : r.steps()) {
            failed += s.verdict == ct::Verdict::Fail;
            passed += s.verdict == ct::Verdict::Pass;
            if (s.verdict == ct::Verdict::Skip) { ++skipped; CHECK_EQ(s.reason, ct::Reason::ClassAOnly); }
        }
        CHECK_EQ(failed, 0u);
        if (a == A::Qc2ClassB) { CHECK_EQ(skipped, 1u); CHECK_EQ(passed, 0u); }
        else { CHECK_EQ(skipped, 3u); CHECK_EQ(passed, 0u); }   // 20 V first: it and its 12 V / 5 V down leg skip
    }
    CHECK_STR(ct::name(ct::Reason::ClassAOnly), "Class A only (no 20 V)");
    // The default run: QC2 / QC3 pass, Class B reads as skips, the run has no failed row.
    Fake f; f.caps = {}; f.fc_max_mv = 12000;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::kDefaultAlgorithms & (ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB))}, f.in, true);
    f.tick(r, 300000);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Fail, false);
}
// pattern qc3-20v-without-qc2-20v (Baseus CJ11): QC3 Class B reaches 20 V, QC2's discrete 20 V level does not. The charger is Class B,
// so the QC2 Class B 20 V row is a real fail ("20 V via QC3 only"), whichever unit ran first.
static void test_qc2_class_b_miss_on_a_qc3_class_b_charger_is_a_fail() {
    for (const bool qc3_first : {false, true}) {
        Fake f; f.caps = {}; f.qc2_no_20v = true;
        ct::Runner r(f);
        ct::Options o{.selected = ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB)};
        if (qc3_first) { o.units.u[0] = ct::Unit::Qc3; o.units.u[1] = ct::Unit::Qc2; o.units.n = 2; }
        r.start(f.caps, o, f.in, true);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        bool qc2b = false, qc3b20 = false;
        for (const auto& s : r.steps()) {
            if (s.algorithm == A::Qc2ClassB && s.mv == 20000) {
                qc2b = true; CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::Qc3Only20V);
            }
            if (s.algorithm == A::Qc3ClassB && s.mv == 20000) { qc3b20 = true; CHECK_EQ(s.verdict, ct::Verdict::Pass); }
        }
        CHECK_EQ(qc2b && qc3b20, true);
    }
    CHECK_STR(ct::name(ct::Reason::Qc3Only20V), "20 V via QC3 only");
}
// JT-P18 USB-C (2026-11-07): the port speaks no QC, QC2 5/9/12 V all end "no handshake". "Class A only" claims the charger does QC2
// and tops out at 12 V: with no QC2 handshake in the run the Class B 20 V row is "no reply" like the Class A rows (a skip, dim, not
// a fail), never the neutral skip. Class B selected alone (no Class A rows to learn from) keeps the neutral skip.
static void test_qc2_class_b_after_a_failed_qc2_handshake_is_not_class_a_only() {
    {
        Fake f; f.caps = {}; f.no_handshake_proto = fc::Proto::Qc2;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        unsigned a_rows = 0, b_rows = 0;
        for (const auto& s : r.steps()) {
            // the 5 V row opens the session and gets nothing back; 9 V / 12 V and the Class B row are skipped with it
            if (s.algorithm == A::Qc2) ++a_rows;
            if (s.algorithm == A::Qc2ClassB) ++b_rows;
            CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Request);
            CHECK_EQ(s.detail, static_cast<uint8_t>(fc::Fail::NoHandshake));
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        CHECK_EQ(a_rows, 3u); CHECK_EQ(b_rows, 1u);
        CHECK_EQ(f.fc_requests, 1);
    }
    {
        Fake f; f.caps = {}; f.no_handshake_proto = fc::Proto::Qc2;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc2ClassB)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::ClassAOnly); }
    }
}
// A charger that does reach 20 V passes the Class B rows as before.
static void test_class_b_pass_on_a_class_b_charger_stays_a_pass() {
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict, ct::Verdict::Pass);
        bool asked20 = false;
        for (const int mv : f.fc_mvs) asked20 |= mv == 20000;
        CHECK_EQ(asked20, true);
    }
}
// A Class A charger answers the 20 V request and stays at 12 V: the row ends as the same neutral skip after ~3 s (not the 12 s QC3 /
// 15 s QC2 timeout). A VBUS that leaves the 12 V band at any point (a slow Class B charger) keeps the full timeout.
static size_t row_at_20v(const ct::Runner& r) {
    for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].mv == 20000) return n;
    return SIZE_MAX;
}
static void test_class_b_row_on_a_charger_stuck_at_12v_ends_early() {
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {}; f.fc_max_mv = 12000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        const size_t k = row_at_20v(r);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict == ct::Verdict::Running; }, 60000), true);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict != ct::Verdict::Running; }, 60000), true);
        CHECK_EQ(f.in.now - t0 <= 4000, true);
        CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[k].reason, ct::Reason::ClassAOnly);
    }
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {}; f.fc_max_mv = 12000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        const size_t k = row_at_20v(r);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict == ct::Verdict::Running; }, 60000), true);
        const uint32_t t0 = f.in.now;
        f.tick(r, a == A::Qc2ClassB ? 500 : ct::kClassAStuckMs - 500); f.in.vbus_mv = 14000;   // it moved: this is no Class A top
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict != ct::Verdict::Running; }, 60000), true);
        CHECK_EQ(f.in.now - t0 >= 11000, true);
        CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[k].reason, ct::Reason::ClassAOnly);
    }
}
// The QC2 20 V code on a Class A charger: a flat 12 V ends the row after kClassAStuckQc2Ms, one that still moves after kClassAStuckMs. QC3 climbs
// and keeps its time.
static void test_qc2_20v_on_a_flat_12v_ends_sooner() {
    const auto run = [](A a, int ripple) {
        Fake f; f.caps = {}; f.fc_max_mv = 12000; f.step_ms = 20;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        const size_t k = row_at_20v(r);
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict == ct::Verdict::Running && f.in.vbus_mv >= 11900; }, 60000), true);
        const uint32_t t0 = f.in.now;
        for (int n = 0; r.steps()[k].verdict == ct::Verdict::Running && n < 1000; ++n) { f.in.vbus_mv = 12000 + (n / 5 % 2) * ripple; f.tick(r, 20); }
        CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[k].reason, ct::Reason::ClassAOnly);
        return f.in.now - t0;
    };
    const uint32_t flat = run(A::Qc2ClassB, 0), noise = run(A::Qc2ClassB, 8), moves = run(A::Qc2ClassB, 40), qc3 = run(A::Qc3ClassB, 0);
    CHECK_EQ(flat + 120 >= ct::kClassAStuckQc2Ms && flat <= ct::kClassAStuckQc2Ms + 40, true);
    CHECK_EQ(noise, flat);
    CHECK_EQ(moves + 120 >= ct::kClassAStuckMs && moves <= ct::kClassAStuckMs + 40, true);
    CHECK_EQ(qc3 + 120 >= ct::kClassAStuckMs, true);
}
// A QC3 row back at 5 V from a raised level closes on the raised rows' proof (kLegacyHoldRaisedMs, the last 100 ms flat); an output that still
// moves keeps the whole hold.
static void test_qc3_back_at_5v_closes_like_a_raised_row() {
    for (const bool flat : {true, false}) {
        Fake f; ct::Runner r(f); f.caps = {}; f.fc_max_mv = 12000; f.step_ms = 20;
        r.start(f.caps, {.selected = ct::bit(A::Qc3)}, f.in, true);
        size_t k = SIZE_MAX;
        CHECK_EQ(run_until(f, r, [&] {
            for (size_t n = 1; n < r.steps().size(); ++n) if (r.steps()[n].mv == 5000 && r.steps()[n].verdict == ct::Verdict::Running) k = n;
            return k != SIZE_MAX; }, 200000), true);
        if (k == SIZE_MAX) return;
        const uint32_t t0 = f.in.now;
        for (int n = 0; r.steps()[k].verdict == ct::Verdict::Running && n < 1000; ++n) {
            if (!flat) f.in.vbus_mv = 5030 - (n % 3) * 30;
            f.tick(r, 20);
        }
        CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Pass);
        CHECK_EQ(f.in.now - t0 >= ct::kLegacyHoldRaisedMs, true);
        CHECK_EQ(f.in.now - t0 < ct::kLegacyHoldRaisedMs + 100, flat);
        if (!flat) CHECK_EQ(f.in.now - t0 >= 480, true);
    }
}
// The same for the last 5 V row of UFCS (behind 11 V) and of SCP (behind 4.5 V). The full hold stays for an output that still moves, for a port that cut its output in
// this run and for a 5 V row asked at 5 V whose level moved.
static void test_ufcs_and_scp_back_at_5v_close_like_a_raised_row() {
    enum Case { Flat, Moves, AfterCut, From5V };
    for (const A a : {A::Ufcs, A::Scp}) for (const Case c : {Flat, Moves, AfterCut, From5V}) {
        Fake f; ct::Runner r(f); f.caps = {}; f.fc_max_mv = 12000; f.step_ms = 20;
        if (c == AfterCut) { f.cut_on_requests = {1}; f.cut_delay_ms = 40; }
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(a)}, f.in, true), ct::Reason::None);
        size_t k = SIZE_MAX;
        CHECK_EQ(run_until(f, r, [&] {
            bool raised = false;
            for (size_t n = 0; n < r.steps().size(); ++n) {
                const ct::Step& s = r.steps()[n];
                raised |= s.mv > 5500 && s.verdict == ct::Verdict::Pass;
                if (s.mv == 5000 && s.verdict == ct::Verdict::Running && raised == (c != From5V)) k = n;
            }
            return k != SIZE_MAX; }, 200000), true);
        if (k == SIZE_MAX) return;
        const uint32_t t0 = f.in.now;
        for (int n = 0; r.steps()[k].verdict == ct::Verdict::Running && n < 1000; ++n) {
            if (c == Moves) f.in.vbus_mv = 5030 - (n % 3) * 30;
            if (c == From5V) f.in.vbus_mv = 5150;
            f.tick(r, 20);
        }
        CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Pass);
        const uint32_t took = f.in.now - t0;
        CHECK_EQ(took >= ct::kLegacyHoldRaisedMs, true);
        CHECK_EQ(took < ct::kLegacyHoldRaisedMs + 100, c == Flat);
        if (c != Flat) CHECK_EQ(took >= 440, true);   // the first row is seen running a few ticks into its hold
    }
}
// The QC3 climb on a charger whose QC2 20 V row held 12 V in this run: pulses unanswered on a flat 12 V end it at the first plateau, with the
// rows, verdicts and levels of the long way. No QC2 verdict, one from an output that fell back to 5 V, a climb without unanswered pulses or a
// moving output: the long way.
static void test_qc3_climb_ends_on_the_first_plateau_behind_a_qc2_class_a_row() {
    constexpr uint32_t kQc3All = ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB), kAll = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | kQc3All;
    struct Out { uint32_t ms; int verdict, reason, mv; };
    auto run = [](uint32_t selected, int pending, bool fell_back = false, bool moves = false, int beyond = 0) {
        Fake f; ct::Runner r(f); f.caps = {}; f.fc_max_mv = 12000; f.qc2_top_12v = !fell_back; f.qc2_no_20v = fell_back; f.step_ms = 20;
        r.start(f.caps, {.selected = selected}, f.in, true);
        size_t k = SIZE_MAX;
        CHECK_EQ(run_until(f, r, [&] {
            for (size_t n = 0; n < r.steps().size(); ++n)
                if (r.steps()[n].algorithm == A::Qc3ClassB && r.steps()[n].mv == 20000 && r.steps()[n].verdict == ct::Verdict::Running) k = n;
            return k != SIZE_MAX && !f.fc_mvs.empty() && f.fc_mvs.back() == 20000; }, 200000), true);
        if (k == SIZE_MAX) return Out{};
        f.in.fc_state = fc::State::Negotiating; f.in.fc_pending_mv = pending;
        const uint32_t t0 = f.in.now;
        if (beyond) { f.tick(r, 250); f.in.vbus_mv = beyond; f.in.fc_pending_mv = 0; f.in.fc_state = fc::State::Active; }
        for (int n = 0; r.steps()[k].verdict == ct::Verdict::Running && n < 1000; ++n) {
            if (moves) f.in.vbus_mv = 11900 + (n % 4) * 60;
            f.tick(r, 20);
        }
        const auto& s = r.steps()[k];
        return Out{f.in.now - t0, int(s.verdict), int(s.reason), s.measured_mv};
    };
    const Out quick = run(kAll, 2000), slow = run(kAll, 0);
    CHECK_EQ(quick.ms >= ct::kClassATopMs && quick.ms <= ct::kClassATopMs + 100, true);
    CHECK_EQ(slow.ms + 40 >= ct::kClassAStuckMs, true);
    CHECK_EQ(quick.reason, int(ct::Reason::ClassAOnly)); CHECK_EQ(quick.verdict, int(ct::Verdict::Skip));
    CHECK_EQ(quick.verdict == slow.verdict && quick.reason == slow.reason && quick.mv == slow.mv, true);
    CHECK_EQ(run(kAll, ct::kClassATopPendingMv - 1).ms + 40 >= ct::kClassAStuckMs, true);
    CHECK_EQ(run(kQc3All, 2000).ms + 40 >= ct::kClassAStuckMs, true);
    CHECK_EQ(run(kAll, 2000, true).ms + 40 >= ct::kClassAStuckMs, true);
    CHECK_EQ(run(kAll, 2000, false, true).ms + 40 >= ct::kClassAStuckMs, true);
    CHECK_EQ(run(kAll, 2000, false, false, 20000).verdict, int(ct::Verdict::Pass));   // it climbs on 250 ms late: not cut
}
static std::vector<int> grid_keys(const ct::Runner& r);
// QC2 held 12 V under the 20 V code: QC3 asks its 20 V from its 12 V row. The run order changes, no verdict, reason, level or grid place does.
static void test_qc3_asks_20v_from_its_12v_row_behind_a_qc2_class_a_row() {
    enum Shape { ClassA, OnlyByQc3, Top13V5, Cut, StaysUp, ClassB };
    struct Out { std::vector<int> qc3, rows; std::vector<int> grid; int max; };
    constexpr uint32_t kAll = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB) | ct::bit(A::Qc3Plus);
    auto run = [](Shape c, bool early) {
        Fake f; ct::Runner r(f); f.caps = {}; f.step_ms = 20;
        f.qc2_top_12v = c != ClassB; f.fc_max_mv = c == ClassA || c == StaysUp || c == Cut ? 12000 : 0;
        f.no_response_proto = fc::Proto::Qc3Plus; f.model_held = true;
        r.start(f.caps, with_units(kAll, {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus}), f.in, true);
        size_t asked = 0; bool hit = false;
        for (unsigned n = 0; n < 20000 && r.busy(); ++n) {
            if (!early) for (const auto& s : r.steps()) if (s.algorithm == A::Qc2ClassB && s.measured_mv) const_cast<ct::Step&>(s).measured_mv = 11000;   // no "held 12 V"
            if (f.fc_mvs.size() != asked) {
                asked = f.fc_mvs.size();
                const bool q3 = f.protocols.back() == fc::Proto::Qc3;
                if (q3 && f.fc_mvs.back() == 20000 && (c == ClassA || c == StaysUp)) { f.in.fc_state = fc::State::Negotiating; f.in.fc_pending_mv = 2000; }
                if (q3 && f.fc_mvs.back() == 20000 && c == Top13V5) {
                    f.in.vbus_mv = 13561; f.tick(r, 60);
                    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoBand; f.in.vbus_mv = 7300;
                }
                if (q3 && f.fc_mvs.back() == 20000 && c == Cut) {
                    f.in.fc_state = fc::State::Negotiating; f.in.fc_pending_mv = 2000;
                    if (!hit) { hit = true; f.tick(r, 60); f.in.vbus_mv = 3000; f.tick(r, 40); f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::SourceLost; }
                }
                if (q3 && c == StaysUp && !hit && asked > 1 && f.fc_mvs[asked - 2] == 20000 && f.fc_mvs.back() == 9000) {
                    hit = true; f.in.vbus_mv = 12000; f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoBand;
                }
            }
            f.tick(r, 20);
        }
        CHECK_EQ(r.state(), ct::State::Done);
        Out o{{}, {}, grid_keys(r), 0};
        for (size_t n = 0; n < f.fc_mvs.size(); ++n) if (f.protocols[n] == fc::Proto::Qc3) o.qc3.push_back(f.fc_mvs[n]);
        for (const auto& s : r.steps()) { o.rows.push_back(int(s.verdict) * 65536 + int(s.reason)); if (s.algorithm == A::Qc3ClassB && s.mv == 20000) o.max = s.measured_mv; }
        return o;
    };
    using V = std::vector<int>;
    const auto same = [&](Shape c) {
        const Out a = run(c, true), b = run(c, false);
        CHECK_EQ(a.rows == b.rows, true); CHECK_EQ(a.grid == b.grid, true); CHECK_EQ(a.max, b.max);
        return a;
    };
    CHECK_EQ(run(ClassA, false).qc3 == V({5000, 9000, 12000, 9000, 5000, 20000}), true);
    const Out top = same(ClassA);
    CHECK_EQ(top.qc3 == V({5000, 9000, 12000, 20000, 9000, 5000}), true); CHECK_EQ(top.max, 12000);
    CHECK_EQ(same(OnlyByQc3).qc3 == V({5000, 9000, 12000, 20000, 12000, 9000, 5000, 5000}), true);   // the 5 V behind 20 V is QC3 Class B's own
    const Out high = same(Top13V5);   // the engine ended the session: the way down is a session of its own
    CHECK_EQ(high.qc3 == V({5000, 9000, 12000, 20000, 9000, 5000}), true); CHECK_EQ(high.max, 13561);
    const Out cut = run(Cut, true);   // forgotten, asked again in its old place
    CHECK_EQ(cut.qc3 == V({5000, 9000, 12000, 20000, 9000, 5000, 20000}), true);
    CHECK_EQ(cut.rows == top.rows, true); CHECK_EQ(cut.max, 12000);
    const Out up = run(StaysUp, true);   // the way down fails: once more in its own session
    CHECK_EQ(up.qc3 == V({5000, 9000, 12000, 20000, 9000, 9000, 5000}), true); CHECK_EQ(up.rows == top.rows, true);
    CHECK_EQ(same(ClassB).qc3 == V({5000, 9000, 12000, 9000, 5000, 20000, 12000, 5000}), true);   // QC2 passed 20 V: the order as planned
}
// The K2's own ceiling stays in front of the 20 V request: a run whose cap is below 20 V skips the row (OverCap) and never asks.
static void test_class_b_keeps_the_voltage_ceiling_in_front() {
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {}; f.in.cap_mv = 15000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const int mv : f.fc_mvs) CHECK_EQ(mv < 20000, true);
        for (const auto& s : r.steps()) if (s.mv == 20000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::OverCap); }
    }
}
// QC3 Class B climbs to 20 V from 5 V (its first row since 2026-12-08): the Class A verdict counts the dwell in the 12 V band, not the
// time since the row began, so a charger that took 3 s to reach 12 V still ends kClassAStuckMs after it got there.
static void test_qc3_class_b_stuck_time_counts_from_the_12v_band() {
    Fake f; f.caps = {}; f.fc_max_mv = 12000;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc3ClassB)}, f.in, true);
    const size_t k = row_at_20v(r);
    CHECK_EQ(k, 0u);
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict == ct::Verdict::Running && f.fc_requests > 0; }, 60000), true);
    f.in.vbus_mv = 8000; f.tick(r, 3000);   // still on its way up
    CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Running);
    f.in.vbus_mv = 12000;
    const uint32_t t12 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict != ct::Verdict::Running; }, 60000), true);
    CHECK_EQ(f.in.now - t12 >= ct::kClassAStuckMs, true);
    CHECK_EQ(f.in.now - t12 <= ct::kClassAStuckMs + 300, true);
    CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[k].reason, ct::Reason::ClassAOnly);
    for (const auto& s : r.steps()) CHECK_EQ(int(s.reason), int(ct::Reason::ClassAOnly));   // the down leg reads Class A too
}
// The engine ends the climb at the charger's top and releases D+/D-: the row records the last reading of the climb, not the
// voltage the release fell to (2026-12-28: the QC3 maximum the Results show).
static void test_qc3_class_b_records_the_top_of_its_climb() {
    Fake f; f.caps = {}; f.fc_max_mv = 12000;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc3ClassB)}, f.in, true);
    const size_t k = row_at_20v(r);
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict == ct::Verdict::Running && f.fc_requests > 0; }, 60000), true);
    f.in.vbus_mv = 13561; f.tick(r, 400);
    CHECK_EQ(r.steps()[k].verdict, ct::Verdict::Running);
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoBand; f.in.vbus_mv = 7300;
    CHECK_EQ(run_until(f, r, [&] { return r.steps()[k].verdict != ct::Verdict::Running; }, 1000), true);
    CHECK_EQ(int(r.steps()[k].reason), int(ct::Reason::ClassAOnly));
    CHECK_EQ(r.steps()[k].measured_mv, 13561);
}
// A QC3 Class B 20 V row that opens its own session and gets no handshake (a port that speaks no QC), or whose QC3 rows never
// handshook, is no Class A top: it keeps the charger's silence.
// QC3 passed 5 V and timed out at 9 V: the QC3B 20 V row that follows is no "Class A" claim (12 V was never seen): it keeps its failure.
static void test_qc3_class_b_after_qc3_fell_short_of_12v_is_not_class_a() {
    Fake f; f.caps = {}; f.fc_max_mv = 5000;   // follows nothing above 5 V
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB)}, f.in, true);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    const size_t k = row_at_20v(r);
    CHECK_EQ(k < r.steps().size(), true);
    CHECK_EQ(int(r.steps()[k].verdict), int(ct::Verdict::Fail));
    for (const auto& s : r.steps()) CHECK_EQ(int(s.reason) == int(ct::Reason::ClassAOnly), false);
}
static void test_qc3_class_b_without_a_qc3_handshake_is_not_class_a() {
    for (const bool with_qc3 : {false, true}) {
        Fake f; f.caps = {}; f.no_handshake_proto = fc::Proto::Qc3;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc3ClassB) | (with_qc3 ? ct::bit(A::Qc3) : 0u)}, f.in, true);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) {
            CHECK_EQ(s.verdict == ct::Verdict::Pass, false);
            CHECK_EQ(int(s.reason) == int(ct::Reason::ClassAOnly), false);
        }
        // the folded Results grid draws no QC3B row (absent or skipped), never a red 20 V
        result_layout::OemNotes o; o.fold = true;
        result_layout::Layout l; result_layout::build(l, r.steps(), o);
        bool row = false;
        for (unsigned i = 0; i < l.row_count; ++i) row |= std::string_view(l.rows[i].label) == "QC3B";
        CHECK_EQ(row, false);
    }
}
static void test_qc_class_b_rows_are_planned_per_algorithm() {
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {
        Fake f; f.caps = {}; ct::Runner r(f);
        ct::Options o{.selected = ct::bit(a)};
        r.start(f.caps, o, f.in, true);
        unsigned n20 = 0, n = 0;
        for (const auto& s : r.steps()) {
            CHECK_EQ(s.algorithm, a);
            CHECK_EQ(s.group, a == A::Qc2ClassB ? ct::Group::Qc2 : ct::Group::Qc3);
            n20 += s.mv == 20000; ++n;
        }
        CHECK_EQ(n20, 1u); CHECK_EQ(n, a == A::Qc2ClassB ? 1u : 3u);
        if (a == A::Qc3ClassB) {   // 20 V first, then the down leg (Q6 = C, 2026-12-08)
            CHECK_EQ(r.steps()[0].mv, 20000); CHECK_EQ(r.steps()[1].mv, 12000); CHECK_EQ(r.steps()[2].mv, 5000);
            CHECK_EQ(r.steps()[1].continuous && r.steps()[2].continuous, true);
        }
    }
}
// pattern qc-redetect-after-reset (power strip USB-A, 2026-11-07): the QC2 rows are one session (5 V opens it, 9 V / 12 V / Class B 20 V
// are retargets in it), and the QC3 Class B ramp goes on in the QC3 unit's session. A fresh handshake right after our own release is
// refused by this charger; the plan never makes one inside a unit.
static void test_qc_rows_after_the_first_are_retargets_in_one_session() {
    {
        Fake f; f.caps = {}; f.redetect_gap_ms = 1000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict, ct::Verdict::Pass);
        CHECK_EQ(r.steps().size(), 4u);
        CHECK_EQ(f.fc_requests, 4); CHECK_EQ(f.retargets, 3); CHECK_EQ(f.redetect_refused, 0);
        CHECK_EQ(f.fc_releases, 1);
        const std::vector<int> mvs{5000, 9000, 12000, 20000};
        CHECK_EQ(f.fc_mvs == mvs, true);
    }
    {   // QC3 unit: the Class B ramp continues the QC3 session (5 rows + 3 rows, one fresh handshake)
        Fake f; f.caps = {}; f.redetect_gap_ms = 1000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB)}, f.in, true);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict, ct::Verdict::Pass);
        CHECK_EQ(r.steps().size(), 8u);
        CHECK_EQ(f.fc_requests, 8); CHECK_EQ(f.retargets, 7); CHECK_EQ(f.redetect_refused, 0);
        CHECK_EQ(f.fc_releases, 1);
    }
    for (const auto a : {A::Qc2ClassB, A::Qc3ClassB}) {   // selected alone: nothing before it to continue, its own session
        Fake f; f.caps = {};
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
        CHECK_EQ(r.steps()[0].continuous, false);
        f.tick(r, 200000);
        CHECK_EQ(f.retargets, a == A::Qc2ClassB ? 0 : 2);
    }
}
// A level the charger does not follow ends that row and the session; the Class B row after it is still tried (fresh session) and keeps
// its labels: "Class A only" where a QC2 row passed, the handshake failure where none did.
static void test_a_failed_qc2_retarget_leaves_the_class_b_row_to_run() {
    {
        Fake f; f.caps = {}; f.fc_max_mv = 9000;   // follows 9 V, stays there for 12 V and 20 V
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB)}, f.in, true);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        const ct::Verdict v[] = {ct::Verdict::Pass, ct::Verdict::Pass, ct::Verdict::Fail, ct::Verdict::Skip};
        CHECK_EQ(r.steps().size(), 4u);
        for (size_t n = 0; n < 4; ++n) CHECK_EQ(r.steps()[n].verdict, v[n]);
        CHECK_EQ(r.steps()[3].reason, ct::Reason::ClassAOnly);
        CHECK_EQ(f.fc_requests, 4);
    }
    {   // the first level gets no reply: the unit's other rows are skipped with it (the Class B row too: "no reply", not a fail)
        Fake f; f.caps = {}; f.no_handshake_proto = fc::Proto::Qc2;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB)}, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (size_t n = 0; n < 4; ++n) { CHECK_EQ(r.steps()[n].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[n].reason, ct::Reason::Request); }
        CHECK_EQ(f.fc_requests, 1);
    }
}
static void test_full_legacy_ranges_and_guards() {
    Fake f; f.caps = {}; ct::Runner r(f);
    r.start(f.caps, {}, f.in, true);
    bool qc20 = false, qc320 = false;
    for (const auto& s : r.steps()) {
        qc20 |= s.algorithm == A::Qc2 && s.mv == 20000;
        qc320 |= s.algorithm == A::Qc3 && s.mv > 12000;
        if (s.algorithm == A::Qc3Plus) CHECK_EQ(s.mv <= 12000, true);
    }
    CHECK_EQ(qc20 || qc320, false);   // QC2/QC3 never plan a 20 V row
    f.tick(r, 500000);
    CHECK_EQ(r.state(), ct::State::Done); CHECK_EQ(f.pd_requests, 0); CHECK_EQ(f.rescans, 0);
    CHECK_EQ(f.fc_requests, 39); CHECK_EQ(f.retargets, 24);   // the QC 5 V rows are requested too; 39 = 35 + the four Class B rows; retargets as in the full plan: QC2 3, QC3 4 + QC3B 2 (20 V joins back), QC3+ 4, UFCS 5, AFC 1, FCP 2, SCP 3
    for (const auto p : f.protocols) CHECK_EQ(p < fc::Proto::Count, true);

    for (unsigned mode = 0; mode < 3; ++mode) {
        Fake limited; limited.caps = {};
        if (mode == 0) limited.in.cap_mv = 15000;
        if (mode == 1) { limited.in.cable_mv = 12000; limited.in.spoof_on = true; }
        if (mode == 2) limited.in.cable_ma = 3000;
        ct::Runner lr(limited); lr.start(limited.caps, {}, limited.in, true); limited.tick(lr, 500000);
        for (const auto& s : lr.steps()) {
            if (s.verdict != ct::Verdict::Skip) {
                CHECK_EQ(s.mv <= limited.in.cap_mv && s.mv <= limited.in.cable_mv, true);
            }
            if ((mode == 0 || mode == 1) && s.mv == 20000) {
                CHECK_EQ(s.verdict, ct::Verdict::Skip);
                CHECK_EQ(s.reason, mode == 0 ? ct::Reason::OverCap : ct::Reason::CableLimit);
            }
        }
    }
}
// SCP: the suite draws no current, so the cable rating gates no row: all four rows (handshake, 10 V 2.25 A, 4.5 V 5 A,
// 5 V 4.5 A) are pending on an assumed 3 A cable, an observed 3 A cable and an observed 5 A cable alike.
static void test_scp_rows_ignore_the_cable_current() {
    for (int c = 0; c < 3; ++c) {
        Fake f; f.caps = {};
        f.in.cable_observed = c != 0; f.in.cable_ma = c == 2 ? 5000 : 3000;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Scp)}, f.in, true);
        f.tick(r, 600);
        CHECK_EQ(r.steps().size(), 4);
        CHECK_EQ(r.steps()[0].ma, 0); CHECK_EQ(r.steps()[1].ma, 2250);
        CHECK_EQ(r.steps()[2].ma, 5000); CHECK_EQ(r.steps()[3].ma, 4500);
        for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Skip, false);
    }
}
// The guard that replaces the cable-current rule: current above kLoadAbortMa during a raised row stops the row.
static void test_scp_row_aborts_when_a_load_draws_current() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Scp)}, f.in, true);
    f.tick(r, 600);
    f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.vbus_mv = 5000;
    f.tick(r, 1100);
    f.in.fc_state = fc::State::Active; f.in.fc_fail = fc::Fail::None; f.in.vbus_mv = 10000; f.in.ibus_ma = 800;
    f.tick(r, 3000);
    CHECK_EQ(r.steps()[1].verdict == ct::Verdict::Pass, false);
}
// SCP / UFCS rows follow what the charger reported (fc::Caps, read by the engine in the unit's first session). START plans the old
// fixed rows (nothing is known yet; a list left in the engine by an earlier session is not trusted); the rows still to run are
// planned again once the first row has read the capabilities. No row asks for more than the adapter reported.
static fc::Caps scp_caps_of(int min_mv, int max_mv, int min_ma, int max_ma) {
    fc::Caps c; c.scp = {min_mv, max_mv, min_ma, max_ma, true}; return c;
}
static ufcs::Cap ufcs_mode(int pos, int min_mv, int max_mv, int min_ma, int max_ma) {
    ufcs::Cap c; c.min_mv = min_mv; c.max_mv = max_mv; c.min_ma = min_ma; c.max_ma = max_ma;
    c.pos = static_cast<uint8_t>(pos); c.step_mv = 10; c.step_ma = 10; return c;
}
static fc::Caps ufcs_caps_of(std::initializer_list<ufcs::Cap> modes) {
    fc::Caps c; for (const auto& m : modes) c.ufcs[c.ufcs_n++] = m; return c;
}
struct PlanRow { int mv; int ma; ct::Verdict v; ct::Reason r; };
static std::vector<PlanRow> rows_of(const ct::Runner& r, A a) {
    std::vector<PlanRow> out;
    for (const auto& s : r.steps()) if (s.algorithm == a) out.push_back({s.mv, s.ma, s.verdict, s.reason});
    return out;
}
static void run_unit(Fake& f, ct::Runner& r, A a, int cap_mv = 0) {
    if (cap_mv) f.in.cap_mv = cap_mv;
    r.start(f.caps, {.selected = ct::bit(a)}, f.in, true);
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
}
// User 2026-12-17 (Q1, Huawei 100W): a QC3+ charger moving in ~200 mV steps reads a caution on every QC3+ row it reached by pulses,
// "steps 210mV, not 20mV"; its 5 V handshake row stays a plain pass. A 20 mV charger: plain passes.
static void test_qc3plus_coarse_steps_read_a_caution() {
    for (const int coarse : {0, 213}) {
        Fake f; f.plus_coarse_mv = coarse;
        ct::Runner r(f); run_unit(f, r, A::Qc3Plus);
        const auto rows = rows_of(r, A::Qc3Plus);
        CHECK_EQ(rows.size() >= 3u, true);
        for (size_t k = 0; k < rows.size(); ++k) {
            CHECK_EQ(rows[k].v, coarse && k ? ct::kPlusCoarseVerdict : ct::Verdict::Pass);
            CHECK_EQ(rows[k].r, coarse && k ? ct::Reason::StepResolution : ct::Reason::None);
        }
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Qc3Plus || s.reason != ct::Reason::StepResolution) continue;
            char t[28] = {};
            CHECK_EQ(ct::caution_text(s, t) > 0, true);
            CHECK_STR(t, "steps 210mV, not 20mV");
            CHECK_EQ(k2::result_layout::caution(s), ct::kPlusCoarseVerdict == ct::Verdict::Pass);
        }
    }
}
// Q3 b (user 2026-12-17), Huawei 100W limits 3.4-21 V, 0.3-6 A, unread cable: the 20 V default caps the top (45 W at 2.25 A); the 10 V and
// 11 V rows at the reported current under that cap run (the cable default never blocks them) and read "10V 45W" / "11V 44.6W".
static void test_scp_high_current_rows_on_a_huawei_list() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(3400, 21000, 300, 6000); f.serve_caps = &caps;
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;   // no cable identity read: the 20 V / 3 A default
    ct::Runner r(f); run_unit(f, r, A::Scp);
    const auto rows = rows_of(r, A::Scp);
    CHECK_EQ(rows.size(), 7u);
    if (rows.size() != 7) return;
    CHECK_EQ(rows[2].mv, 20000);
    CHECK_EQ(rows[3].mv, 10000); CHECK_EQ(rows[3].ma, 4500); CHECK_EQ(rows[3].v, ct::Verdict::Pass);
    CHECK_EQ(rows[4].mv, 11000); CHECK_EQ(rows[4].ma, 4050); CHECK_EQ(rows[4].v, ct::Verdict::Pass);
    for (const auto& s : rows) CHECK_EQ(s.mv * s.ma <= 45000000u, true);   // never above the power the rows already ask
    for (const auto& s : r.steps())
        if (s.algorithm == A::Scp && s.mv >= 10000 && s.ma > 2250) {
            const auto c = k2::oem_watts::chip(s);
            CHECK_STR(c.c_str(), s.mv == 10000 ? "10V 45W" : "11V 44.6W");
        }
}
static void test_scp_rows_follow_the_reported_capabilities() {
    {   // 20 V 6 A adapter: the top level joins the plan, no row asks above what it reported
        Fake f; f.caps = {}; const auto caps = scp_caps_of(3300, 20000, 1000, 6000); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Scp);
        const auto rows = rows_of(r, A::Scp);
        CHECK_EQ(rows.size(), 7u);
        CHECK_EQ(rows[0].mv, 5000); CHECK_EQ(rows[0].ma, 0);
        CHECK_EQ(rows[1].mv, 10000); CHECK_EQ(rows[1].ma, 2250);
        CHECK_EQ(rows[2].mv, 20000); CHECK_EQ(rows[2].ma, 2250);
        // Q3 b (user 2026-12-17): 10 V and 11 V at the reported 6 A, capped at the 45 W the 20 V row asks
        CHECK_EQ(rows[3].mv, 10000); CHECK_EQ(rows[3].ma, 4500);
        CHECK_EQ(rows[4].mv, 11000); CHECK_EQ(rows[4].ma, 4050);
        CHECK_EQ(rows[5].mv, 4500); CHECK_EQ(rows[5].ma, 5000);
        CHECK_EQ(rows[6].mv, 5000); CHECK_EQ(rows[6].ma, 4500);
        for (const auto& s : rows) CHECK_EQ(s.v, ct::Verdict::Pass);
        for (int ma : f.fc_mas) CHECK_EQ(ma <= 6000, true);
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= 20000, true);
    }
    {   // 12 V 2.5 A port (a USB-A port, hardware dump): the 5 A direct-charge rows run at the port's 2.5 A, never above it
        Fake f; f.caps = {}; const auto caps = scp_caps_of(3300, 12000, 1000, 2500); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Scp);
        const auto rows = rows_of(r, A::Scp);
        CHECK_EQ(rows.size(), 5u);
        CHECK_EQ(rows[1].mv, 10000); CHECK_EQ(rows[1].v, ct::Verdict::Pass);
        CHECK_EQ(rows[2].mv, 12000); CHECK_EQ(rows[2].ma, 2250); CHECK_EQ(rows[2].v, ct::Verdict::Pass);
        CHECK_EQ(rows[3].mv, 4500); CHECK_EQ(rows[3].ma, 2500); CHECK_EQ(rows[3].v, ct::Verdict::Pass);
        CHECK_EQ(rows[4].mv, 5000); CHECK_EQ(rows[4].ma, 2500); CHECK_EQ(rows[4].v, ct::Verdict::Pass);
        for (int ma : f.fc_mas) CHECK_EQ(ma <= 2500, true);
    }
    {   // 5.5 V 5 A port: the 10 V row is not offered; the top level is 5.5 V
        Fake f; f.caps = {}; const auto caps = scp_caps_of(3400, 5500, 1000, 5000); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Scp);
        const auto rows = rows_of(r, A::Scp);
        CHECK_EQ(rows.size(), 5u);
        CHECK_EQ(rows[1].mv, 10000); CHECK_EQ(rows[1].v, ct::Verdict::Skip); CHECK_EQ(rows[1].r, ct::Reason::NoOffer);
        CHECK_EQ(rows[2].mv, 5500); CHECK_EQ(rows[2].v, ct::Verdict::Pass);
        CHECK_EQ(rows[3].v, ct::Verdict::Pass); CHECK_EQ(rows[4].v, ct::Verdict::Pass);
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= 5500, true);
    }
    {   // the monitor ceiling clips the top level
        Fake f; f.caps = {}; const auto caps = scp_caps_of(3300, 20000, 1000, 6000); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Scp, 15000);
        const auto rows = rows_of(r, A::Scp);
        CHECK_EQ(rows.size(), 7u);
        CHECK_EQ(rows[2].mv, 15000); CHECK_EQ(rows[2].v, ct::Verdict::Pass);
        CHECK_EQ(rows[3].ma, 3350); CHECK_EQ(rows[4].ma, 3050);   // the cap follows the clipped top: 15 V x 2.25 A = 33.75 W
    }
    {   // nothing read (the adapter answered no limits): the fixed rows stay
        Fake f; f.caps = {};
        ct::Runner r(f); run_unit(f, r, A::Scp);
        CHECK_EQ(rows_of(r, A::Scp).size(), 4u);
        CHECK_EQ(f.plan_changes, 0);
    }
    {   // a list left in the engine before the run is not this charger's: START plans the fixed rows
        Fake f; f.caps = {}; const auto stale = scp_caps_of(3300, 5500, 1000, 1500); f.in.fc_caps = &stale;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Scp)}, f.in, true);
        CHECK_EQ(rows_of(r, A::Scp).size(), 4u);
        CHECK_EQ(rows_of(r, A::Scp)[1].v, ct::Verdict::Pending);
    }
}
static void test_scp_replan_is_announced_once() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(3300, 12000, 1000, 2500); f.serve_caps = &caps;
    ct::Runner r(f); run_unit(f, r, A::Scp);
    CHECK_EQ(f.plan_changes, 1);   // the 4 rows became 5: one announcement, at the first row's end
}
static void test_ufcs_levels_follow_the_reported_modes() {
    {   // two modes: bottom / middle / top of each, a level shared by two modes once, 1 A, then the step back to 5 V
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 4000), ufcs_mode(2, 11000, 21000, 1000, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        const auto rows = rows_of(r, A::Ufcs);
        const int want[] = {5000, 3400, 7200, 11000, 16000, 21000, 5000};
        CHECK_EQ(rows.size(), std::size(want));
        for (size_t n = 0; n < rows.size() && n < std::size(want); ++n) {
            CHECK_EQ(rows[n].mv, want[n]);
            CHECK_EQ(rows[n].v, ct::Verdict::Pass);
            CHECK_EQ(rows[n].ma, n == 0 ? 0 : 1000);
        }
        for (const auto& s : r.steps()) if (s.algorithm == A::Ufcs && &s != &r.steps()[0]) CHECK_EQ(s.continuous, true);
        for (int ma : f.fc_mas) CHECK_EQ(ma <= 1000, true);
        CHECK_EQ(f.plan_changes, 1);
    }
    {   // the 30 V band when the monitor reaches it; the top is clipped to the ceiling
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 12000, 1000, 3000), ufcs_mode(2, 21000, 36000, 1000, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs, 28000);
        const auto rows = rows_of(r, A::Ufcs);
        const int want[] = {5000, 3400, 7700, 12000, 21000, 24500, 28000, 5000};
        CHECK_EQ(rows.size(), std::size(want));
        for (size_t n = 0; n < rows.size() && n < std::size(want); ++n) { CHECK_EQ(rows[n].mv, want[n]); CHECK_EQ(rows[n].v, ct::Verdict::Pass); }
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= 28000, true);
    }
    {   // a monitor that stops below the band: one named, skipped row for the band, never requested
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 12000, 1000, 3000), ufcs_mode(2, 21000, 36000, 1000, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs, 20000);
        const auto rows = rows_of(r, A::Ufcs);
        size_t over = 0;
        for (const auto& s : rows) {
            if (s.mv >= 21000) { ++over; CHECK_EQ(s.v, ct::Verdict::Skip); CHECK_EQ(s.r, ct::Reason::OverCap); }
        }
        CHECK_EQ(over, 1u);
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= 12000, true);
    }
    {   // a 20 V cable: the 21 V+ band is one CableLimit row
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 12000, 1000, 3000), ufcs_mode(2, 21000, 36000, 1000, 3000)}); f.serve_caps = &caps;
        f.in.cable_mv = 20000; f.in.cable_ma = 3000;
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        size_t limited = 0;
        for (const auto& s : rows_of(r, A::Ufcs)) if (s.mv >= 21000) { ++limited; CHECK_EQ(s.r, ct::Reason::CableLimit); }
        CHECK_EQ(limited, 1u);
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= 12000, true);
    }
    {   // a mode whose smallest current is above 1 A asks that current, never less than it offers
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 5000, 9000, 1500, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        for (const auto& s : rows_of(r, A::Ufcs)) CHECK_EQ(s.ma == 0 || s.ma >= 1500, true);
    }
    {   // no list read: the fixed rows stay; a stale list at START is not used
        Fake f; f.caps = {};
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        CHECK_EQ(rows_of(r, A::Ufcs).size(), 6u);
        CHECK_EQ(f.plan_changes, 0);
        Fake g; g.caps = {}; const auto stale = ufcs_caps_of({ufcs_mode(1, 3400, 5500, 1000, 2000)}); g.in.fc_caps = &stale;
        ct::Runner s(g);
        s.start(g.caps, {.selected = ct::bit(A::Ufcs)}, g.in, true);
        CHECK_EQ(rows_of(s, A::Ufcs).size(), 6u);
    }
}
// Every UFCS row planned from the charger's modes names the mode it samples (Step::pdo, packed by pack_ufcs_mode), the 5 V baseline
// and the step back to 5 V included (the mode that reaches 5 V): the Results chip, the Running cell and the Detail page read it.
static void test_ufcs_steps_carry_their_mode() {
    {
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 4000), ufcs_mode(2, 11000, 21000, 1000, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        // 5 V (home mode 1), 3.4 / 7.2 / 11 V (mode 1; 11 V is shared and belongs to the first), 16 / 21 V (mode 2), the step back
        const unsigned want_max_ma[] = {4000, 4000, 4000, 4000, 3000, 3000, 4000};
        const unsigned want_max_mv[] = {11000, 11000, 11000, 11000, 21000, 21000, 11000};
        size_t n = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Ufcs) continue;
            ct::UfcsMode m;
            CHECK_EQ(ct::ufcs_mode_of(s, m), true);
            if (n < std::size(want_max_ma)) { CHECK_EQ(m.max_ma, want_max_ma[n]); CHECK_EQ(m.max_mv, want_max_mv[n]); CHECK_EQ(m.min_ma, 1000u); }
            ++n;
        }
        CHECK_EQ(n, std::size(want_max_ma));
        CHECK_EQ(f.plan_changes, 1);
    }
    {   // a mode that does not reach 5 V: the baseline and the step back read the lowest mode
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 5500, 11000, 1000, 4000)}); f.serve_caps = &caps;
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        size_t n = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Ufcs) continue;
            ct::UfcsMode m;
            CHECK_EQ(ct::ufcs_mode_of(s, m), true); CHECK_EQ(m.max_ma, 4000u); CHECK_EQ(m.min_mv, 5500u);
            ++n;
        }
        CHECK_EQ(n > 3, true);
    }
    {   // nothing read: the fixed rows carry no mode
        Fake f; f.caps = {};
        ct::Runner r(f); run_unit(f, r, A::Ufcs);
        for (const auto& s : r.steps()) { ct::UfcsMode m; if (s.algorithm == A::Ufcs) CHECK_EQ(ct::ufcs_mode_of(s, m), false); }
    }
}
static void test_epr_physical_guard_and_spoof_separation() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        Fake f; f.caps.num_pdos = 8; f.caps.epr = true;
        f.caps.pdos[7] = pd::decode_pdo((360u << 10) | 350); // EPR mode even below 20V
        if (mode == 0) f.in.cable_observed = false;
        if (mode == 1) f.in.cable_ma = 3000;
        if (mode == 2) f.in.cable_mv = 20000;
        f.in.spoof_on = true;
        ct::Runner r(f); r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
        if (mode < 3) f.tick(r, 1200); else CHECK_EQ(run_until(f, r, [&] { return f.pd_requests >= 1; }), true);
        if (mode < 3) {
            CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[0].reason, ct::Reason::CableLimit);
            CHECK_EQ(f.pd_requests + f.fc_requests + f.releases, 0);
            // The unread cable stays 20 V and never unlocks EPR; its current is read off the offers (the list has 3.25 A PDOs).
            if (!mode) { CHECK_EQ(r.evidence().cable_mv, 20000); CHECK_EQ(r.evidence().cable_ma, 5000); }
        } else {
            CHECK_EQ(f.pd_requests, 1); CHECK_EQ(f.in.pd.epr_mode, true);
            f.in.cable_ma = 3000; f.tick(r, 100);   // the cable now reads 3 A: not an EPR cable
            f.tick(r, 100000);   // a cable-limit row is skipped, never a reason to stop the run
            CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Skip); CHECK_EQ(r.steps()[0].reason, ct::Reason::CableLimit);
            CHECK_EQ(r.state(), ct::State::Done); CHECK_EQ(f.releases >= 1, true);
            CHECK_EQ(0, 0); CHECK_EQ(f.pd_requests, 1);
        }
    }
}
// 2026-11-17 (an Anker splitter withdraws the high rows ~4 s after it announces): the fixed rows run from the top voltage down and
// the 5 V row runs last; every Request is an up-step from the 5 V the previous row's release returned to. SPR and EPR fixed rows
// both (EPR inside its own section; the entry Request keeps its place).
static void test_fixed_pd_rows_are_requested_from_the_top_voltage_down() {
    for (const bool epr : {false, true}) {
        Fake f; f.in.cap_mv = 36000; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
        if (epr) {
            f.caps.epr = true; f.caps.num_pdos = 10;
            for (unsigned i = 0; i < 7; ++i) f.caps.pdos[i] = pd::decode_pdo(i ? 0 : (100u << 10) | 300);
            f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // EPR 28 V 5 A
            f.caps.pdos[8] = pd::decode_pdo((720u << 10) | 300);   // EPR 36 V 5 A
        }
        ct::Runner r(f);
        ct::Options o{.selected = ct::bit(epr ? A::Epr : A::Pd3Fixed)}; o.units.add(ct::Unit::Pd);
        r.start(f.caps, o, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        // The plan: the fixed rows' volts strictly fall, the 5 V row is the last fixed row of the section.
        unsigned prev = 1000000, n = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != (epr ? A::Epr : A::Pd3Fixed) || ct::is_mi_chain(s)) continue;
            CHECK_EQ(s.mv < prev, true); prev = s.mv; ++n;
        }
        CHECK_EQ(n >= 2, true);
        if (!epr) CHECK_EQ(prev, 5000u);
        // The Requests as they went out: the fixed PDOs' voltages never rise again (no ascending ladder).
        unsigned last_mv = 1000000; size_t asked = 0;
        for (const auto& c : f.choices) {
            if (c.hunt || c.pos == 0 || c.pos > f.caps.num_pdos || f.caps.pdos[c.pos - 1].type != pd::PdoType::Fixed) continue;
            const unsigned mv = f.caps.pdos[c.pos - 1].max_mv;
            CHECK_EQ(mv <= last_mv, true); last_mv = mv; ++asked;
        }
        CHECK_EQ(asked >= 1, true);
    }
}
static void test_epr_rows_respect_the_36v_ceiling() {
    Fake f; f.in.cap_mv = 36000; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    f.caps.epr = true; f.caps.num_pdos = 10;
    for (unsigned i = 0; i < 7; ++i) f.caps.pdos[i] = pd::decode_pdo(i ? 0 : (100u << 10) | 300);
    f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // EPR 28 V 5 A
    f.caps.pdos[8] = pd::decode_pdo((960u << 10) | 300);   // EPR 48 V: above the INA226 ceiling
    f.caps.pdos[9] = pd::decode_pdo(0xD0000000 | (1440u << 17) | (150u << 8) | 140);   // EPR AVS 15..72 V
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
    f.tick(r, 60000);
    unsigned ran = 0;
    for (const auto& s : r.steps()) {
        if (s.verdict != ct::Verdict::Skip) { ++ran; CHECK_EQ(s.mv <= 36000, true); }
        else if (s.algorithm == A::Epr && s.mv == 48000) CHECK_EQ(s.reason, ct::Reason::OverCap);
    }
    CHECK_EQ(ran >= 2, true);
    for (const auto& c : f.choices) CHECK_EQ(c.mv <= 36000, true);
    CHECK_EQ(f.in.pd.epr_mode, false);   // the run ends with EPR exited
}
// One row per EPR fixed level the source offers (28, 36, 48 V); the monitor ceiling is per device (INA226 36 V, INA228/237 48 V)
// and a level above it is skipped, never requested. A level at the ceiling runs (36 V on a 36 V monitor, 48 V on a 48 V one).
static void test_epr_levels_follow_the_monitor_ceiling() {
    struct Case { unsigned cap; bool run28, run36, run48; };
    for (const Case c : {Case{36000, true, true, false}, Case{48000, true, true, true}}) {
        Fake f; f.in.cap_mv = c.cap; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
        f.caps.epr = true; f.caps.num_pdos = 10;
        f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 500);   // EPR 28 V 5 A
        f.caps.pdos[8] = pd::decode_pdo((720u << 10) | 500);   // EPR 36 V 5 A
        f.caps.pdos[9] = pd::decode_pdo((960u << 10) | 500);   // EPR 48 V 5 A
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
        f.tick(r, 90000);
        unsigned seen = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Epr) continue;
            const bool want = s.mv == 28000 ? c.run28 : s.mv == 36000 ? c.run36 : c.run48;
            ++seen;
            CHECK_EQ(s.verdict == ct::Verdict::Pass, want);
            if (!want) {
                CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
                CHECK_EQ(s.reason, ct::Reason::OverCap);
                CHECK_EQ(s.detail, c.cap == 36000 ? ct::kDetailMonitor36 : ct::kDetailMonitor48);
                CHECK_STR(ct::explanation(s), c.cap == 36000 ? "over K2's 36V monitor" : "over K2's 48V monitor");
            }
        }
        CHECK_EQ(seen, 3);
        for (const auto& ch : f.choices) CHECK_EQ(ch.mv <= c.cap, true);
    }
}
// The OverCap abort: INA226 = ceiling + 5 % (37.8 V, under the chip's 40 V maximum), INA228/237 = 55 V (user decision 2026-12-17: a 48 V
// EPR source may legally reach 1.05 x 48 + 0.5 = 50.9 V). What the run may REQUEST stays the nominal ceiling. Between the spec's own
// ceiling (pd::spec::over_spec_mv) and the abort a row fails with "over spec" (Voltage, measured over the line); the run goes on.
static void test_overcap_abort_is_the_monitor_ceiling_plus_5_percent() {
    enum { Ok, Late, Spec, Abort };   // Late: outside the +-5 % band but not over the spec's ceiling (a plain timeout)
    struct Case { unsigned cap, level, over_mv; int want; };
    for (const Case c : {Case{36000, 36000, 36300, Ok}, Case{36000, 36000, 37700, Ok}, Case{36000, 36000, 37900, Abort},
                         Case{48000, 48000, 50300, Ok}, Case{48000, 48000, 50900, Late}, Case{48000, 48000, 51000, Spec},
                         Case{48000, 48000, 54900, Spec}, Case{48000, 48000, 55100, Abort}}) {
        const bool abort = c.want == Abort;
        CHECK_EQ(pd::overcap_abort_mv(c.cap), c.cap == 36000 ? 37800u : 55000u);
        Fake f; f.in.cap_mv = c.cap; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
        f.caps.epr = true; f.caps.num_pdos = 10;
        f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 500);                   // EPR 28 V 5 A
        f.caps.pdos[8] = pd::decode_pdo((720u << 10) | 500);                   // EPR 36 V 5 A
        f.caps.pdos[9] = pd::decode_pdo((960u << 10) | 500);                   // EPR 48 V 5 A
        f.pd_fold_from_mv = c.level; f.pd_fold_to_mv = c.over_mv;              // the top level delivers over_mv
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
        f.tick(r, 90000);
        bool seen = false;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Epr || s.mv != c.level) continue;
            seen = true;
            if (abort) { CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::OverCap); }
            else if (c.want == Ok) CHECK_EQ(s.verdict, ct::Verdict::Pass);
            else {
                CHECK_EQ(s.verdict, ct::Verdict::Fail);
                CHECK_EQ(s.reason == ct::Reason::OverCap, false);                // never the abort
                CHECK_EQ(ct::over_spec(s), c.want == Spec);
                CHECK_EQ(s.reason, c.want == Spec ? ct::Reason::Voltage : ct::Reason::Timeout);
                if (c.want == Spec) CHECK_STR(ct::explanation(s), "over spec");
            }
        }
        CHECK_EQ(seen, true);
        for (const auto& ch : f.choices) CHECK_EQ(ch.mv <= c.cap, true);       // requests stay at the nominal ceiling
    }
}
static void test_epr_entry_before_rows() {
    for (unsigned mode = 0; mode < 8; ++mode) {
        Fake f;
        f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));   // EPR Mode Capable, SPR list only
        if (mode == 2) f.in.cable_ma = 3000;                                 // cable not EPR
        // Mode 6/7: the cable was never read (START skipped the scan, Rp on the line): the source checks the cable at entry
        if (mode >= 6) { f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000; }
        f.epr_refuse_code = mode == 1 ? 3 : mode == 7 ? 1 : 0;
        if (mode == 3) f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw & ~(1u << 23));   // not capable
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
        f.no_contract = mode == 5; f.contract_delay_ms = mode == 4 ? 1500 : 0;   // mode 4: the contract is late, mode 5: never
        f.epr_refuse = mode == 1 || mode == 7;
        f.epr_caps = f.caps; f.epr_caps.epr = true; f.epr_caps.num_pdos = 10;
        f.epr_caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);
        f.epr_caps.pdos[8] = pd::decode_pdo((720u << 10) | 300);   // 36 V
        f.epr_caps.pdos[9] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
        f.tick(r, 90000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.in.pd.epr_mode, false);
        unsigned pass = 0; ct::Reason why = ct::Reason::None;
        for (const auto& st : r.steps()) { pass += st.verdict == ct::Verdict::Pass; if (st.verdict == ct::Verdict::Skip) why = st.reason; }
        if (mode == 0 || mode == 4 || mode == 6) {
            CHECK_EQ(f.choices[0].pos, 0);
            CHECK_EQ(pass >= 2, true);
            for (const auto& c : f.choices) CHECK_EQ(c.mv <= 36000, true);
            CHECK_EQ(r.evidence().flags & ct::EprTable, ct::EprTable);
            // 28 V and 36 V (at the 36 V monitor ceiling) pass
            for (const auto& st : r.steps()) {
                if (st.algorithm != A::Epr) continue;
                if (st.mv == 28000 || st.mv == 36000) CHECK_EQ(st.verdict == ct::Verdict::Pass, true);
            }
        } else {
            CHECK_EQ(pass, 0);
            CHECK_EQ(why, (mode == 1 || mode == 7) ? ct::Reason::EprRefused : mode == 2 ? ct::Reason::CableLimit : mode == 5 ? ct::Reason::NoContract : ct::Reason::NoOffer);
            CHECK_EQ(f.pd_requests, (mode == 1 || mode == 7) ? 1 : 0);
            for (const auto& st : r.steps()) {
                if (st.algorithm != A::Epr && st.algorithm != A::EprAvs) continue;
                CHECK_EQ(st.verdict == ct::Verdict::Skip, true);
                if (mode == 1) { CHECK_EQ(st.detail, ct::kDetailEprFail + 3); CHECK_STR(ct::explanation(st), "no EPR bit in RDO"); }
                if (mode == 7) { CHECK_EQ(st.detail, ct::kDetailEprFail + 1); CHECK_STR(ct::explanation(st), "cable not EPR capable"); }
                if (mode == 2) CHECK_STR(ct::explanation(st), "EPR: cable not 50V 5A");
                if (mode == 3) CHECK_STR(ct::explanation(st), "EPR: not offered");
                if (mode == 5) CHECK_STR(ct::explanation(st), "EPR: no PD contract");
            }
        }
    }
}
// An EPR-capable source (EPR bit in PDO 1) whose cable cannot carry EPR: the sink asks EPR_Get_Source_Cap in SPR mode (no entry,
// PD R3.2 6.5.17.1) and the EPR group reports what the charger offers, "EPR offered: needs EPR cable", per level.
static Fake epr_capable_fake() {
    Fake f;
    f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));
    f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    f.info_list = f.caps; f.info_list.epr = true; f.info_list.num_pdos = 11;
    f.info_list.pdos[7] = pd::decode_pdo((560u << 10) | 500);   // 28 V 5 A
    f.info_list.pdos[8] = pd::decode_pdo((720u << 10) | 500);   // 36 V 5 A
    f.info_list.pdos[9] = pd::decode_pdo((960u << 10) | 500);   // 48 V 5 A
    f.info_list.pdos[10] = pd::decode_pdo(0xD0000000 | (1440u << 17) | (150u << 8) | 140);   // EPR AVS 15..72 V
    return f;
}
static void test_epr_info_names_the_levels_without_an_epr_cable() {
    Fake f = epr_capable_fake();
    f.in.cable_ma = 3000;   // a read cable that is not 50 V / 5 A: no entry is attempted
    f.info_mode = 1;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.info_asks, 1);
    CHECK_EQ(f.pd_requests, 0);   // the list is informational: never an EPR entry or an EPR_Request
    unsigned mv28 = 0, mv36 = 0, mv48 = 0, avs = 0, rows = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
        ++rows;
        CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
        CHECK_EQ(s.reason, ct::Reason::CableLimit);
        CHECK_EQ(s.detail, ct::kDetailEprOffered);
        CHECK_STR(ct::explanation(s), "offered, needs cable");
        mv28 += s.algorithm == A::Epr && s.mv == 28000 && s.pos == 8;
        mv36 += s.algorithm == A::Epr && s.mv == 36000 && s.pos == 9;
        mv48 += s.algorithm == A::Epr && s.mv == 48000 && s.pos == 10;
        avs += s.algorithm == A::EprAvs && s.avs && s.pos == 11;
    }
    CHECK_EQ(rows, 4); CHECK_EQ(mv28, 1); CHECK_EQ(mv36, 1); CHECK_EQ(mv48, 1); CHECK_EQ(avs, 1);
    CHECK_EQ(f.in.pd.epr_mode, false);
}
// The Results version follows the Link's rule: the informational EPR list heard proves PD3.1, with no EPR entry (no EprTable).
static void test_run_version_counts_the_epr_info_list() {
    Fake f = epr_capable_fake();
    f.in.cable_ma = 3000;
    f.info_mode = 1;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.evidence().flags & ct::EprTable, 0);
    CHECK_EQ(pd_version::label(ct::run_version(r.evidence())).view() == "PD3.1", true);
}
static void test_epr_info_refused_or_silent_changes_nothing() {
    for (int mode : {0, 2, 3}) {   // cannot ask / Not_Supported / no answer: the old wording, one row per EPR algorithm
        Fake f = epr_capable_fake();
        f.in.cable_ma = 3000; f.info_mode = mode;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
        f.tick(r, 90000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.info_asks, 1); CHECK_EQ(f.pd_requests, 0);
        unsigned rows = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
            ++rows;
            CHECK_EQ(s.reason, ct::Reason::CableLimit); CHECK_EQ(s.detail, 0);
            CHECK_STR(ct::explanation(s), "EPR: cable not 50V 5A");
        }
        CHECK_EQ(rows, 2);
    }
}
// The cable was never read: the source's own cable check answers the entry. Enter_Failed data 1 (cable) with the info list in
// hand keeps every level the charger offers (detail 147 "EPR offered: needs EPR cable") and adds the source's own Enter_Failed
// answer to the same row (detail 149 + data, Diag's Enter_Failed words): the refused entry must not overwrite what the charger
// said it can do (Baseus 140W, 2026-11-05: 28 V 5 A listed, entry refused with Enter_Failed data 2). One verdict per level is all a
// card holds, so the two facts share one detail code.
static void test_epr_info_levels_survive_a_refused_entry() {
    Fake f = epr_capable_fake();
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
    f.epr_refuse = true; f.epr_refuse_code = 1; f.info_mode = 1; f.info_busy = 2;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.info_asks, 3);   // two Busy answers, then the ask went out
    CHECK_EQ(f.pd_requests, 1);   // the entry attempt
    unsigned levels = 0, rows = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
        ++rows; levels += s.mv == 28000 || s.mv == 36000 || s.mv == 48000;
        CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
        CHECK_EQ(s.reason, ct::Reason::CableLimit); CHECK_EQ(s.detail, ct::kDetailEprOfferedRefused + 1);
        CHECK_STR(ct::explanation(s), "cable not EPR capable");
    }
    CHECK_EQ(rows, 4); CHECK_EQ(levels, 3);   // every listed level and the AVS range survive, none was rewritten
    unsigned recorded = 0;   // the card is fed from the recorded rows
    for (const auto& s : f.records)
        recorded += (s.algorithm == A::Epr || s.algorithm == A::EprAvs) && s.detail == ct::kDetailEprOfferedRefused + 1;
    CHECK_EQ(recorded >= 4, true);
}
// Baseus 140W on the TOP plug, 2026-11-05: the answer to the SPR-mode ask is 32 B, six SPR PDOs, an all-zero PDO 7 (padding) and
// 28 V 5 A at position 8. The zero word is no offer: it makes no row, the 28 V level is named.
static void test_epr_info_padding_word_is_no_offer() {
    Fake f = epr_capable_fake();
    f.info_list.num_pdos = 8;
    for (unsigned i = 6; i < f.info_list.pdos.size(); ++i) f.info_list.pdos[i] = pd::decode_pdo(0);
    f.info_list.pdos[7] = pd::decode_pdo(0x0008C1F4);   // 28 V 5 A
    f.in.cable_ma = 3000; f.info_mode = 1;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
    f.tick(r, 90000);
    unsigned rows = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Epr) continue;
        ++rows;
        CHECK_EQ(s.pos, 8); CHECK_EQ(s.mv, 28000); CHECK_EQ(s.detail, ct::kDetailEprOffered);
    }
    CHECK_EQ(rows, 1);
}
// A synthetic answer with no EPR PDO at all from a source whose PDO 1 has the EPR bit: the EPR rows say the list is withheld, then
// the entry's own Enter_Failed wording stays as it was.
static void test_epr_info_with_no_epr_pdos_is_named_withheld() {
    Fake f = epr_capable_fake();
    f.info_list.num_pdos = 8;   // 6 SPR words + two padding words
    for (unsigned i = 6; i < f.info_list.pdos.size(); ++i) f.info_list.pdos[i] = pd::decode_pdo(0);
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
    f.epr_refuse = true; f.epr_refuse_code = 2; f.info_mode = 1;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, f.in, true);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.info_asks, 1);
    unsigned withheld = 0;
    for (const auto& s : f.records) {
        if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
        if (s.detail != ct::kDetailEprWithheld) continue;
        ++withheld;
        CHECK_EQ(s.reason, ct::Reason::CableLimit);
        CHECK_STR(ct::explanation(s), "withheld: cable gate");
    }
    CHECK_EQ(withheld >= 2, true);
    for (const auto& s : r.steps()) {   // the final rows keep the source's own Enter_Failed word
        if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
        CHECK_EQ(s.reason, ct::Reason::EprRefused); CHECK_EQ(s.detail, ct::kDetailEprFail + 2);
        CHECK_STR(ct::explanation(s), "no VCONN from source");
    }
}
// With a fit cable the info list is not asked at all (the entry itself yields the EPR list): the old flow, unchanged.
static void test_epr_info_is_not_asked_when_entry_works() {
    Fake f = epr_capable_fake();
    f.epr_caps = f.info_list; f.info_mode = 1;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
    f.tick(r, 90000);
    CHECK_EQ(f.info_asks, 0); CHECK_EQ(f.choices.empty() ? 99 : f.choices[0].pos, 0);
    unsigned pass = 0;
    for (const auto& s : r.steps()) pass += s.algorithm == A::Epr && s.verdict == ct::Verdict::Pass;
    CHECK_EQ(pass >= 2, true);
}
// Baseus 140W, 2026-11-04: the 5 V row ran in EPR mode, its release ended with EPR_Mode Exit, the SPR list came back and every
// remaining row (SPR and EPR) was skipped "offers changed". The rows after an exit run; EPR rows re-enter EPR.
static void test_rows_survive_the_exit_to_the_spr_list() {
    Fake f;
    f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));
    f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    f.epr_caps = f.caps; f.epr_caps.epr = true; f.epr_caps.num_pdos = 9;
    f.epr_caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // 28 V
    f.epr_caps.pdos[8] = pd::decode_pdo((720u << 10) | 300);   // 36 V
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr)}, f.in, true);
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned pass = 0, changed = 0, epr_pass = 0;
    for (const auto& st : r.steps()) {
        pass += st.verdict == ct::Verdict::Pass;
        epr_pass += st.algorithm == A::Epr && st.verdict == ct::Verdict::Pass;
        changed += st.verdict == ct::Verdict::Skip && st.reason == ct::Reason::CapsChanged;
    }
    CHECK_EQ(changed, 0);
    CHECK_EQ(epr_pass, 2);
    CHECK_EQ(pass >= 5, true);
    CHECK_EQ(f.in.pd.epr_mode, false);
}
// The K2 leaves EPR mode after a 28 V row and the source gives its SPR list again. The list this attach held for 1500 ms needs no second
// settle; a different one, one after the source's own exit, one of an unfinished Xiaomi chain and one that comes by itself keep the 1500 ms.
static void test_a_known_list_after_our_epr_exit_needs_no_settle() {
    enum { Known, Differs, SourceExit, PreAuth, Alternates };
    for (const int k : {Known, Differs, SourceExit, PreAuth, Alternates}) {
        Fake f;
        f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
        f.epr_caps = f.caps; f.epr_caps.epr = true; f.epr_caps.num_pdos = 8;
        f.epr_caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // 28 V
        f.source_exits = k == SourceExit;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr) | ct::bit(A::Pps)}, f.in, true);
        // the fixed rows ran on the SPR list for seconds; the 28 V row holds the EPR one
        CHECK_EQ(run_until(f, r, [&] { return r.index() < r.steps().size() && r.steps()[r.index()].algorithm == A::Epr &&
                                               r.state() == ct::State::Holding; }, 300000), true);
        if (k == PreAuth) f.xiaomi_svid = true;   // listed, the chain not finished
        if (k == Differs) f.spr_caps.pdos[1] = pd::decode_pdo((180u << 10) | 200);
        CHECK_EQ(run_until(f, r, [&] { return !f.caps.epr; }, 60000), true);
        uint32_t back = f.in.now;
        const size_t asked = f.req_times.size();
        if (k == Alternates) {   // it answers with the list, then alternates by itself: each change settles, the known one too
            const auto known = f.caps;
            f.tick(r, 100); f.caps.pdos[1] = pd::decode_pdo((180u << 10) | 200);
            f.tick(r, 100); f.caps = known;
            back = f.in.now;
        }
        CHECK_EQ(run_until(f, r, [&] { return f.req_times.size() > asked; }, 60000), true);
        const uint32_t took = f.req_times[asked] - back;
        if (k == Known ? took > 700 : took < ct::kListSettleMs) std::printf("known list case %d: %u ms\n", k, unsigned(took));
        CHECK_EQ(k == Known ? took <= 700 : took >= ct::kListSettleMs, true);
        if (k == Known) CHECK_EQ(took >= 400, true);   // the 500 ms back at 5 V stay
        f.xiaomi_svid = false;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    }
}
// The EPR list the entry brings is the one the source has just given in SPR mode: the first row needs no second settle. A list that differs in
// one word, one that was not asked for first, one of an unfinished Xiaomi chain and one that changes by itself behind the entry settle in full.
static void test_the_epr_list_heard_before_the_entry_needs_no_settle() {
    enum { Same, Differs, NotAsked, PreAuth, Changes, Cases };
    uint32_t took[Cases] = {};
    for (int k = 0; k < Cases; ++k) {
        Fake f; f.step_ms = 20;
        f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
        f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
        f.epr_caps = f.caps; f.epr_caps.epr = true; f.epr_caps.num_pdos = 8;
        f.epr_caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // 28 V
        f.info_list = f.epr_caps; f.info_mode = k == NotAsked ? 2 : 1;
        if (k == Differs) f.info_list.pdos[3] = pd::decode_pdo(f.info_list.pdos[3].raw - 1);
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr)}, f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return f.info_asks > 0 && f.in.pd.epr_info != pd::EprInfo::Pending; }, 60000), true);
        if (k == PreAuth) f.xiaomi_svid = true;
        CHECK_EQ(run_until(f, r, [&] { return f.caps.epr && r.index() < r.steps().size() && r.steps()[r.index()].verdict == ct::Verdict::Running; }, 60000), true);
        const size_t row = r.index();
        const uint32_t t0 = f.in.now;
        if (k == Changes) { f.tick(r, 40); f.caps.pdos[6] = pd::decode_pdo(f.caps.pdos[6].raw - 1); }
        CHECK_EQ(run_until(f, r, [&] { return r.index() != row || r.steps()[row].verdict != ct::Verdict::Running; }, 60000), true);
        took[k] = f.in.now - t0;
        CHECK_EQ(r.steps()[row].verdict, ct::Verdict::Pass);
        if (k != Same) continue;
        // the second entry, however short the first EPR stage was: the list is known, the 28 V row closes on its own proof as well
        const auto at28 = [&] { return r.index() < r.steps().size() && r.steps()[r.index()].mv == 28000 && r.steps()[r.index()].verdict == ct::Verdict::Running && f.caps.epr; };
        CHECK_EQ(run_until(f, r, at28, 60000), true);
        const size_t row28 = r.index();
        const uint32_t t28 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[row28].verdict != ct::Verdict::Running; }, 60000), true);
        CHECK_EQ(r.steps()[row28].verdict, ct::Verdict::Pass);
        CHECK_EQ(f.in.now - t28 <= took[Same] + 100, true);
    }
    for (int k = Differs; k < Cases; ++k) CHECK_EQ(took[k] >= took[Same] + 300, true);
}
static void test_spr_pps_21v_on_standard_cable() {
    for (bool observed : {false, true}) {
        Fake f;
        f.in.cable_mv = 20000; f.in.cable_ma = observed ? 5000 : 3000;
        f.in.cable_observed = observed; f.in.spoof_on = true;
        const ct::Options options{.selected = ct::bit(A::Pps)};
        const auto preview = ct::Runner::preview(f.caps, options, f.in);
        CHECK_EQ(preview.max_mv, 21000);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, options, f.in, true), ct::Reason::None);
        bool pending21 = false;
        for (const auto& s : r.steps()) {
            if (s.pos == 7 && s.mv == 21000) pending21 = s.verdict == ct::Verdict::Pending;
            if (s.verdict == ct::Verdict::Pending && !s.hunt) CHECK_EQ(s.mv <= 21000 && s.ma <= f.in.cable_ma, true);
        }
        CHECK_EQ(pending21, true);
        CHECK_EQ(r.evidence().cable_mv, 20000);
        f.tick(r, 200000);
        bool passed21 = false;
        for (const auto& s : r.steps())
            if (s.pos == 7 && s.mv == 21000) passed21 = s.verdict == ct::Verdict::Pass;
        CHECK_EQ(passed21, true);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.in.vbus_mv, f.end_vbus());
    }

    Fake limited;
    limited.in.cable_mv = 20000;
    limited.in.cable_observed = false;
    limited.in.cap_mv = 20000;
    ct::Runner monitor_limited(limited);
    monitor_limited.start(limited.caps, {.selected = ct::bit(A::Pps)}, limited.in, true);
    bool monitor_skip = false;
    for (const auto& s : monitor_limited.steps()) {
        if (s.pos == 7 && s.mv == 21000)
            monitor_skip = s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::OverCap;
        if (s.verdict == ct::Verdict::Pending) CHECK_EQ(s.mv <= 20000, true);
    }
    CHECK_EQ(monitor_skip, true);

    Fake offers;
    offers.in.cable_mv = 20000;
    offers.in.cable_observed = false;
    offers.caps.pdos[4] = pd::decode_pdo(((21000u / 50) << 10) | 300);
    offers.caps.pdos[6] = pd::decode_pdo(0xc0000000 | (220u << 17) | (50u << 8) | 60);
    ct::Runner bounded(offers);
    bounded.start(offers.caps, kPd, offers.in, true);
    bool fixed_skip = false, above_pps_skip = false, pps21_pending = false;
    for (const auto& s : bounded.steps()) {
        if (s.algorithm == A::Pd3Fixed && s.mv == 21000)
            fixed_skip = s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::CableLimit;
        if (s.algorithm == A::Pps && s.pos == 7 && s.mv == 22000)
            above_pps_skip = s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::CableLimit;
        if (s.algorithm == A::Pps && s.pos == 7 && s.mv == 21000)
            pps21_pending = s.verdict == ct::Verdict::Pending;
    }
    CHECK_EQ(fixed_skip, true);
    CHECK_EQ(above_pps_skip, true);
    CHECK_EQ(pps21_pending, true);

    Fake lower;
    lower.in.cable_mv = 12000;
    ct::Runner lower_limited(lower);
    lower_limited.start(lower.caps, {.selected = ct::bit(A::Pps)}, lower.in, true);
    for (const auto& s : lower_limited.steps())
        if (s.verdict == ct::Verdict::Pending) CHECK_EQ(s.mv <= 12000, true);

    Fake fault;
    fault.in.cable_mv = 20000; fault.in.cable_observed = false; fault.noise_mv = 25;   // not flat: the row has a hold
    ct::Runner guarded(fault);
    guarded.start(fault.caps, {.selected = ct::bit(A::Pps)}, fault.in, true);
    for (unsigned n = 0; n < 1800 &&
            !(guarded.state() == ct::State::Holding && guarded.steps()[guarded.index()].mv == 21000); ++n)
        fault.tick(guarded, 100);
    CHECK_EQ(guarded.state(), ct::State::Holding);
    CHECK_EQ(guarded.steps()[guarded.index()].mv, 21000);
    fault.noise_mv = 0;
    fault.in.vbus_mv = 21020;   // a real source overshoots a 21 V PPS request by 20 mV: still in tolerance
    const auto row = guarded.index();
    fault.tick(guarded, 20);
    CHECK_EQ(guarded.steps()[row].verdict == ct::Verdict::Skip, false);
    fault.in.vbus_mv = 22100;
    fault.tick(guarded, 100);
    CHECK_EQ(guarded.steps()[row].verdict, ct::Verdict::Skip);
    CHECK_EQ(guarded.steps()[row].reason, ct::Reason::CableLimit);
    CHECK_EQ(fault.releases > 0, true);
    fault.tick(guarded, 300000);
    CHECK_EQ(guarded.state(), ct::State::Done);
}
static void test_standard_cable_measured_tolerance() {
    for (int mv : {20001, 21000, 21001}) {
        Fake f;
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        f.caps.num_pdos = 5;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed)}, f.in, true);
        for (unsigned n = 0; n < 200 && f.pd_requests < 1; ++n) f.tick(r, 100);
        CHECK_EQ(f.pd_requests, 1);
        CHECK_EQ(r.steps()[0].mv, 20000);   // the top row runs first
        f.in.vbus_mv = mv;
        f.tick(r, mv <= 21000 ? 1100 : 100);
        CHECK_EQ(r.steps()[0].verdict, mv <= 21000 ? ct::Verdict::Pass : ct::Verdict::Skip);
        if (mv > 21000) CHECK_EQ(r.steps()[0].reason, ct::Reason::CableLimit);
    }
    Fake limited;
    limited.in.cable_mv = 20000; limited.in.cable_observed = false; limited.in.cap_mv = 20000;
    limited.caps.num_pdos = 5;
    ct::Runner r(limited);
    r.start(limited.caps, {.selected = ct::bit(A::Pd3Fixed)}, limited.in, true);
    for (unsigned n = 0; n < 200 && limited.pd_requests < 1; ++n) limited.tick(r, 100);
    CHECK_EQ(limited.pd_requests, 1);
    limited.in.vbus_mv = 21001;   // the monitor ceiling + 5 % (20 V cap: 21 V)
    limited.tick(r, 100);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
    CHECK_EQ(r.steps()[0].reason, ct::Reason::OverCap);
}
static void test_observed_30v_cable() {
    for (int mv : {21013, 30001}) {
        Fake f;
        f.in.cable_mv = 30000; f.in.cable_ma = 5000; f.in.cable_observed = true;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
        for (unsigned n = 0; n < 300 && !(r.state() == ct::State::Requesting &&
                r.steps()[r.index()].pos == 7 && r.steps()[r.index()].mv == 21000); ++n)
            f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Requesting);
        CHECK_EQ(r.steps()[r.index()].mv, 21000);
        CHECK_EQ(r.evidence().cable_mv, 30000);
        const auto index = r.index();
        f.in.vbus_mv = mv;
        f.tick(r, mv == 21013 ? 1100 : 100);
        CHECK_EQ(r.steps()[index].verdict, mv == 21013 ? ct::Verdict::Pass : ct::Verdict::Skip);
        if (mv == 30001) CHECK_EQ(r.steps()[index].reason, ct::Reason::CableLimit);
    }

    Fake epr;
    epr.in.cable_mv = 30000; epr.in.cable_ma = 5000; epr.in.cable_observed = true;
    epr.caps.epr = true; epr.caps.num_pdos = 8;
    epr.caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);
    ct::Runner r(epr);
    r.start(epr.caps, {.selected = ct::bit(A::Epr)}, epr.in, true);
    epr.tick(r, 700);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Skip);
    CHECK_EQ(r.steps()[0].reason, ct::Reason::CableLimit);
    CHECK_EQ(epr.pd_requests, 0);
}
static void test_avs_current_and_bad_offers() {
    Fake f; f.caps.num_pdos = 2;
    f.caps.pdos[1] = pd::decode_pdo(0xE0000000 | (50u << 10) | 200);
    ct::Runner r(f); r.start(f.caps, {.selected = ct::bit(A::SprAvs)}, f.in, true);
    CHECK_EQ(r.steps().size(), 5); CHECK_EQ(r.evidence().flags & ct::SprAvsOffer, ct::SprAvsOffer);
    for (const auto& s : r.steps()) CHECK_EQ(s.ma, s.mv <= 15000 ? 500 : 2000);   // the offer's maximum at each level
    f.tick(r, 170000);
    CHECK_EQ(f.pd_requests, 5);
    for (const auto& c : f.choices) CHECK_EQ(c.ma, c.mv <= 15000 ? 500 : 2000);

    Fake invalid; invalid.caps.num_pdos = 2;
    invalid.caps.pdos[1] = pd::decode_pdo(0xD0000000 | (200u << 17) | (150u << 8) | 100);
    ct::Runner ir(invalid); ir.start(invalid.caps, {.selected = ct::bit(A::SprAvs)}, invalid.in, true);
    invalid.tick(ir, 1000);
    CHECK_EQ(ir.steps()[0].reason, ct::Reason::UnsupportedOffer);
    CHECK_STR(ct::explanation(ir.steps()[0]), "EPR AVS in SPR slot");
    CHECK_EQ(invalid.pd_requests + invalid.fc_requests + invalid.releases, 0);
}
// UGREEN X865 (2026-11-04): the attach's first list has 6 PDOs; the SPR AVS APDO comes with the re-sent list 350 ms later,
// in the same attach, AFTER the 5 V contract is Ready (100 ms) and inside the 500 ms baseline. The PD rows follow the list in
// hand until the first PD row starts.
static void test_pd_plan_follows_a_list_that_grows_during_the_attach() {
    Fake f; f.caps.num_pdos = 6;
    f.grown = f.caps; f.grown.num_pdos = 7; f.grown.pdos[6] = pd::decode_pdo(0xE004B145);
    f.grow_after_ms = 400; f.contract_delay_ms = 100;
    ct::Runner r(f);
    ct::Options o{.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::SprAvs)}; o.units.add(ct::Unit::Pd);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 170000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.evidence().flags & ct::SprAvsOffer, ct::SprAvsOffer);
    CHECK_EQ(r.evidence().num_pdos, 7);
    unsigned avs_pass = 0;
    for (const auto& s : r.steps()) avs_pass += s.algorithm == A::SprAvs && s.verdict == ct::Verdict::Pass;
    CHECK_EQ(avs_pass, 5u);
    for (const auto& s : r.steps()) if (!ct::is_mi_chain(s)) CHECK_EQ(s.verdict == ct::Verdict::Pass, true);
}
static void test_reannounced_identical_caps_are_not_a_change() {
    for (unsigned gone_ms : {2000u, 12000u}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        for (unsigned n = 0; n < 80 && r.state() != ct::State::Releasing; ++n) f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Releasing);
        f.caps.valid = false;                       // hard reset: the list is gone until the source announces again
        f.tick(r, gone_ms);
        if (gone_ms < 8000) { CHECK_EQ(r.reason() == ct::Reason::CapsChanged, false); f.caps.valid = true; f.tick(r, 300); CHECK_EQ(r.reason() == ct::Reason::CapsChanged, false); }
        else {   // never came back: the unit's remaining rows end as CapsChanged (a unit failure, not the run's reason)
            unsigned changed = 0;
            for (const auto& s : r.steps()) changed += s.reason == ct::Reason::CapsChanged;
            CHECK_EQ(changed > 0, true);
        }
    }
}
static void test_measured_dwell_and_plan_capacity() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 80 && r.state() != ct::State::Releasing; ++n) f.tick(r, 100);
    f.in.pd.held = true; f.tick(r, 700); CHECK_EQ(f.pd_requests, 1);
    f.in.pd.held = false; f.in.vbus_mv = 9000; f.tick(r, 300); CHECK_EQ(f.pd_requests, 1);
    f.in.vbus_mv = 5000; f.tick(r, 400); CHECK_EQ(f.pd_requests, 1);
    f.in.now += 1000; r.poll(f.in, f.caps); f.tick(r, 400); CHECK_EQ(f.pd_requests, 1);
    f.tick(r, 200); CHECK_EQ(f.pd_requests, 2);

    for (int mv : {5269, 5500, 5501}) {
        Fake released; ct::Runner rr(released); rr.start(released.caps, kPd, released.in, true);
        for (unsigned n = 0; n < 80 && rr.state() != ct::State::Releasing; ++n) released.tick(rr, 100);
        CHECK_EQ(rr.state(), ct::State::Releasing);
        released.in.vbus_mv = mv;
        released.tick(rr, 600);
        CHECK_EQ(released.pd_requests, mv <= 5500 ? 2 : 1);
    }

    Fake many; many.in.cap_mv = 15000; many.caps.num_pdos = 11; many.caps.epr = true;
    for (unsigned i = 0; i < 11; ++i) many.caps.pdos[i] = pd::decode_pdo(i < 7 ?
        0xE0000000 | (100u << 10) | 100 :
        0xD0000000 | (480u << 17) | (150u << 8) | 140);
    ct::Runner mr(many); const auto preview = ct::Runner::preview(many.caps, {}, many.in);
    mr.start(many.caps, {}, many.in, true);
    CHECK_EQ(preview.total, 109); CHECK_EQ(mr.steps().size(), preview.total);   // + the Xiaomi chain row
    CHECK_EQ(mr.steps().size() <= ct::kMaxSteps, true);
    // Rows are laid out in the unit order: the vendor modes first (FCP first), the PD rows in the middle (Vivo before them), the
    // standard protocols behind them: the plan's tail is the last QC3+ row, the last PD row sits before the standard protocols.
    CHECK_EQ(mr.steps().back().group, ct::Group::Qc3Plus);
    CHECK_EQ(mr.steps().front().group, ct::Group::Fcp);
    size_t last_pd = 0, first_qc = mr.steps().size();
    for (size_t n = 0; n < mr.steps().size(); ++n) {
        if (mr.steps()[n].group == ct::Group::Pd && !ct::is_mi_chain(mr.steps()[n])) last_pd = n;
        if (mr.steps()[n].group == ct::Group::Qc2 && first_qc == mr.steps().size()) first_qc = n;
    }
    CHECK_EQ(mr.steps()[last_pd].algorithm, A::EprAvs); CHECK_EQ(mr.steps()[last_pd].verdict, ct::Verdict::Skip);
    CHECK_EQ(last_pd < first_qc, true);
}
static void test_vivo_plan_runs_the_engine() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    const uint32_t only = ct::bit(A::Vivo);
    CHECK_EQ(r.start(f.caps, {.selected = only}, f.in, true), ct::Reason::None);
    const unsigned want[4] = {5000, 9000, 11000, 5000};
    CHECK_EQ(r.steps().size(), 4);
    for (unsigned i = 0; i < r.steps().size() && i < 4; ++i) {
        CHECK_EQ(r.steps()[i].algorithm, A::Vivo); CHECK_EQ(r.steps()[i].mv, want[i]);
        CHECK_EQ(r.steps()[i].verdict, ct::Verdict::Pending);
    }
    f.tick(r, 100000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.fc_requests, 4); CHECK_EQ(f.pd_requests, 0);   // VIVO 5 V rows are handshake proofs
    for (const auto p : f.protocols) CHECK_EQ(p, fc::Proto::Vivo);
    for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::NotImplemented, false);
}
static void test_pd_bundles() {
    Fake f; f.caps.epr = true; f.caps.num_pdos = 9;
    f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);
    f.caps.pdos[8] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
    for (const uint32_t mask : {ct::kPdFixedAlgorithms, ct::kPpsAlgorithms}) {
        ct::Runner r(f); r.start(f.caps, {.selected = mask}, f.in, true);
        unsigned epr = 0;
        for (const auto& s : r.steps()) {
            CHECK_EQ(bool(mask & ct::bit(s.algorithm)), true);
            CHECK_EQ(s.algorithm >= A::Pd30Revision && s.algorithm <= A::Pd32Revision, false);
            if (s.verdict != ct::Verdict::Skip && !ct::is_mi_chain(s))
                CHECK_EQ(pd::decode_pdo(s.pdo).type == pd::PdoType::Fixed, mask == ct::kPdFixedAlgorithms);
            epr += s.algorithm == A::Epr || s.algorithm == A::EprAvs;
        }
        CHECK_EQ(epr, mask == ct::kPdFixedAlgorithms ? 1 : 6);
    }
}
static void test_skip_while_held_releases_before_done() {
    // Dropping the monitor cap at every point of a PPS run must never end in Done while a contract is held.
    for (unsigned drop = 1000; drop < 12000; drop += 700) {
        Fake f; ct::Runner r(f);
        static constexpr ct::Options pps{.selected = ct::bit(A::Pps)};
        r.start(f.caps, pps, f.in, true);
        f.tick(r, drop);
        f.in.cap_mv = 9000;
        for (unsigned n = 0; n < 4000 && r.busy(); ++n) {
            f.tick(r, 100);
            // Done leaves the sink attached in PD mode: the source is back at 5 V once its attach delay is over.
            if (r.state() == ct::State::Done) { f.tick(r, 1000); CHECK_EQ(f.in.pd.held, false); CHECK_EQ(f.in.vbus_mv, f.end_vbus()); }
        }
        CHECK_EQ(r.busy(), false);
        CHECK_EQ(f.in.pd.held, false);
    }
}
static void test_release_retried_until_sink_lets_go() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
    f.release_ok = false; r.cancel(f.in);
    const int base = f.releases;
    f.tick(r, 2000);
    CHECK_EQ(f.releases - base >= 6, true);  // about every 250 ms while Releasing
    f.release_ok = true; f.tick(r, 1000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    // Unsafe keeps retrying and recovers once the sink finally releases.
    Fake g; ct::Runner q(g); q.start(g.caps, kPd, g.in, true);
    for (unsigned n = 0; n < 150 && g.pd_requests < 2; ++n) g.tick(q, 100);
    g.release_ok = false; q.cancel(g.in); g.tick(q, 9000);
    CHECK_EQ(q.state(), ct::State::Unsafe);
    const int b2 = g.releases;
    g.tick(q, 1000);
    CHECK_EQ(g.releases - b2 >= 3, true);
    g.release_ok = true; g.tick(q, 1500);
    CHECK_EQ(q.state(), ct::State::Stopped);
}
// Soak 2026-12-04 (Baseus 140W, 2 of 228 runs): one VBUS reading under 1 V while a PD row held its level (same attach, no reset)
// took the row's retry path, which took the contract for gone and never asked the sink to let go. VBUS stayed up, the sink stayed
// held (its keep-alives went on), the run ended Unsafe 10 s later and stayed busy. The release follows the sink's own state.
static void test_pd_row_vbus_glitch_still_releases_the_held_contract() {
    Fake f; f.step_ms = 10; f.noise_mv = 25; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);   // not flat: the row has a hold
    for (unsigned n = 0; n < 3000 && !(f.pd_requests == 2 && r.state() == ct::State::Holding); ++n) f.tick(r, 10);
    CHECK_EQ(r.state(), ct::State::Holding);
    CHECK_EQ(f.in.pd.held, true);
    const int mv = f.in.vbus_mv, base = f.releases, requests = f.pd_requests;
    f.in.vbus_mv = 400; f.tick(r, 10);   // one bad sample, the output never moved
    if (f.in.vbus_mv == 400) f.in.vbus_mv = mv;   // (the fake follows a release at once)
    f.tick(r, 1000);
    CHECK_EQ(f.releases > base, true);
    CHECK_EQ(r.state() != ct::State::Unsafe && r.state() != ct::State::Releasing, true);   // back at 5 V and on to the retry
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.pd_requests > requests, true);   // the row was asked again from 5 V
}
static Fake epr_run_fake();
// The same in EPR (run-01: the EPR AVS row held at 15 V, the sink's EPR keep-alives and AVS re-request going on): the release still
// goes to the sink, and the run goes on from 5 V.
static void test_epr_row_vbus_glitch_still_releases_the_held_contract() {
    Fake f = epr_run_fake(); f.step_ms = 10; ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
    for (unsigned n = 0; n < 30000 && !(f.in.pd.epr_mode && f.in.pd.mv > 20000 && r.state() == ct::State::Holding); ++n) f.tick(r, 10);
    CHECK_EQ(r.state(), ct::State::Holding);
    CHECK_EQ(f.in.pd.epr_mode && f.in.pd.held, true);
    const int mv = f.in.vbus_mv, base = f.releases;
    f.in.vbus_mv = 400; f.tick(r, 10);
    if (f.in.vbus_mv == 400) f.in.vbus_mv = mv;
    f.tick(r, 1000);
    CHECK_EQ(f.releases > base, true);
    f.tick(r, 240000);
    CHECK_EQ(r.state(), ct::State::Done);
}
// Unsafe stays the end state while VBUS is up, but an explicit stop (BACK, the remote stop) ends it: the sink is asked once more,
// the run stops with its reason, and START works again (the soak needed a host `pd release` for that).
static void test_stop_ends_an_unsafe_run() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
    f.release_ok = false; r.cancel(f.in); f.tick(r, 9000);
    CHECK_EQ(r.state(), ct::State::Unsafe);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::Busy);
    const int base = f.releases;
    r.cancel(f.in);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(r.reason(), ct::Reason::Release);
    CHECK_EQ(r.busy(), false);
    CHECK_EQ(f.releases, base + 1);   // the sink still held 15 V: asked once more
    f.release_ok = true; f.in.vbus_mv = 5000; f.in.pd.held = false; f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
}
static constexpr ct::Options kQc2{.selected = ct::bit(A::Qc2)};
static unsigned count_verdict_any(const ct::Runner& r, ct::Verdict v) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.verdict == v;
    return n;
}
static void test_fc_release_is_issued_once_per_row() {
    // Every fc release restarts the D+/D- reset hold; repeating it every 250 ms while Releasing made the next
    // handshake start inside a reset hold that then rewrote D+/D- under it ("no handshake" on a bank).
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.fc_releases, 1);   // one session for 5/9/12 V (9 V and 12 V are retargets), released once at the unit's end
}
static void test_fcp_rows_after_the_first_are_retargets_in_one_session() {
    // The FCP 9 V and 12 V rows ride the session the 5 V row opened (as AFC / QC2 do): a retarget does not repeat the
    // caps read or the attach, and the unit releases once at its end.
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Fcp)}, f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.fc_requests, 3);
    CHECK_EQ(f.retarget_log.size(), 3u);
    CHECK_EQ(f.retarget_log[0], false); CHECK_EQ(f.retarget_log[1], true); CHECK_EQ(f.retarget_log[2], true);
    CHECK_EQ(f.fc_mvs[0], 5000); CHECK_EQ(f.fc_mvs[1], 9000); CHECK_EQ(f.fc_mvs[2], 12000);
    CHECK_EQ(f.fc_releases, 1);
}
// legacy-detect P11: the SCP unit starts on the FCP unit's live session (no release, no gap, no second handshake). The verdicts are
// the ones a run with Chain 1 (every unit its own session) gives; only the time and one release go.
struct JoinRun { std::vector<ct::Verdict> v; uint32_t ms = 0; int releases = 0, joins = 0, requests = 0; std::vector<bool> retargets; };
static JoinRun run_fcp_scp(uint32_t chain, bool joinable, fc::Proto no_response = fc::Proto::Qc2) {
    Fake f; f.caps = {}; f.joinable = joinable; f.no_response_proto = no_response; ct::Runner r(f);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), chain), true);   // after the Fake: a new one starts from the constants
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Fcp) | ct::bit(A::Scp)}, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    JoinRun out;
    for (const auto& s : r.steps()) out.v.push_back(s.verdict);
    out.ms = f.in.now - t0; out.releases = f.fc_releases; out.joins = f.joins; out.requests = f.fc_requests; out.retargets = f.retarget_log;
    ct::legacy_tune_reset();
    return out;
}
static void test_scp_unit_joins_the_fcp_session() {
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::Chain), 2u);   // on by default
    const JoinRun own = run_fcp_scp(1, true), joined = run_fcp_scp(2, true);
    CHECK_EQ(own.joins, 0); CHECK_EQ(joined.joins, 1);
    CHECK_EQ(joined.v == own.v, true);
    CHECK_EQ(joined.releases, own.releases - 1);
    CHECK_EQ(joined.ms + 500 <= own.ms, true);
    CHECK_EQ(joined.requests, own.requests);
    // Not joinable (no live FCP session in the engine): the row opens its own session in the same place, same verdicts.
    const JoinRun refused = run_fcp_scp(2, false);
    CHECK_EQ(refused.joins, 1);
    CHECK_EQ(refused.v == own.v, true);
    CHECK_EQ(refused.requests, own.requests);
    CHECK_EQ(refused.retargets == own.retargets, true);
    // FCP's 9 / 12 V rows fail: no live session to hand over, the SCP unit starts as before.
    const JoinRun failed = run_fcp_scp(2, true, fc::Proto::Fcp);
    CHECK_EQ(failed.joins, 0);
    CHECK_EQ(failed.v == run_fcp_scp(1, true, fc::Proto::Fcp).v, true);
}
static void test_5v_row_needs_the_handshake() {
    // 5 V is what every source gives: a source that refuses the handshake passes no row, the 5 V one included. The 5 V row opens
    // the session, so its failure is the unit's: 9 V and 12 V are retargets in it and are skipped (no request of their own).
    Fake f; f.caps = {}; f.request_ok = false; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 12000);   // the unit's own detach and attach come first
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
    CHECK_EQ(f.fc_requests, 1);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 1);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Skip), 2);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Pass), 0);
}
static unsigned count_verdict(const ct::Runner& r, ct::Group g, ct::Verdict v) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.group == g && s.verdict == v;
    return n;
}
static void test_source_drop_recovers_on_a_non_pd_source() {
    // A bank that resets on an unsupported level: the row fails, the run waits for vSafe5V and carries on.
    Fake f; f.caps = {}; f.drop_at = 2; ct::Runner r(f);   // request 1 = the 5 V row, request 2 = the 9 V row
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 20000);   // the 4 s outage ends the wait the moment VBUS is back
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_verdict(r, ct::Group::Qc2, ct::Verdict::Pass), 2);
    CHECK_EQ(count_verdict(r, ct::Group::Qc2, ct::Verdict::Fail), 1);
    CHECK_EQ(r.steps()[1].reason, ct::Reason::Lost);
}
// Source loss ends the legacy session. Nothing of the handshake survives it: the row after a lost one opens its own session
// (retarget=false, so the engine runs the whole handshake again) instead of retargeting inside the dead one. ("confirmed" in the
// [FC] start line is the user's consent for levels above 5 V, not a memory of a handshake.)
static void test_a_lost_row_ends_the_session_so_the_next_row_handshakes_again() {
    for (const auto a : {A::Qc2, A::Qc3, A::Qc3Plus}) {
        Fake f; f.caps = {}; f.drop_at = 2; ct::Runner r(f);   // request 2 = the second row of the unit
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(a)}, f.in, true), ct::Reason::None);
        f.tick(r, 90000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(r.steps()[1].reason, ct::Reason::Lost);
        // The request right after the lost one is a fresh session; a later request in that session may retarget again.
        CHECK_EQ(f.fc_requests >= 3, true);
        CHECK_EQ(f.retarget_log[1], true);                        // the lost row itself was a retarget in the first session
        CHECK_EQ(f.retarget_log[2], false);                       // the row after the loss opens a new session
    }
}
static void test_session_blip_with_vbus_up_is_not_source_lost() {
    // A legacy row whose session counter ticks (CC glitch) while VBUS stays at the level is not "source lost".
    Fake f; f.caps = {}; f.glitch_at = 2; ct::Runner r(f);   // request 2 = the 9 V row
    r.start(f.caps, kQc2, f.in, true);
    f.tick(r, 20000);
    CHECK_EQ(r.state(), ct::State::Done);
    for (const auto& st : r.steps()) CHECK_EQ(st.reason == ct::Reason::Lost, false);
}
static void test_source_gone_stops_the_run() {
    Fake f; f.caps = {}; f.drop_at = 2; f.gone = true; ct::Runner r(f);   // request 2 = the 9 V row
    r.start(f.caps, kQc2, f.in, true);
    f.tick(r, 40000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(r.reason(), ct::Reason::Lost);
}
static void test_pd_row_survives_one_source_hard_reset() {
    // The source resets mid-row and is back within 3 s: the row is asked again once, the run goes on.
    Fake f; f.pd_drop_at = 2; ct::Runner r(f);   // request 1 = the 5 V row, request 2 = the 9 V row
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned pass = 0, fail = 0;
    for (const auto& s : r.steps()) { pass += s.group == ct::Group::Pd && s.verdict == ct::Verdict::Pass; fail += s.verdict == ct::Verdict::Fail; }
    CHECK_EQ(fail, 0u); CHECK_EQ(pass >= 5, true);
}
static void test_pd_row_gives_up_after_a_second_source_hard_reset() {
    // The same row loses the source twice (it comes back each time): that row fails, the others still run.
    Fake f; f.pd_drop_at = 2; f.pd_drop_times = 2; ct::Runner r(f);
    r.start(f.caps, kPd, f.in, true);
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned lost = 0, pass = 0;
    for (const auto& s : r.steps()) { lost += s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Lost; pass += s.group == ct::Group::Pd && s.verdict == ct::Verdict::Pass; }
    CHECK_EQ(lost, 1u); CHECK_EQ(pass >= 5, true);
}
// pattern pps-off-at-no-load (splitter run, 2026-11-10): a programmable level the source accepts and then drops while the port
// draws ~0 mA is "needs load" (a Skip), not "source lost". Only that exact signature: Accept, no PS_RDY, VBUS collapsed, ~0 mA.
struct CollapseRows { unsigned n = 0, needs_load = 0, lost = 0, other_fail = 0, passed = 0; };
static CollapseRows collapse_rows(const ct::Runner& r, A algorithm) {
    CollapseRows c;
    for (const auto& s : r.steps()) {
        if (s.group != ct::Group::Pd || s.algorithm != algorithm || s.mv <= 5000 || s.hunt) continue;
        ++c.n;
        c.needs_load += s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::NeedsLoad;
        c.lost += s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Lost;
        c.other_fail += s.verdict == ct::Verdict::Fail && s.reason != ct::Reason::Lost;
        c.passed += s.verdict == ct::Verdict::Pass;
    }
    return c;
}
static void test_pps_accepted_then_dropped_at_no_load_is_needs_load() {
    for (const int ma : {0, 10}) {
        Fake f; f.collapse_on = pd::PdoType::Pps; f.collapse_ma = ma;
        ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        f.tick(r, 400000);
        CHECK_EQ(r.state(), ct::State::Done);
        const auto c = collapse_rows(r, A::Pps);
        CHECK_EQ(c.n >= 2u, true);
        CHECK_EQ(c.needs_load, c.n); CHECK_EQ(c.lost, 0u); CHECK_EQ(c.other_fail, 0u);   // every raised PPS row of the run, none chain-skipped
        CHECK_STR(ct::name(ct::Reason::NeedsLoad), "needs load");
        for (const auto& s : r.steps()) {
            if (s.reason == ct::Reason::NeedsLoad) CHECK_EQ(s.verdict, ct::Verdict::Skip);
            if (s.algorithm == A::Pd3Fixed && !ct::is_mi_chain(s)) CHECK_EQ(s.verdict, ct::Verdict::Pass);   // the fixed rows of the same source are untouched
            CHECK_EQ(s.verdict == ct::Verdict::Running || s.verdict == ct::Verdict::Pending, false);
        }
    }
}
static void test_pps_collapse_with_current_drawn_stays_lost() {
    // 80 mA is over the no-load bound and under the load abort (kLoadAbortMa): the source lost a row that carried a load
    Fake f; f.collapse_on = pd::PdoType::Pps; f.collapse_ma = 80;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    const auto c = collapse_rows(r, A::Pps);
    CHECK_EQ(c.n >= 2u, true); CHECK_EQ(c.lost, c.n); CHECK_EQ(c.needs_load, 0u);
    // 400 mA is a load abort (Inline) today: it must not read "needs load" either
    Fake g; g.collapse_on = pd::PdoType::Pps; g.collapse_ma = 400;
    ct::Runner q(g); q.start(g.caps, kPd, g.in, true);
    g.tick(q, 400000);
    CHECK_EQ(count_reason_all(q, ct::Reason::NeedsLoad), 0u);
}
static void test_fixed_row_collapse_stays_lost() {
    Fake f; f.collapse_on = pd::PdoType::Fixed; f.collapse_ma = 0;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    const auto c = collapse_rows(r, A::Pd3Fixed);
    CHECK_EQ(c.n >= 2u, true); CHECK_EQ(c.lost, c.n); CHECK_EQ(c.needs_load, 0u);   // a fixed source output must hold at no load
    CHECK_EQ(count_reason_all(r, ct::Reason::NeedsLoad), 0u);
}
static void test_pps_collapse_after_ps_rdy_stays_lost() {
    Fake f; f.collapse_on = pd::PdoType::Pps; f.collapse_ma = 0; f.collapse_after_ready = true;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    const auto c = collapse_rows(r, A::Pps);
    CHECK_EQ(c.n >= 2u, true); CHECK_EQ(c.lost, c.n); CHECK_EQ(c.needs_load, 0u);   // the source did deliver the level: PS_RDY was the proof
    CHECK_EQ(count_reason_all(r, ct::Reason::NeedsLoad), 0u);
}
// ROADMAP "PPS coverage" item 1: a source that advertises 3.3 V but regulates at 5 V is a fail "floor at 5.0 V" with
// measured_mv = the reached level (the PdLow low-edge row reports its floor, not only pass/fail).
static void test_low_edge_that_regulates_at_5v_is_a_floored_fail() {
    Fake f; f.caps.pdos[5] = pd::decode_pdo(0xc0000000u | (110u << 17) | (33u << 8) | 100);   // PPS 3.3-11 V 5 A
    f.low_mv_for_3v3 = 5000;   // the 3.3 V request is granted (PS_RDY) but the output stays at 5 V
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    bool seen = false;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Pps || s.mv != 3300) continue;
        seen = true;
        CHECK_EQ(int(s.verdict), int(ct::Verdict::Fail));
        CHECK_EQ(int(s.reason), int(ct::Reason::Floored));
        CHECK_EQ(s.measured_mv, 5000);   // the floor the source held
    }
    CHECK_EQ(seen, true);
    CHECK_STR(ct::name(ct::Reason::Floored), "floored above target");
    // the levels above the floor still ran (no chain skip)
    CHECK_EQ(count_reason_all(r, ct::Reason::Floored), 1u);
}
// Item G: the PS_RDY timing quirks are noted (Evidence::timing, one [CT] line per flagged row), never judged: the verdicts of a run
// whose source is late / inferred / out of band equal the verdicts of the same run without the quirk.
static std::vector<std::pair<ct::Verdict, ct::Reason>> verdicts_of(const ct::Runner& r) {
    std::vector<std::pair<ct::Verdict, ct::Reason>> v;
    for (const auto& s : r.steps()) v.emplace_back(s.verdict, s.reason);
    return v;
}
static void test_ps_rdy_late_is_noted_and_never_judged() {
    static_assert(!ct::ps_rdy_late(550, false) && ct::ps_rdy_late(551, false) && !ct::ps_rdy_late(1020, true) && ct::ps_rdy_late(1021, true));
    Fake plain; ct::Runner rp(plain); run_pps_only(plain, rp);
    CHECK_EQ(rp.evidence().timing, 0);
    CHECK_EQ(rp.evidence().ps_rdy_max, 0);
    Fake f; f.ps_rdy_delay_ms = 700; ct::Runner r(f); run_pps_only(f, r);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ((r.evidence().timing & ct::PsRdyLate) != 0, true);
    CHECK_EQ((r.evidence().timing & (ct::PsRdyInferred | ct::PsRdyOutOfBand)) == 0, true);
    CHECK_EQ(r.evidence().ps_rdy_max, 35);   // 700 ms in 20 ms units
    CHECK_EQ(verdicts_of(r) == verdicts_of(rp), true);
    Fake ok; ok.ps_rdy_delay_ms = 500; ct::Runner ro(ok); run_pps_only(ok, ro);   // inside the spec maximum: nothing to note
    CHECK_EQ(ro.evidence().timing, 0);
    CHECK_EQ(ro.evidence().ps_rdy_max, 25);
}
static void test_ps_rdy_inferred_is_noted_and_never_judged() {
    Fake plain; ct::Runner rp(plain); run_pps_only(plain, rp);
    Fake f; f.ps_rdy_inferred_fake = true; ct::Runner r(f); run_pps_only(f, r);
    CHECK_EQ((r.evidence().timing & ct::PsRdyInferred) != 0, true);
    CHECK_EQ(verdicts_of(r) == verdicts_of(rp), true);
}
// FH22 (2026-11-08): PS_RDY at a 21 V contract with 19.42 V delivered. The capped rows keep their Capped verdict; the quirk is noted.
static void test_ps_rdy_out_of_band_is_noted_and_never_judged() {
    Fake f; f.pd_max_mv = 19400; ct::Runner r(f); run_pps_only(f, r);
    CHECK_EQ((r.evidence().timing & ct::PsRdyOutOfBand) != 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::Capped) >= 1u, true);
    Fake plain; ct::Runner rp(plain); run_pps_only(plain, rp);
    CHECK_EQ((rp.evidence().timing & ct::PsRdyOutOfBand) == 0, true);
}


// ... and never for a run without a sweep row.
static void test_sweep_live_is_idle_without_a_sweep_row() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    for (unsigned i = 0; i < 300; ++i) { f.tick(r, 100); CHECK_EQ(r.sweep_live().active, false); }
}
// The planner sweeps only when asked: without Options::pps_sweep (the charger-test session sets it for its default run, a
// journal of an older run or charger-sweep off leaves it out) the plan holds no sweep row at all.
static void test_pps_deep_sweep_is_opt_in() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    for (const auto& s : r.steps()) CHECK_EQ(ct::is_sweep(s), false);
    CHECK_EQ(r.sweep_view().rows.size(), 0u);
}
// PD Stress borrows the deep sweep's point buffer: refused while a run is on, empties the view when granted, hands out the whole buffer.
static void test_claim_sweep_record_lends_the_point_buffer() {
    Fake f;
    ct::Runner r(f);
    ct::Options o{.selected = ct::bit(A::Pps)};
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 30);   // running
    CHECK_EQ(r.busy(), true);
    CHECK_EQ(r.claim_sweep_record().size(), 0u);   // refused while a test runs
    f.tick(r, 900000);
    CHECK_EQ(r.state(), ct::State::Done);
    const auto rec = r.claim_sweep_record();
    CHECK_EQ(rec.size(), size_t(ctsweep::kMaxPoints));
    CHECK_EQ(rec.size() >= 636u, true);   // the PD Stress record (kRecordWords) fits
    CHECK_EQ(r.sweep_view().rows.size(), 0u);   // the old plot is gone, not misread through a foreign record
    CHECK_EQ(r.sweep_view().points.size(), 0u);
    rec[0] = 123;   // the span is writable and stays valid
    CHECK_EQ(r.sweep_view().points.size(), 0u);
}



// walk-settle, pure: WalkSteady needs kWalkSteadySamples samples inside the window, all within kWalkSteadyMv.
static void test_walk_steady_window() {
    ct::WalkSteady w;
    CHECK_EQ(w.steady(), false);
    w.add(1000, 13007); CHECK_EQ(w.steady(), false);
    w.add(1100, 13004); CHECK_EQ(w.steady(), false);   // only 2 samples
    w.add(1200, 13001); CHECK_EQ(w.steady(), false);   // span 6 mV > 3: still settling
    w.add(1300, 12990); w.add(1400, 12990);
    CHECK_EQ(w.steady(), false);                       // the window still holds the 13001 sample: span 11 mV
    w.add(1600, 12990);                                // the 1200 sample is now older than the window
    CHECK_EQ(w.steady(), true);                        // 12990 x3 inside 300 ms
    w.add(1700, 13004);                                // a ripple back up: span 14 mV
    CHECK_EQ(w.steady(), false);
    w.clear();
    CHECK_EQ(w.steady(), false);
}

static void test_walk_steady_mean() {
    ct::WalkSteady w;
    CHECK_EQ(w.mean(777), 777);                        // empty: the fallback
    w.add(1000, 13040); w.add(1100, 12960);
    CHECK_EQ(w.mean(0), 13000);
    w.add(1200, 13040); w.add(1300, 12960);
    CHECK_EQ(w.mean(0), 13000);
    w.add(1500, 13010);                                // 1000 and 1100 left the 300 ms window: 13040, 12960, 13010 remain
    CHECK_EQ(w.mean(0), 13003);
}
// The step-walk caution's note: the mean move rounded to 10 mV from 50 up (96 and 101 both read 100), the nominal step it should have been.
static void test_caution_text_names_the_step_that_was_measured() {
    auto text = [](A a, uint8_t detail, ct::Reason r = ct::Reason::StepResolution) {
        ct::Step s; s.algorithm = a; s.reason = r; s.detail = detail;
        char b[40] = {}; const size_t n = ct::caution_text(s, b);
        CHECK_EQ(n, strlen(b));
        return std::string(b);
    };
    CHECK_STR(text(A::Pps, 100).c_str(), "steps 100mV, not 20mV");
    CHECK_STR(text(A::Pps, 96).c_str(), "steps 100mV, not 20mV");
    CHECK_STR(text(A::Pps, 101).c_str(), "steps 100mV, not 20mV");
    CHECK_STR(text(A::Pps, 15).c_str(), "steps 15mV, not 20mV");   // a short sum: exact below 50
    CHECK_STR(text(A::Pps, 0).c_str(), "steps ignored");
    CHECK_STR(text(A::SprAvs, 200).c_str(), "steps 200mV, not 100mV");
    CHECK_STR(text(A::EprAvs, 0).c_str(), "steps ignored");
    CHECK_STR(text(A::Pps, 100, ct::Reason::None).c_str(), "");       // any other reason: nothing
    // the transition check: the first finding, then how many more (flag bits 1 overshoot, 2 slow rise, 4 transient, 8 level off)
    CHECK_STR(text(A::Pps, 1, ct::Reason::ProgCheck).c_str(), "overshoot");
    CHECK_STR(text(A::Pps, 5, ct::Reason::ProgCheck).c_str(), "overshoot +1");
    CHECK_STR(text(A::SprAvs, 14, ct::Reason::ProgCheck).c_str(), "slow rise +2");
    CHECK_STR(text(A::Pps, 8, ct::Reason::ProgCheck).c_str(), "level off");
    CHECK_STR(text(A::Pps, 0, ct::Reason::ProgCheck).c_str(), "");
    { ct::Step p; p.reason = ct::Reason::ProgCheck; p.detail = 6; CHECK_STR(ct::explanation(p), "slow rise"); CHECK_STR(ct::name(ct::Reason::ProgCheck), "transition check"); }
    ct::Step s; s.reason = ct::Reason::StepResolution; s.detail = 100;
    char tiny[8]; CHECK_EQ(ct::caution_text(s, tiny) < sizeof tiny, true);   // never past the buffer
}
// A PD source that goes dark mid-row (its output collapsed or we Hard Reset it): VBUS 0, the offer list gone, no
// session. Lenovo C135, hardware 2026-11-03: VBUS drained 20 V -> 0 in 9 s, then every later row said "offers changed".
static void run_to_pd_row(Fake& f, ct::Runner& r, size_t row) {
    f.noise_mv = 25;   // not flat: the row has a hold to be cut in
    for (unsigned n = 0; n < 600 && !(r.index() == row && r.state() == ct::State::Holding); ++n) f.tick(r, 100);
    CHECK_EQ(r.index(), row); CHECK_EQ(r.state(), ct::State::Holding);
}
static void go_dark(Fake& f, ct::Runner& r, unsigned dark_ms, bool hard_reset) {
    if (hard_reset) ++f.in.pd.source_hard_resets; else ++f.in.session;
    f.caps.valid = false;
    for (unsigned n = 0; n < dark_ms; n += 100) { f.in.vbus_mv = 0; f.in.pd.state = pd::SinkState::Idle; f.in.pd.held = false; f.in.pd.mv = 5000; f.tick(r, 100); }
}
static void come_back(Fake& f) {
    f.in.vbus_mv = 5000; f.caps.valid = true; ++f.in.session;
    f.in.pd.state = pd::SinkState::Ready; f.in.pd.result = pd::SinkResult::Ok; f.in.pd.pos = 1; f.in.pd.mv = 5000;
}
static void test_dark_source_that_returns_is_not_a_change() {
    for (bool hard : {true, false}) for (unsigned dark_ms : {3000u, 6000u, 9000u}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        run_to_pd_row(f, r, 3);
        go_dark(f, r, dark_ms, hard);
        come_back(f);
        f.tick(r, 150000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& st : r.steps()) { CHECK_EQ(st.reason == ct::Reason::CapsChanged, false); CHECK_EQ(st.verdict == ct::Verdict::Skip && !ct::is_mi_chain(st), false); }
        unsigned pass = 0;
        for (const auto& st : r.steps()) pass += st.group == ct::Group::Pd && st.verdict == ct::Verdict::Pass;
        CHECK_EQ(pass >= 6, true);   // the row that was cut is asked again, the rows behind it still run
    }
}
// CUKTECH C1, 2026-11-04: the Xiaomi auth unlock re-announces the PPS APDOs mid-run with the current
// limit raised (5 A -> 6 A). Same type and voltage range, only the current grew: the planned rows are
// still covered by the new list, so this is not "offers changed" and the run completes.
static void test_apdo_current_grow_is_not_offers_changed() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    run_to_pd_row(f, r, 3);
    for (unsigned n = 5; n <= 6; ++n) f.caps.pdos[n] = pd::decode_pdo((f.caps.pdos[n].raw & ~0x7Fu) | 0x78u);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    for (const auto& st : r.steps()) CHECK_EQ(st.reason == ct::Reason::CapsChanged, false);
    unsigned pass = 0;
    for (const auto& st : r.steps()) pass += st.group == ct::Group::Pd && st.verdict == ct::Verdict::Pass;
    CHECK_EQ(pass >= 6, true);
}
static void test_dark_source_that_never_returns_is_source_lost() {
    for (bool hard : {true, false}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        run_to_pd_row(f, r, 3);
        go_dark(f, r, 40000, hard);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.reason(), ct::Reason::Lost);
        for (const auto& st : r.steps()) CHECK_EQ(st.reason == ct::Reason::CapsChanged, false);   // not "offers changed": nothing is offered
    }
}
static void test_pd_row_cut_twice_by_hard_resets_fails_and_the_run_goes_on() {
    // pattern src-reset-after-pps: the row is cut, asked again, cut again. It fails with the reason, the rest still runs.
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    run_to_pd_row(f, r, 3);
    go_dark(f, r, 2500, true); come_back(f);
    for (unsigned n = 0; n < 600 && !(r.index() == 3 && r.state() == ct::State::Holding); ++n) f.tick(r, 100);
    CHECK_EQ(r.index(), 3u);   // the retry is under way
    go_dark(f, r, 2500, true); come_back(f);
    f.tick(r, 150000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.steps()[3].verdict, ct::Verdict::Fail);
    CHECK_EQ(r.steps()[3].reason == ct::Reason::HardReset || r.steps()[3].reason == ct::Reason::Lost, true);
    unsigned pass = 0;
    for (const auto& st : r.steps()) pass += st.group == ct::Group::Pd && st.verdict == ct::Verdict::Pass;
    CHECK_EQ(pass >= 5, true);
}
// A source lost while the row holds a contract it had made at the maximum says nothing about the current: the retry asks the maximum
// again and no "5A failed, 1A ok" (hardware 2026-12-23).
static void test_a_source_lost_in_the_hold_keeps_the_rows_current() {
    for (bool hard : {true, false}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        run_to_pd_row(f, r, 3);
        const unsigned ma = r.steps()[3].ma;
        CHECK_EQ(ma > 1000, true);
        go_dark(f, r, 2500, hard);
        come_back(f);
        f.tick(r, 150000);
        CHECK_EQ(r.state(), ct::State::Done);
        const ct::Step &s = r.steps()[3];
        CHECK_EQ(s.verdict, ct::Verdict::Pass);
        CHECK_EQ(s.reason == ct::Reason::MaxRefused, false);
        CHECK_EQ(s.ma, ma);
    }
}

// The same one reading, or a detach, while the row is still being asked for: no reset and no Reject was seen, so the retry asks the
// row's full current too (hardware 2026-12-23: one sample turned a healthy 3 A row into "3A failed, 1A ok").
static void test_a_lost_source_retries_the_row_at_its_full_current() {
    for (const bool holding : {false, true}) for (const bool lasts : {false, true}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        if (holding) run_to_pd_row(f, r, 3);
        else for (unsigned n = 0; n < 60000 && !(r.index() == 3 && r.state() == ct::State::Requesting); ++n) f.tick(r, 1);
        CHECK_EQ(r.state(), holding ? ct::State::Holding : ct::State::Requesting);
        const unsigned ma = r.steps()[3].ma;
        CHECK_EQ(ma > 1000, true);
        if (lasts) { go_dark(f, r, 2500, false); come_back(f); }
        else {
            const int mv = f.in.vbus_mv;
            f.in.vbus_mv = 0;
            f.tick(r, 1);
            f.in.vbus_mv = mv;
        }
        f.tick(r, 150000);
        CHECK_EQ(r.state(), ct::State::Done);
        const ct::Step &s = r.steps()[3];
        CHECK_EQ(s.verdict, ct::Verdict::Pass);
        CHECK_EQ(s.reason == ct::Reason::MaxRefused, false);
        CHECK_EQ(s.ma, ma);
    }
}

// One 0 mV reading while the row is handed back is no lost source (hardware 2026-12-23: a single sample ended the run). A loss
// that lasts is still seen within a fraction of a second.
static void test_one_dark_sample_in_the_release_is_no_lost_source() {
    for (const bool lasts : {false, true}) {
        Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        run_to_pd_row(f, r, 3);
        for (unsigned n = 0; n < 3000 && r.state() != ct::State::Releasing; ++n) f.tick(r, 10);
        CHECK_EQ(r.state(), ct::State::Releasing);
        const int mv = f.in.vbus_mv;
        f.in.vbus_mv = 0;
        f.tick(r, 10);
        if (lasts) {
            for (unsigned n = 0; n < 20; ++n) { f.in.vbus_mv = 0; f.tick(r, 10); }
            CHECK_EQ(r.reason(), ct::Reason::Lost);
        } else {
            f.in.vbus_mv = mv;
            f.tick(r, 150000);
            CHECK_EQ(r.state(), ct::State::Done);
            CHECK_EQ(r.reason() == ct::Reason::Lost, false);
        }
    }
}

// An ordinary (non-hunt) PD row answered by a Hard Reset the SOURCE sends. The sink counts that in source_hard_resets only (hardware
// 2026-11-07): the runner must still see it, handle it once (one retry, or the HardReset verdict after the second) and never both.
static unsigned requests_of(const Fake& f, const ct::Step& s) {
    unsigned n = 0; for (const auto& c : f.choices) n += c.pos == s.pos && c.mv == s.mv;   // the retry asks 1 A, the first try the maximum
    return n;
}
static void test_ordinary_pd_row_answered_by_a_source_hard_reset_is_retried_once() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    run_to_pd_row(f, r, 3);
    f.reset_at = f.in.now + 100;
    f.tick(r, 150000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.in.pd.hard_resets, 0u); CHECK_EQ(f.in.pd.source_hard_resets, 1u);
    CHECK_EQ(r.steps()[3].verdict, ct::Verdict::Pass);   // asked again after the source came back: the reset did not fail it
    CHECK_EQ(requests_of(f, r.steps()[3]), 2u);          // the original and exactly one retry, not one per poll that saw the reset
    for (const auto& st : r.steps()) { CHECK_EQ(st.verdict == ct::Verdict::Fail, false); CHECK_EQ(st.reason == ct::Reason::CapsChanged, false); }
}
static void test_ordinary_pd_row_cut_by_a_second_source_hard_reset_fails_with_the_reason() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    run_to_pd_row(f, r, 3);
    f.reset_at = f.in.now + 100;
    for (unsigned n = 0; n < 900 && !(f.in.pd.source_hard_resets == 1 && r.index() == 3 && r.state() == ct::State::Holding); ++n) f.tick(r, 100);
    CHECK_EQ(f.in.pd.source_hard_resets, 1u);
    f.reset_at = f.in.now + 100;   // the retry of the same row is cut as well
    f.tick(r, 150000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.in.pd.source_hard_resets, 2u);
    CHECK_EQ(r.steps()[3].verdict, ct::Verdict::Fail); CHECK_EQ(r.steps()[3].reason, ct::Reason::HardReset);
    CHECK_EQ(requests_of(f, r.steps()[3]), 2u);
    unsigned fail = 0, pass = 0;
    for (const auto& st : r.steps()) { fail += st.verdict == ct::Verdict::Fail; pass += st.group == ct::Group::Pd && st.verdict == ct::Verdict::Pass; }
    CHECK_EQ(fail, 1u); CHECK_EQ(pass >= 5, true);
}
static void test_pps_low_step_landing_below_the_band_fails_only_that_row() {
    // pattern no-psrdy-on-downstep: a PPS list that starts at 3.3 V; the source's output sits at 2.1 V on that step.
    // The row fails on its own, the rows and groups behind it are not skipped.
    Fake f; f.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 64);
    f.low_mv_for_3v3 = 2100;
    ct::Runner r(f); r.start(f.caps, {.selected = ct::bit(A::Pps)}, f.in, true);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned skipped = 0, failed = 0, low = 0, pass = 0;
    for (const auto& st : r.steps()) {
        skipped += st.verdict == ct::Verdict::Skip && st.group == ct::Group::Pd && st.pos == 6;
        failed += st.verdict == ct::Verdict::Fail; pass += st.verdict == ct::Verdict::Pass;
        low += st.mv == 3300 && st.verdict == ct::Verdict::Fail;
    }
    CHECK_EQ(low, 1u); CHECK_EQ(failed, 1u); CHECK_EQ(skipped, 0u); CHECK_EQ(pass >= 5, true);
}
// pattern latch-off-low-pps: the risky low edge of a programmable range runs last, so a source that dies there costs that row.
static ct::Options kLow3v3 = {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Pps) | ct::bit(A::Qc2) | ct::bit(A::Afc) | ct::bit(A::Fcp)};
static void low_pps_caps(Fake& f) { f.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 64); }
static bool low_pps(const ct::Step& s) { return s.group == ct::Group::Pd && s.algorithm == A::Pps && s.mv < 5000; }
static void test_low_programmable_rows_are_planned_last() {
    {
        Fake f; low_pps_caps(f);
        ct::Options o = kLow3v3;
        ct::Runner r(f); r.start(f.caps, o, f.in, true);
        const auto st = r.steps();
        size_t first = st.size(), n_low = 0, last_other = 0;
        for (size_t i = 0; i < st.size(); ++i) {
            if (low_pps(st[i])) { first = std::min(first, i); ++n_low; } else last_other = i;
        }
        CHECK_EQ(n_low >= 1, true);
        // Every low programmable row sits behind every other row (the PdLow unit is the last one of the default order).
        for (size_t i = first; i < st.size(); ++i) CHECK_EQ(low_pps(st[i]), true);
        CHECK_EQ(last_other < first, true);
        CHECK_EQ(st[first].continuous, false);   // starts from a released 5 V contract, not from the previous row
        for (size_t i = first + 1; i < st.size() && low_pps(st[i]); ++i) CHECK_EQ(st[i].continuous, true);
        // the preview lists the same rows
        const auto pv = ct::Runner::preview(f.caps, o, f.in);
        CHECK_EQ(pv.total, unsigned(st.size()));
    }
}
static void test_latch_off_at_the_low_step_ends_done_with_a_reason() {
    for (uint32_t delay : {0u, 300u, 800u, 1500u}) {
        Fake f; low_pps_caps(f); f.latch_mv = 3300; f.latch_delay_ms = delay;
        ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        f.tick(r, 100000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(r.reason(), ct::Reason::None);
        unsigned shut = 0, pass = 0, pending = 0, lost_skips = 0;
        for (const auto& s : r.steps()) {
            if (s.mv == 3300 && s.group == ct::Group::Pd) { CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::ShutOff); }
            shut += s.reason == ct::Reason::ShutOff && s.verdict == ct::Verdict::Fail;
            pass += s.verdict == ct::Verdict::Pass;
            pending += s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running;
            lost_skips += s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::Lost;
        }
        CHECK_EQ(shut, 1u); CHECK_EQ(pending, 0u); CHECK_EQ(lost_skips, 0u);
        CHECK_EQ(pass >= 8, true);   // everything before the low step was proven
    }
}
static void test_latch_off_that_returns_is_not_shut_off() {
    Fake f; low_pps_caps(f); f.latch_mv = 3300;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 1500 && !f.latched; ++n) f.tick(r, 100);
    CHECK_EQ(f.latched, true);
    f.tick(r, 4000); f.revive();   // a mains replug inside the recovery window
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
    for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::ShutOff, false);
}
// The C135 on the 3.3 V row: the output is cut, comes back by itself with its own Hard Reset about 3 s later and announces
// its list again a little after that. Hardware run 2026-11-03: the sink asked for PDO 6 into the invalid list ("no source
// caps") and the row was recorded as a request failure. It must wait for the list and say what happened instead.
static void test_cut_that_recovers_on_its_own_is_recorded_as_such() {
    for (uint32_t caps_after : {0u, 700u, 2500u}) {
        Fake f; low_pps_caps(f); f.latch_mv = 3300; f.latch_delay_ms = 300; f.recover_after_ms = 3300; f.caps_after_ms = caps_after;
        ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        unsigned cut = 0, request_fail = 0, pass = 0;
        for (const auto& s : r.steps()) {
            if (s.mv == 3300 && s.group == ct::Group::Pd) { CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::CutRecovered); }
            cut += s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::CutRecovered;
            request_fail += s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Request;
            pass += s.verdict == ct::Verdict::Pass;
            CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
        }
        CHECK_EQ(cut, 1u); CHECK_EQ(request_fail, 0u); CHECK_EQ(pass >= 8, true);
    }
}
// The rows behind a recovered cut wait for the list: no PDO is requested while the source announces nothing.
static void test_no_request_into_an_invalid_list_after_a_recovered_cut() {
    Fake f; low_pps_caps(f); f.latch_mv = 3300; f.latch_delay_ms = 300; f.recover_after_ms = 3300; f.caps_after_ms = 2500;
    ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    f.tick(r, 200000);
    unsigned no_caps = 0;
    for (const auto& s : r.steps()) no_caps += s.detail == 128 + unsigned(pd::Err::NoCaps);
    CHECK_EQ(no_caps, 0u);
}
static void test_every_reason_has_a_name() {
    for (unsigned v = 1; v <= unsigned(ct::Reason::StepResolution); ++v) {   // 0 = None, shown as nothing
        const char* n = ct::name(static_cast<ct::Reason>(v));
        CHECK_EQ(n != nullptr && n[0] != 0, true);
    }
    CHECK_STR(ct::name(ct::Reason::Withdrawn), "withdrawn by source");
    CHECK_STR(ct::name(ct::Reason::WrongVoltage), "wrong voltage on 5V contract");
    CHECK_STR(ct::name(ct::Reason::NeedsLoad), "needs load");
    CHECK_STR(ct::name(ct::Reason::Floored), "floored above target");
    CHECK_STR(ct::name(ct::Reason::StepResolution), "step resolution");
    CHECK_EQ(unsigned(ct::Reason::NeedsLoad), 44u);
    CHECK_EQ(unsigned(ct::Reason::StepResolution), 46u);
}
static unsigned count_reason(const ct::Runner& r, ct::Group g, ct::Reason why) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.group == g && s.verdict == ct::Verdict::Skip && s.reason == why;
    return n;
}
static void test_every_failure_kind_has_a_capture_reason() {
    using R = ct::Reason; using T = k2::transcap::Reason;
    CHECK_EQ(int(ct::capture_reason(R::ShutOff)), int(T::ShutOff));
    CHECK_EQ(int(ct::capture_reason(R::CutRecovered)), int(T::ShutOff));
    CHECK_EQ(int(ct::capture_reason(R::NoReattach)), int(T::Other));   // the C135 3.3 V row: kept nothing before
    CHECK_EQ(int(ct::capture_reason(R::WrongVoltage)), int(T::Other));   // the 5 V contract held at the wrong voltage: the PS_RDY is the evidence
    CHECK_EQ(int(ct::capture_reason(R::NeedsLoad)), int(T::None));       // a skip, not a failure: no capture
    CHECK_EQ(int(ct::capture_reason(R::Floored)), int(T::Voltage));      // the low edge held above its target
    CHECK_EQ(int(ct::capture_reason(R::StepResolution)), int(T::Voltage));   // a +20 mV step not followed
    CHECK_EQ(int(ct::capture_reason(R::Timeout)), int(T::Timeout));
    CHECK_EQ(int(ct::capture_reason(R::HardReset)), int(T::HardReset));
    CHECK_EQ(int(ct::capture_reason(R::Request)), int(T::NoPsRdy));
    CHECK_EQ(int(ct::capture_reason(R::Lost)), int(T::Detach));
    CHECK_EQ(int(ct::capture_reason(R::Voltage)), int(T::Voltage));
    CHECK_EQ(int(ct::capture_reason(R::Cancelled)), int(T::None));     // not a failure of the charger
    CHECK_EQ(int(ct::capture_reason(R::ClassAOnly)), int(T::None));    // a Class A charger declining 20 V is a skip
    CHECK_EQ(int(ct::capture_reason(R::NotUnlocked)), int(T::None));   // a 6 A row the source never unlocked is a skip
    CHECK_STR(ct::name(R::NotUnlocked), "not unlocked");
    CHECK_EQ(int(R::NotUnlocked), 38);                                 // append-only: the wire and the card store the number
}

static ct::Options with_units(uint32_t selected, std::initializer_list<ct::Unit> l) {
    ct::Options o{.selected = selected};
    for (const ct::Unit u : l) o.units.add(u);
    return o;
}
// ---- Running grid order: the rows list the algorithms in the order the plan executes them ------
// A grid row's identity: a protocol row is its algorithm, a PPS / AVS row its algorithm and PDO slot (one row per APDO),
// the Xiaomi row 1000 (a hunt step belongs to no protocol row).
static int row_key(A a, bool hunt, unsigned mv, unsigned pos = 0) {
    (void)mv;
    if (hunt) return 1000;   // the Xiaomi unit is one grid row (the chain row and its modes)
    if (ct::kPpsAlgorithms & ct::bit(a)) return 100000 + int(a) * 32 + int(pos);
    return int(a);
}
static int step_key(const ct::Step& s) { return row_key(s.algorithm, s.hunt, s.mv, s.pos); }
static bool is_revision_step(const ct::Step& s) { return !s.hunt && s.algorithm >= A::Pd30Revision && s.algorithm <= A::Pd32Revision; }
static void push_first(std::vector<int>& out, int k) { if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k); }
// The rows of the plan in execution order: the step list is walked front to back by index, so first appearance = order of execution
// (revisions are no grid rows).
static std::vector<int> executed_keys(const ct::Runner& r) {
    std::vector<int> out;
    for (const auto& s : r.steps()) if (!is_revision_step(s)) push_first(out, step_key(s));
    return out;
}
// The rows of the Running verdict grid, top to bottom (the way ChargerTestPage::build_running_grid builds it).
static std::vector<int> grid_keys(const ct::Runner& r) {
    namespace rl = k2::result_layout;
    static rl::Layout l;
    rl::OemNotes oem;
    oem.headers = false; oem.fold = false;
    rl::build(l, r.steps(), oem);
    std::vector<int> out;
    for (size_t i = 0; i < l.row_count; ++i) {
        const auto& row = l.rows[i];
        if (row.probe) out.push_back(row_key(A::Count, true, row.mv));
        else if (row.pd) {   // the PD block: its lead algorithm's key, then one key per range chip in the block's order
            out.push_back(row_key(row.algorithm, false, 0, row.pos));
            for (size_t k = row.first; k < size_t(row.first) + row.count; ++k) {
                const auto& t = l.tokens[k];
                if (t.kind) out.push_back(row_key(k2::result_layout::kind_algorithm(t.kind), false, 0, t.mv));
            }
        } else if (row.algorithm != A::Count) out.push_back(row_key(row.algorithm, false, 0, row.pos));
    }
    return out;
}
// A row with nothing to show (an EPR step the cable held back) has no grid row, so the grid is the executed order minus such rows:
// every grid row is in `run`, in the same relative order, none twice.
static bool grid_follows(const std::vector<int>& grid, const std::vector<int>& run) {
    size_t at = 0;
    for (const int a : grid) {
        while (at < run.size() && run[at] != a) ++at;
        if (at == run.size()) return false;
        ++at;
    }
    return true;
}
// The PD block lists every fixed level in one row: the run's fixed-algorithm keys past the first have no grid row of their own.
static size_t folded_fixed(const std::vector<int>& run) {
    size_t n = 0;
    for (const int k : run) n += k >= 0 && k < int(A::Count) && (ct::kPdFixedAlgorithms & ct::bit(A(k)));
    return n ? n - 1 : 0;
}
static long key_at(const std::vector<int>& v, int k) { return std::find(v.begin(), v.end(), k) - v.begin(); }
// User report 2026-11-09: the grid listed QC2, QC3, QC3+, QC2B, QC3B, UFCS while the run went QC2, QC2B, QC3, QC3B, QC3+, UFCS
// (hardware journal, steps 23-48): the grid kept its own copy of the order, with the Class B rows after the Class A ones.
static void test_running_grid_lists_the_algorithms_in_the_order_the_plan_runs_them() {
    Fake f; f.caps = cuktech_caps(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::Options{}, f.in, true), ct::Reason::None);
    const auto run = executed_keys(r), grid = grid_keys(r);
    CHECK_EQ(run.size() > 12, true);
    CHECK_EQ(grid_follows(grid, run), true);
    CHECK_EQ(grid.size() + 3 + folded_fixed(run) > run.size(), true);   // at most a few rows with nothing to show (a cable-limited EPR) are left out
    // the hardware order of the Class B rows, spelled out
    const auto at = [&](A a) { return key_at(run, int(a)); };
    CHECK_EQ(at(A::Qc2) + 1 == at(A::Qc2ClassB) && at(A::Qc2ClassB) < at(A::Qc3), true);
    CHECK_EQ(at(A::Qc3) + 1 == at(A::Qc3ClassB) && at(A::Qc3ClassB) < at(A::Qc3Plus), true);
}
// The user's unit order (remote `charger-units`, ct_start.py --units) is the order of the grid too.
static void test_running_grid_follows_the_users_unit_order() {
    for (const auto& order : {std::initializer_list<ct::Unit>{ct::Unit::Ufcs, ct::Unit::Qc3, ct::Unit::Pd, ct::Unit::Fcp, ct::Unit::Qc2},
                              std::initializer_list<ct::Unit>{ct::Unit::Pd, ct::Unit::Vooc, ct::Unit::Afc, ct::Unit::Qc2, ct::Unit::PdLow},
                              std::initializer_list<ct::Unit>{ct::Unit::Qc2, ct::Unit::Pd, ct::Unit::Qc3}}) {
        Fake f; f.caps = cuktech_caps(); ct::Runner r(f);
        ct::Options o = with_units(ct::kDefaultAlgorithms, order);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const auto run = executed_keys(r), grid = grid_keys(r);
        CHECK_EQ(run.size() > 5, true);
        CHECK_EQ(grid_follows(grid, run), true);
        CHECK_EQ(grid.size() + 3 + folded_fixed(run) > run.size(), true);
    }
}
// The Xiaomi unit is one grid row, at the place the planner runs it: its chain row closes the Pd unit, so the row stands after
// the PD rows (the PPS rows included) and before the next unit, in plan order; the grid holds no other order than the step list's.
static void test_running_grid_places_the_xiaomi_row_where_the_plan_runs_it() {
    Fake f; f.caps = cuktech_caps(); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::Options{}, f.in, true), ct::Reason::None);
    const auto run = executed_keys(r), grid = grid_keys(r);
    const int mi = row_key(A::Count, true, 0);
    const int pps6 = row_key(A::Pps, false, 0, 6), pps7 = row_key(A::Pps, false, 0, 7);   // 3.3-11V, then 5-20V
    CHECK_EQ(key_at(run, mi) < long(run.size()), true);
    CHECK_EQ(key_at(grid, mi) < long(grid.size()), true);
    CHECK_EQ(key_at(grid, pps6) < key_at(grid, pps7) && key_at(grid, pps7) < key_at(grid, mi), true);
    // the Xiaomi row comes before the legacy units
    CHECK_EQ(key_at(grid, mi) < key_at(grid, int(A::Qc2)), true);
    // the same positions in the step list itself
    CHECK_EQ(key_at(run, pps7) < key_at(run, mi) && key_at(run, mi) < key_at(run, int(A::Qc2)), true);
    // the grid has no "Turbo" block ahead of PD: the first row is whatever the plan starts with
    CHECK_EQ(grid.front(), run.front());
    // a custom unit order moves the Xiaomi row with its unit (the legacy unit first, PD last)
    Fake g; g.caps = cuktech_caps(); ct::Runner q(g);
    ct::Options o = with_units(ct::kDefaultAlgorithms, {ct::Unit::Qc2, ct::Unit::Pd});
    CHECK_EQ(q.start(g.caps, o, g.in, true), ct::Reason::None);
    const auto run2 = executed_keys(q), grid2 = grid_keys(q);
    CHECK_EQ(grid_follows(grid2, run2), true);
    CHECK_EQ(key_at(grid2, int(A::Qc2)) < key_at(grid2, mi), true);
    CHECK_EQ(key_at(grid2, mi) < long(grid2.size()), true);
}
// The independent oracle: drive the run and record which step is in flight. The index never goes backwards, so the order in which
// the rows were first worked on is the plan's order, and the grid built from the finished plan lists the rows in that order.
static void test_running_grid_matches_the_order_the_run_worked_through() {
    Fake f; f.caps = cuktech_caps(6000); ct::Runner r(f); f.rn = &r;
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 1);   // Chain 2 runs the QC3+ rows ahead of the QC3B rows (test_qc3plus_rides_the_qc3_session)
    CHECK_EQ(r.start(f.caps, ct::Options{}, f.in, true), ct::Reason::None);
    std::vector<int> worked;
    size_t last = 0; bool backwards = false;
    for (unsigned n = 0; n < 6000 && r.state() != ct::State::Done; ++n) {
        f.tick(r, 100);
        const auto st = r.state();
        if (st != ct::State::Requesting && st != ct::State::Holding) continue;
        const size_t i = r.index();
        if (i < r.steps().size()) {
            backwards |= i < last; last = std::max(last, i);
            if (!is_revision_step(r.steps()[i])) push_first(worked, step_key(r.steps()[i]));
        }
    }
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(backwards, false);
    CHECK_EQ(worked.size() > 8, true);
    CHECK_EQ(grid_follows(worked, grid_keys(r)), true);   // every row the run worked on is a grid row, in the grid's order
    ct::legacy_tune_reset();
}
// A plan that grows at run time (the source's list arrives late, a re-announced list): the grid is read from the plan as it stands,
// so it still lists the rows in the order of the step list, probes included.
static void test_running_grid_follows_a_plan_that_is_rebuilt_during_the_run() {
    Fake f; f.caps = cuktech_caps(); f.caps.num_pdos = 6;   // the first list has no 5-20 V APDO: its row comes with the list
    f.grown = cuktech_caps(6000); f.grow_after_ms = 400; f.contract_delay_ms = 100;
    ct::Runner r(f); f.rn = &r;
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    const int mi = row_key(A::Count, true, 0);
    const auto before_run = executed_keys(r), before_grid = grid_keys(r);
    CHECK_EQ(key_at(before_grid, mi) < long(before_grid.size()), true);
    CHECK_EQ(key_at(before_grid, row_key(A::Pps, false, 0, 6)) < key_at(before_grid, mi), true);   // the Xiaomi row closes the PD rows
    CHECK_EQ(key_at(before_grid, row_key(A::Pps, false, 0, 7)) < long(before_grid.size()), false);
    CHECK_EQ(grid_follows(before_grid, before_run), true);
    for (unsigned n = 0; n < 6000 && r.state() != ct::State::Done; ++n) {
        f.tick(r, 100);
        CHECK_EQ(grid_follows(grid_keys(r), executed_keys(r)), true);
    }
    CHECK_EQ(r.state(), ct::State::Done);
    const auto grid = grid_keys(r);
    CHECK_EQ(key_at(grid, mi) < long(grid.size()), true);      // the rebuilt plan kept it, after the 5-20 V APDO's row it brought
    CHECK_EQ(key_at(grid, row_key(A::Pps, false, 0, 7)) < key_at(grid, mi), true);
    CHECK_EQ(grid_follows(grid, executed_keys(r)), true);
}

// ---- unit lifecycle (docs/features/CHARGER_TEST_FLOW.md) -----------------------------------------------
static std::string seq_of(const Fake& f) { return std::string(f.seq.begin(), f.seq.end()); }
static unsigned count_unit_verdict(const ct::Runner& r, ct::Unit u, ct::Verdict v, ct::Reason why = ct::Reason::None, bool any = true) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += ct::unit_of(s) == u && s.verdict == v && (any || s.reason == why);
    return n;
}
// pattern usb-a-cuts-on-low-dpdm (CUKTECH 120W USB-A port, 2026-11-07): the port sagged VBUS to ~2 V while D+/D- were held low; the last
// row of the Fcp unit failed as Lost and Releasing waited for 5 V. The returning Rp (a new attach session, 80 ms later on hardware) arrives
// after that wait ended, in the Baseline of the next legacy unit: the tail of the same sag, not a new lost source.
static const ct::Options kFcpVooc{.selected = ct::bit(A::Fcp) | ct::bit(A::Vooc)};
static int fcp_rows(const ct::Runner& r) {
    int n = 0;
    for (const auto& s : r.steps()) n += ct::unit_of(s) == ct::Unit::Fcp;
    return n;
}
static void test_usb_a_sag_tail_session_is_not_source_lost() {
    for (const unsigned delay : {100u, 200u, 300u, 700u, 1500u}) {
        Fake f; f.caps = {}; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
        f.drop_at = fcp_rows(r); f.late_session_ms = delay;   // the sag hits the last Fcp row
        f.tick(r, 120000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(r.reason() == ct::Reason::Lost, false);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Fail, ct::Reason::Lost, false), 1u);   // the row that met the sag
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Pass) > 0, true);                      // the next unit still ran
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Skip, ct::Reason::Lost, false), 0u);
    }
}
// Same sag, but VBUS is back only part of the way (1-4.2 V) when the session shows up inside the window: wait for it, do not fail.
static void test_usb_a_sag_tail_waits_for_vbus_to_climb() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
    f.drop_at = fcp_rows(r); f.late_session_ms = 1000000;   // no tail session of its own: the test injects it
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= f.drop_at && f.low_until == 0 && r.state() == ct::State::Baseline; }, 120000), true);
    f.in.vbus_mv = 3000; ++f.in.session;   // Rp back, VBUS still climbing
    f.tick(r, 1500);
    CHECK_EQ(r.state() == ct::State::Stopped, false);
    f.in.vbus_mv = 5000;
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.reason() == ct::Reason::Lost, false);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Pass) > 0, true);
}
// A real loss stays a loss: VBUS under 1 V when the new session shows up, or VBUS still low once the window has passed.
static void test_usb_a_sag_tail_with_dead_or_low_vbus_is_still_lost() {
    for (const int mv : {0, 3000}) {
        Fake f; f.caps = {}; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
        f.drop_at = fcp_rows(r); f.late_session_ms = 1000000;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= f.drop_at && f.low_until == 0 && r.state() == ct::State::Baseline; }, 120000), true);
        f.in.vbus_mv = mv; ++f.in.session;
        f.tick(r, ct::kSagAdoptMs + 1000);
        CHECK_EQ(r.state() == ct::State::Releasing || r.state() == ct::State::Stopped, true);   // the run is ending, not running on
        CHECK_EQ(r.reason(), ct::Reason::Lost);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Pass), 0u);
    }
}
// pattern usb-a-cuts-on-low-dpdm, the mild form (JT-P18 USB-A): the row's own reset sags VBUS and drops the cable's Rp, the row
// still passes (the session change is adopted in the row), and the next reset's tail session lands in the following Baseline.
static void test_usb_a_midrow_session_opens_the_adopt_window() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
    f.glitch_at = fcp_rows(r);   // the last Fcp row: a new session with VBUS still at the row's level (adopted, the row passes)
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= fcp_rows(r) && r.state() == ct::State::Baseline; }, 120000), true);
    ++f.in.session;              // the release's own sag: Rp back a moment later
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.reason() == ct::Reason::Lost, false);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Fail), 0u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Pass) > 0, true);
}
// The same port's sag can dip the fast VBUS reading under 1 V for an instant (JT-P18: 0.65 V): inside the window that waits too.
static void test_usb_a_sag_dip_under_1v_inside_the_window_waits() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
    f.glitch_at = fcp_rows(r);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= fcp_rows(r) && r.state() == ct::State::Baseline; }, 120000), true);
    f.in.vbus_mv = 3800; f.tick(r, 600);   // the sag starts with the session unchanged (JT-P18: "5V release failed" here)
    CHECK_EQ(r.state() == ct::State::Unsafe || r.state() == ct::State::Stopped, false);
    f.in.vbus_mv = 600; f.tick(r, 30);   // the dip
    CHECK_EQ(r.state() == ct::State::Stopped, false);
    f.in.vbus_mv = 5000; ++f.in.session;
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Pass) > 0, true);
}
// ---- pattern usb-a-no-load-auto-off (docs/features/CHARGER_TEST_FLOW.md "A port that cuts"): retry within a window --------------------------------
// The CUKTECH 120W USB-A port cuts its 5 V output for ~1 s every 7.0 s at no load and never above 5 V. A row that fails because a cut
// landed in it is asked once more after the comeback; a second cut in the retry reads "port cuts without load" (a skip); a loss that
// does not come back inside the window, or a protocol that is silent after a clean comeback, stays a failure.
static unsigned qc2_rows(const ct::Runner& r) { unsigned n = 0; for (const auto& s : r.steps()) n += s.group == ct::Group::Qc2; return n; }
static void test_cut_in_the_row_then_a_clean_retry_passes() {
    Fake f; f.caps = {}; f.cut_on_requests = {1}; ct::Runner r(f);   // the cut lands in the first 5 V row
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 90000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.cuts_seen, 1);
    CHECK_EQ(count_verdict(r, ct::Group::Qc2, ct::Verdict::Pass), qc2_rows(r));   // the cut row passed on its retry: no verdict of the cut stays
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
    CHECK_EQ(r.evidence().cut_retries, 1);
    CHECK_EQ(f.fc_requests >= 4, true);   // 5 V (cut) + 5 V again + 9 V + 12 V
}
// Regression guard (CUKTECH USB-A, Medium run 2026-11-15): after a first SCP row was lost to a cut and passed on its retry, the 4.5 V
// and 5 V 4.5 A rows read "not advertised". Not a loss of evidence: the retry's session reads the same limit block (3.3..10 V,
// 2.5 A on that port), the rows follow it exactly as after an unretried pass, and the older run only looked different because its
// first SCP row failed (nothing was ever replanned). A retried first row must plan the rest of the unit as an unretried one does.
static std::vector<PlanRow> all_rows(const ct::Runner& r) {
    std::vector<PlanRow> out;
    for (const auto& s : r.steps()) out.push_back({s.mv, s.ma, s.verdict, s.reason});
    return out;
}
static void expect_same_plan(const std::vector<PlanRow>& a, const std::vector<PlanRow>& b) {
    CHECK_EQ(a.size(), b.size());
    for (size_t i = 0; i < a.size() && i < b.size(); ++i) {
        CHECK_EQ(a[i].mv, b[i].mv); CHECK_EQ(a[i].ma, b[i].ma);
        CHECK_EQ(int(a[i].v), int(b[i].v)); CHECK_EQ(int(a[i].r), int(b[i].r));
    }
}
static void test_a_retried_first_scp_row_replans_like_an_unretried_one() {
    // the limit block of the CUKTECH USB-A port (regs 0x90..0x97 = 99 99 B7 CA 5E 99 14 32): 5.5..10 V, 0.3..2.5 A
    const auto caps = scp_caps_of(5500, 10000, 300, 2500);
    Fake clean; clean.caps = {}; clean.serve_caps = &caps;
    ct::Runner rc(clean); run_unit(clean, rc, A::Scp);
    for (const int from : {2, 1}) {   // 2: the cut ends the first attempt before the limits are read; 1: after they were
    Fake cut; cut.caps = {}; cut.serve_caps = &caps; cut.serve_caps_from = from; cut.cut_on_requests = {1};
    ct::Runner rr(cut); run_unit(cut, rr, A::Scp);
    CHECK_EQ(cut.cuts_seen, 1);
    CHECK_EQ(rr.evidence().cut_retries, 1);
    CHECK_EQ(rr.evidence().scp_ma, 2500);
    CHECK_EQ(rr.evidence().scp_ma, rc.evidence().scp_ma);
    expect_same_plan(all_rows(rc), all_rows(rr));
    const auto rows = rows_of(rr, A::Scp);
    CHECK_EQ(rows.size(), 4u);   // the top level is the 10 V row itself
    CHECK_EQ(int(rows[0].v), int(ct::Verdict::Pass));
    CHECK_EQ(int(rows[1].v), int(ct::Verdict::Pass));
    // the 4.5 V and 5 V 4.5 A rows run, asked at no more than the 2.5 A the port reports (the reported 5.5 V minimum is no gate: the port takes 5 V)
    CHECK_EQ(rows[2].mv, 4500); CHECK_EQ(rows[2].ma, 2500); CHECK_EQ(int(rows[2].v), int(ct::Verdict::Pass));
    CHECK_EQ(rows[3].mv, 5000); CHECK_EQ(rows[3].ma, 2500); CHECK_EQ(int(rows[3].v), int(ct::Verdict::Pass));
    for (int ma : cut.fc_mas) CHECK_EQ(ma <= 2500, true);
    }
}
static void test_a_retried_first_scp_row_keeps_the_rows_a_wide_list_offers() {
    const auto caps = scp_caps_of(3300, 20000, 1000, 6000);   // a 20 V 6 A adapter: every row is offered, so every row must run after the retry
    Fake clean; clean.caps = {}; clean.serve_caps = &caps;
    ct::Runner rc(clean); run_unit(clean, rc, A::Scp);
    Fake cut; cut.caps = {}; cut.serve_caps = &caps; cut.serve_caps_from = 2; cut.cut_on_requests = {1};
    ct::Runner rr(cut); run_unit(cut, rr, A::Scp);
    CHECK_EQ(cut.cuts_seen, 1);
    CHECK_EQ(rr.evidence().cut_retries, 1);
    expect_same_plan(all_rows(rc), all_rows(rr));
    const auto rows = rows_of(rr, A::Scp);
    CHECK_EQ(rows.size(), 7u);
    for (const auto& s : rows) CHECK_EQ(int(s.v), int(ct::Verdict::Pass));   // 5 V, 10 V, 20 V, 10 V 4.5 A, 11 V 4.05 A, 4.5 V 5 A, 5 V 4.5 A all ran
}
// What reaches the run through finish_row only once (the family's shared result, the ident, the ceiling stage) comes from the retry's
// session, never from the held first attempt: a family whose first row was cut and retried ends exactly like one that was not.
static void test_a_retried_first_vooc_family_row_ends_like_an_unretried_one() {
    for (const bool cut_it : {false, true}) {
        Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
        if (cut_it) f.cut_on_requests = {1};
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65), .svooc_cap = sc::Mode::On, .level = ct::Level::Deep}, f.in, true), ct::Reason::None);
        const int want = cut_it ? 2 : 1;   // the request whose session hears the ident
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= want; }, 60000), true);
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::Detected; f.in.fc_tries = 1; f.in.fc_ident = 0x68; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 180000), true);
        CHECK_EQ(f.cuts_seen, cut_it ? 1 : 0);
        CHECK_EQ(r.evidence().cut_retries, cut_it ? 1 : 0);
        CHECK_EQ(int(r.evidence().vooc_ident), 0x68);
        CHECK_EQ(f.ceil_starts, 1);   // the ceiling stage follows the detected family once
        CHECK_EQ(int(r.evidence().svooc_end), int(sc::End::Judged));
        unsigned n = 0;
        for (const auto& s : r.steps()) { ++n; CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(int(s.detail), int(fc::Fail::Detected)); }   // the shared result reaches every family row
        CHECK_EQ(n >= 3u, true);
    }
}
static void test_a_retried_first_ufcs_row_replans_like_an_unretried_one() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 5500, 1000, 2000), ufcs_mode(2, 5500, 11000, 1000, 3000)});
    Fake clean; clean.caps = {}; clean.serve_caps = &caps;
    ct::Runner rc(clean); run_unit(clean, rc, A::Ufcs);
    Fake cut; cut.caps = {}; cut.serve_caps = &caps; cut.serve_caps_from = 2; cut.cut_on_requests = {1};
    ct::Runner rr(cut); run_unit(cut, rr, A::Ufcs);
    CHECK_EQ(cut.cuts_seen, 1);
    CHECK_EQ(rr.evidence().cut_retries, 1);
    expect_same_plan(all_rows(rc), all_rows(rr));
}
// The restart a charger's port makes at the end of an FCP / SCP session that set a level (kAccpRestartMs) does not lengthen the rows after it.
// A later fall, a second one, or one after a session that only shook hands at 5 V is a port that cuts by itself: the whole hold.
static void test_an_exit_restart_keeps_the_short_legacy_hold() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 3000)});
    enum Case { Own, Late, Twice, HandshakeOnly };
    for (const Case c : {Own, Late, Twice, HandshakeOnly}) {
        Fake f; f.caps = {}; f.step_ms = 20; f.restart_dark_ms = 900; f.serve_caps = &caps; ct::Runner r(f);
        auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Ufcs), {ct::Unit::Fcp, ct::Unit::Ufcs});
        if (c == HandshakeOnly) o.level = ct::Level::Light;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pending) == 0 && f.fc_releases > 0 &&
                                               f.protocols.back() == fc::Proto::Fcp; }, 120000), true);
        f.restart_at = f.fc_released_at + (c == Late ? ct::kAccpRestartMs + 100 : 800);
        if (c == Twice) {
            CHECK_EQ(run_until(f, r, [&] { return !f.restart_at; }, 5000), true);
            f.restart_at = f.in.now + 100;
        }
        size_t row = 0;
        while (r.steps()[row].group != ct::Group::Ufcs) ++row;
        uint32_t t0 = 0;
        for (unsigned n = 0; n < 60000 && r.steps()[row].verdict != ct::Verdict::Pass; n += 20) {
            if (r.steps()[row].verdict != ct::Verdict::Running) t0 = 0; else if (!t0) t0 = f.in.now;
            f.tick(r, 20);
        }
        CHECK_EQ(int(r.steps()[row].verdict), int(ct::Verdict::Pass));
        CHECK_EQ(int(r.steps()[row].mv), 5000);
        CHECK_EQ(f.port_back_at != 0, true);
        if (c == Own) CHECK_EQ(f.in.now - t0 <= ct::kLegacyHold5vMs + 80, true); else CHECK_EQ(f.in.now - t0 >= ct::kLegacyHoldMs, true);
    }
}
// pattern output-reset-after-huawei-release (UGREEN X865, 2026-12-10 soak test 30): in a PD-silent Legacy attach the source
// cuts its output for ~1 s (VBUS 0.18 V) after an FCP/SCP session, restarts and announces its list again. Its D+/D- block comes back later
// than VBUS: the cut retry that went ~0.2 s after the comeback found D+ high and got no handshake, and the UFCS rows were skipped. A
// retry (or the next row) after such a restart waits like a fresh PD-silent attach (SteadyMs + FirstWaitMs from the comeback) and passes.
// at_release: the restart follows the FCP unit's release, before the UFCS start; else it lands in the first UFCS handshake (test 30).
static void test_ufcs_after_a_port_restart_waits_like_a_fresh_attach() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 3000)});
    for (const bool at_release : {false, true}) {
        Fake f; f.caps = {}; f.serve_caps = &caps; f.port_boot_ms = 1200;
        f.cut_dark_mv = 100; f.cut_len_ms = 1000; f.cut_chatter_ms = 6000; f.restart_chatter_ms = 6000;
        ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Ufcs), {ct::Unit::Fcp, ct::Unit::Ufcs});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        if (at_release) {   // the FCP unit's last release: the source's output goes ~30 ms later
            CHECK_EQ(run_until(f, r, [&] { return count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pending) == 0 && f.fc_releases > 0 &&
                                                   f.protocols.back() == fc::Proto::Fcp; }, 120000), true);
            f.restart_at = f.in.now + 30;
        } else {            // the first UFCS request: the output goes 50 ms into its handshake
            CHECK_EQ(run_until(f, r, [&] { return !f.protocols.empty() && f.protocols.back() == fc::Proto::Ufcs; }, 120000), true);
            f.cut_start_at = f.in.now + 50;
        }
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
        CHECK_EQ(f.port_back_at != 0, true);
        CHECK_EQ(f.boot_refused, 0);   // nothing was asked before the restarted port could answer
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Skip), 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Fail), 0u);
        CHECK_EQ(int(r.evidence().cut_retries), at_release ? 0 : 1);
        uint32_t first_after = 0;   // the first fc request after the comeback waited a fresh attach's settle
        for (const uint32_t t : f.fc_times) if (t > f.port_back_at) { first_after = t; break; }
        CHECK_EQ(first_after >= f.port_back_at + ct::kLegacySteadyMs + ct::kLegacyFirstWaitMs, true);
        CHECK_EQ(first_after < f.port_back_at + ct::kLegacySteadyMs + ct::kLegacyFirstWaitMs + 1000, true);
    }
}
// The soak's UFCS start (test 30) on a charger that stays silent after its comeback: the retry gets no handshake, and the row and the
// unit's other rows say what happened, "VBUS lost, no handshake", not "request failed" or a plain "no reply".
static void test_a_silent_ufcs_retry_after_a_cut_names_the_cut() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 3000)});
    Fake f; f.caps = {}; f.serve_caps = &caps; f.cut_dark_mv = 100; f.cut_len_ms = 1000; f.no_handshake_after_cut = true;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return !f.protocols.empty() && f.protocols.back() == fc::Proto::Ufcs; }, 120000), true);
    f.cut_start_at = f.in.now + 50;   // the output goes 50 ms into the handshake
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    CHECK_EQ(f.cuts_seen, 1);
    CHECK_EQ(int(r.evidence().cut_retries), 1);   // one retry, from a steady 5 V
    const unsigned rows = count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Skip);
    CHECK_EQ(rows > 1, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Skip, ct::Reason::CutNoReply, false), rows);   // every row: the one cause
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Pass) + count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Fail), 0u);
    for (const auto& s : r.steps())
        if (ct::unit_of(s) == ct::Unit::Ufcs) {
            CHECK_EQ(s.detail, uint8_t(fc::Fail::NoHandshake));
            CHECK_EQ(result_layout::is_no_answer(s), false);
        }
    CHECK_STR(ct::name(ct::Reason::CutNoReply), "VBUS lost, no handshake");
}
// A row lost to a cut is asked again up to kCutRetries times, each from a clean comeback; it passes on whichever retry the port lets through.
static void test_several_cuts_in_a_row_then_a_clean_retry_passes() {
    static_assert(ct::kCutRetries == 3);
    for (const unsigned cuts : {2u, 3u}) {   // the first attempt and the first retry (2), or the first two retries too (3), meet a cut
        Fake f; f.caps = {}; f.cut_delay_ms = 0;
        for (unsigned n = 1; n <= cuts; ++n) f.cut_on_requests.push_back(int(n));
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
        f.tick(r, 120000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.cuts_seen, int(cuts));
        CHECK_EQ(count_verdict(r, ct::Group::Qc2, ct::Verdict::Pass), qc2_rows(r));   // the cut row passed on its last retry: nothing of the cuts stays
        CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
        CHECK_EQ(count_verdict_any(r, ct::Verdict::Skip), 0u);
        CHECK_EQ(unsigned(r.evidence().cut_retries), cuts);
    }
}
// Only when the last of the retries is cut too does the row read "port cuts without load" (a skip, no failure, no chain skip).
static void test_every_retry_cut_is_a_skip_not_a_fail() {
    Fake f; f.caps = {}; f.cut_on_requests = {1, 2, 3, 4}; f.cut_delay_ms = 0; ct::Runner r(f);   // the attempt and all 3 retries meet a cut
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 160000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.cuts_seen, 4);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Skip);
    CHECK_EQ(r.steps()[0].reason, ct::Reason::PortCuts);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
    CHECK_EQ(count_verdict(r, ct::Group::Qc2, ct::Verdict::Pass), qc2_rows(r) - 1);   // the levels after it still ran: no chain skip
    CHECK_EQ(unsigned(r.evidence().cut_retries), unsigned(ct::kCutRetries));   // three retries, never a fourth
    CHECK_STR(ct::name(ct::Reason::PortCuts), "port cuts without load");
}
// The retry count belongs to the row: the next row that meets a cut gets its own three.
static void test_the_retries_are_counted_per_row() {
    const uint32_t two = ct::bit(A::Qc2) | ct::bit(A::Qc3);   // each unit's first row is a 5 V row
    size_t qc3_first = 0;   // the request that starts the second unit in a run without cuts
    {   Fake c; c.caps = {}; ct::Runner r(c);
        CHECK_EQ(r.start(c.caps, {.selected = two}, c.in, true), ct::Reason::None);
        c.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (size_t n = 0; n < c.protocols.size(); ++n) if (c.protocols[n] == fc::Proto::Qc3) { qc3_first = n + 1; break; }
        CHECK_EQ(qc3_first > 1, true);
    }
    // the first QC2 row is cut four times (3 retries, then skipped: 4 requests instead of 1), the second unit's first row once
    Fake f; f.caps = {}; f.cut_on_requests = {1, 2, 3, 4, int(qc3_first + 3)}; f.cut_delay_ms = 0; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = two}, f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.cuts_seen, 5);
    CHECK_EQ(r.steps()[0].reason, ct::Reason::PortCuts);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
    CHECK_EQ(unsigned(r.evidence().cut_retries), unsigned(ct::kCutRetries) + 1u);   // the other row retried once, from a fresh count
}
static void test_a_loss_that_does_not_come_back_in_the_window_is_a_fail() {
    for (const uint32_t len : {3000u, 5000u}) {   // an output that is gone for longer than kCutWindowMs is no cut of this port
        Fake f; f.caps = {}; f.cut_on_requests = {1}; f.cut_len_ms = len; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
        f.tick(r, 120000);
        CHECK_EQ(r.state(), ct::State::Done);   // it came back inside kRecoverMs: the run goes on as before
        CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
        CHECK_EQ(r.steps()[0].reason, ct::Reason::Lost);
        CHECK_EQ(r.evidence().cut_retries, 0);
        CHECK_EQ(f.cuts_seen, 1);
    }
}
static void test_a_dip_shorter_than_the_minimum_is_no_cut() {
    Fake f; f.caps = {}; f.cut_on_requests = {1}; f.cut_len_ms = 100; ct::Runner r(f);   // one poll under kCutMv: the instant dip of the fast reading
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 120000);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Fail);
    CHECK_EQ(r.evidence().cut_retries, 0);
}
// (the port is clean and the charger silent: the unit's first step is a skip that names the cut, "VBUS lost, no handshake", never "port cuts")
static void test_a_protocol_failure_after_a_clean_comeback_is_not_a_cut() {
    Fake f; f.caps = {}; f.cut_on_requests = {1}; f.no_handshake_after_cut = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 120000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Skip);          // the retry saw a clean port and a silent charger: a skip, the cut named
    CHECK_EQ(r.steps()[0].reason, ct::Reason::CutNoReply);
    CHECK_EQ(r.steps()[0].detail, uint8_t(fc::Fail::NoHandshake));   // the retry's own word stays as detail
    CHECK_EQ(result_layout::is_no_answer(r.steps()[0]), false);   // not the charger's plain silence
    CHECK_EQ(r.steps()[0].reason == ct::Reason::PortCuts, false);
    CHECK_EQ(r.evidence().cut_retries, 1);
    CHECK_EQ(f.cuts_seen, 1);
    {   // after two cuts and a clean comeback a silent charger fails the same way, with no third retry
        Fake g; g.caps = {}; g.cut_on_requests = {1, 2}; g.cut_delay_ms = 0; g.no_handshake_after_cut = true; ct::Runner q(g);
        CHECK_EQ(q.start(g.caps, kQc2, g.in, true), ct::Reason::None);
        g.tick(q, 120000);
        CHECK_EQ(q.state(), ct::State::Done);
        CHECK_EQ(q.steps()[0].verdict, ct::Verdict::Skip);
        CHECK_EQ(q.steps()[0].reason, ct::Reason::CutNoReply);
        CHECK_EQ(q.evidence().cut_retries, 2);   // both cuts were retried; the third attempt was silent, not cut: the verdict stands at once
    }
}
// An engine that ends "no response" (VIVO, UFCS) or "unsupported" (AFC, FCP, SCP) at the cut would skip the whole family as "never
// answered" (finish() of the row is held, the family loop must not run): the row is asked again and the family keeps its rows.
static void test_a_cut_that_reads_no_response_does_not_skip_the_family() {
    for (const auto why : {fc::Fail::NoResponse, fc::Fail::Unsupported}) {
        const bool vivo = why == fc::Fail::NoResponse;
        Fake f; f.caps = {}; f.cut_on_requests = {1}; f.cut_fail = why; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(vivo ? A::Vivo : A::Scp)}, f.in, true), ct::Reason::None);
        f.tick(r, 120000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(r.evidence().cut_retries, 1);
        CHECK_EQ(f.cuts_seen, 1);
        for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::Request, false);   // no row was skipped by the family rule
    }
}
// The CUKTECH port cuts every 7.04 s and is dark about 1 s. A VOOC-family adapter that never clocks keeps its session open for the engine's
// whole detection (kVoocDetectMaxMs): it has to fit one clean window, from whatever phase the unit starts in, so the family ends exactly as
// on a port that never cuts (the control run: Skip / Request / no answer on every family row) and never
// "port cuts without load". With the old 10.5 s detection no retry could fit and the same port read PortCuts.
// The cuts begin once the first engine session has opened; a cut inside the run's first Baseline is swept by
// test_a_cut_in_the_first_baseline_waits_for_the_comeback.
static void test_a_silent_vooc_family_on_a_7s_cut_port_ends_no_answer() {
    constexpr uint32_t kFamily = ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65);
    Fake clean; clean.caps = {}; clean.silent_session_ms = uint32_t(fc::kVoocDetectMaxMs) + 50u; ct::Runner rc(clean);
    CHECK_EQ(rc.start(clean.caps, {.selected = kFamily}, clean.in, true), ct::Reason::None);
    for (unsigned t = 0; rc.state() != ct::State::Done && t < 240000; t += 100) clean.tick(rc, 100);
    CHECK_EQ(rc.state(), ct::State::Done);
    CHECK_EQ(int(rc.steps()[0].verdict), int(ct::Verdict::Skip));   // the family's own result on a port that does not cut: no answer, not a fail
    CHECK_EQ(int(rc.steps()[0].reason), int(ct::Reason::Request));
    CHECK_EQ(int(rc.steps()[0].detail), int(fc::Fail::NoAnswer));
    unsigned max_retries = 0;
    for (const uint32_t session : {uint32_t(fc::kVoocDetectMaxMs) + 50u, 10550u}) {
        for (uint32_t off = 0; off < 7040; off += 250) {   // where in the port's period the first session opens
            Fake f; f.caps = {}; f.silent_session_ms = session; f.cut_len_ms = 1000; ct::Runner r(f);
            CHECK_EQ(r.start(f.caps, {.selected = kFamily}, f.in, true), ct::Reason::None);
            CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= 1; }, 60000), true);
            f.cut_period_ms = 7040; f.cut_next_at = f.in.now + off;
            for (unsigned t = 0; r.state() != ct::State::Done && t < 240000; t += 100) f.tick(r, 100);
            CHECK_EQ(r.state(), ct::State::Done);
            if (session < 6000) {
                expect_same_plan(all_rows(rc), all_rows(r));   // no row differs from the port that never cuts: no Fail, no PortCuts
                CHECK_EQ(int(r.steps()[0].detail), int(fc::Fail::NoAnswer));
                max_retries = std::max<unsigned>(max_retries, r.evidence().cut_retries);
            } else {
                bool port_cuts = false;
                for (const auto& s : r.steps()) port_cuts |= s.reason == ct::Reason::PortCuts;
                CHECK_EQ(port_cuts, true);   // the old budget cannot fit the window: this is why the detection was shortened
            }
        }
    }
    CHECK_EQ(max_retries <= 1u, true);   // one cut can hit the session, and the retry then starts in the clean part of the period
}
// Baseus Blade H1 bank (2026-12-16): a PD source that Hard Resets every ~1.25 s on the PD-silent attach, VOOC session or not. A VOOC
// session that heard no ident is no answer to it: the family reads "blocked by PD" (a skip), not three "hard reset" fails.
static void test_a_source_hard_reset_in_a_silent_vooc_session_is_blocked_by_pd() {
    constexpr uint32_t kFamily = ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65);
    Fake f; f.caps = {}; f.silent_session_ms = uint32_t(fc::kVoocDetectMaxMs) + 50u; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = kFamily}, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= 1; }, 60000), true);
    f.tick(r, 300);
    ++f.in.pd.source_hard_resets;
    for (unsigned t = 0; r.state() != ct::State::Done && t < 240000; t += 100) f.tick(r, 100);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.fc_requests, 1);   // the family's other units run no session of their own
    for (const auto& s : r.steps()) {
        CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip));
        CHECK_EQ(int(s.reason), int(ct::Reason::BlockedByPd));
    }
}
static void test_a_fall_in_a_raised_row_is_no_cut_casualty() {
    Fake f; f.caps = {}; f.cut_on_requests = {2}; f.cut_raised = true; ct::Runner r(f);   // the 9 V row of QC2 loses its output: that is no 5 V port cut
    CHECK_EQ(r.start(f.caps, kQc2, f.in, true), ct::Reason::None);
    f.tick(r, 120000);
    CHECK_EQ(f.cuts_seen, 1);
    CHECK_EQ(r.evidence().cut_retries, 0);
    CHECK_EQ(r.steps()[1].verdict, ct::Verdict::Fail);
    CHECK_EQ(r.steps()[1].reason, ct::Reason::Lost);
}
// The 5 V steps of the CUKTECH run in their real order, the port cutting every 7.0 s: every casualty is asked again once the
// output is back and passes, nothing reads as a failure, and the run records the period it saw.
static void test_the_7s_cut_sequence_over_the_5v_steps_of_the_cuktech_run() {
    constexpr uint32_t kUnits = ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) |
                            ct::bit(A::Vivo) | ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Afc) | ct::bit(A::Ufcs);   // the units of the run, in factory order
    Fake f; f.caps = {}; f.cut_period_ms = 7000; f.cut_first_ms = f.in.now + 10600; ct::Runner r(f);   // the first cut in the first unit's rows
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 1);   // the recorded run's timeline: SCP opened its own session then
    CHECK_EQ(r.start(f.caps, {.selected = kUnits}, f.in, true), ct::Reason::None);
    for (unsigned t = 0; r.state() != ct::State::Done && t < 300000; t += 100) f.tick(r, 100);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.cuts_seen >= 3, true);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Skip) == 0, true);
    CHECK_EQ(unsigned(r.evidence().cut_retries) >= 1u, true);
    CHECK_EQ(r.evidence().cut_period_ds, 70);   // every gap between two cuts is 7.0 s
    // the export carries the count: timing byte bits 3..7 of the schema-2 page header
    std::array<uint8_t, 58> page{};
    CHECK_EQ(remote::encode_charger_test(page, remote::charger_test_snapshot(r), 0, false, 2), remote::kChargerTestHeader2);
    CHECK_EQ(unsigned(page[40] >> 3 & 7), unsigned(r.evidence().cut_retries));
}
// The whole 10-unit run of the CUKTECH port, with a silent VOOC family (the port's real answer), the first cut swept over the whole
// period (every 200 ms) once the first engine session has opened: whatever unit or row it lands in (a row, the Baseline or the detach
// between two units), the run ends as the same run on a port that never cuts: no Fail, the VOOC family's three no-answer skips, no PortCuts. A cut inside the run's very first Baseline is swept by test_a_cut_in_the_first_baseline_waits_for_the_comeback.
static void test_the_10_unit_run_over_every_cut_phase_ends_as_without_cuts() {
    constexpr uint32_t kUnits = ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) |
                            ct::bit(A::Vivo) | ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Afc) | ct::bit(A::Ufcs);
    Fake clean; clean.caps = {}; clean.silent_session_ms = uint32_t(fc::kVoocDetectMaxMs) + 50u; ct::Runner rc(clean);
    CHECK_EQ(rc.start(clean.caps, {.selected = kUnits}, clean.in, true), ct::Reason::None);
    for (unsigned t = 0; rc.state() != ct::State::Done && t < 400000; t += 100) clean.tick(rc, 100);
    CHECK_EQ(rc.state(), ct::State::Done);
    CHECK_EQ(count_verdict_any(rc, ct::Verdict::Fail), 0u);
    CHECK_EQ(count_verdict_any(rc, ct::Verdict::Skip), 3u);
    // 0: the port drops straight to the dark; 4650 / 3500: the first sample of the fall lands part-way down (the CUKTECH USB-A shape,
    // under and over the cut threshold), which every 5 V gate between the rows, the final release and the rescan has to wait out too
    // Chain 1 is the recorded run's length (two cuts in it); with the joins (Chain 2) the run is shorter and may meet one cut only.
    for (const uint32_t chain : {1u, 2u}) for (const uint16_t fall : {uint16_t(0), uint16_t(4650), uint16_t(3500)}) for (uint32_t off = 0; off < 7040; off += 200) {
        Fake f; f.caps = {}; f.cut_len_ms = 1000; f.cut_fall_mv = fall; f.silent_session_ms = clean.silent_session_ms; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), chain), true);
        CHECK_EQ(r.start(f.caps, {.selected = kUnits}, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= 1; }, 60000), true);
        f.cut_period_ms = 7040; f.cut_next_at = f.in.now + off;
        for (unsigned t = 0; r.state() != ct::State::Done && t < 400000; t += 100) f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Done);
        expect_same_plan(all_rows(rc), all_rows(r));
        CHECK_EQ(f.cuts_seen >= (chain == 1 ? 2 : 1), true);
        ct::legacy_tune_reset();
    }
}
// The run's very first Baseline meets a cut (CUKTECH USB-A, hardware 2026-11-15, fw a19874f0): the check read the fall's first sample
// (4.65 V, under vSafe5V) and ended the run as "5V release failed / UNSAFE: unplug source". A fall that comes back inside
// kCutWindowMs is waited for, never a stop. Swept: the first cut starts every 100 ms of the first 2 s after START, and START itself
// lands in every 100 ms of the dark; every phase ends like the run on a port that never cuts.
static constexpr uint32_t kTenUnits = ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) |
                                      ct::bit(A::Vivo) | ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Afc) | ct::bit(A::Ufcs);
static void test_a_cut_in_the_first_baseline_waits_for_the_comeback() {
    Fake clean; clean.caps = {}; clean.silent_session_ms = uint32_t(fc::kVoocDetectMaxMs) + 50u; ct::Runner rc(clean);
    CHECK_EQ(rc.start(clean.caps, {.selected = kTenUnits}, clean.in, true), ct::Reason::None);
    for (unsigned t = 0; rc.state() != ct::State::Done && t < 400000; t += 100) clean.tick(rc, 100);
    CHECK_EQ(rc.state(), ct::State::Done);
    // 0..2000 ms: the cut falls after START (first sample 4.65 V); 2100..3000: START lands inside the dark (dark_ms into the 1 s cut)
    for (uint32_t phase = 0; phase <= 3000; phase += 100) {
        const bool in_dark = phase > 2000;
        Fake f; f.caps = {}; f.cut_len_ms = 1000; f.cut_fall_mv = 4650; f.silent_session_ms = clean.silent_session_ms; ct::Runner r(f);
        f.cut_period_ms = 7040;
        if (!in_dark) f.cut_next_at = f.in.now + phase;
        else {   // the cut began (phase - 2000) ms before START
            const uint32_t elapsed = phase - 2000;
            f.cut_on = true; f.cut_end_at = f.in.now + 1000 - elapsed; f.in.vbus_mv = f.cut_dark_mv; ++f.in.session;
            f.cut_next_at = f.in.now + 7040 - elapsed;
        }
        CHECK_EQ(r.start(f.caps, {.selected = kTenUnits}, f.in, true), ct::Reason::None);
        for (unsigned t = 0; r.state() != ct::State::Done && r.state() != ct::State::Stopped && r.state() != ct::State::Unsafe &&
                             t < 400000; t += 100) f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Done);
        expect_same_plan(all_rows(rc), all_rows(r));
    }
}
// A real failure keeps the stop: VBUS stuck under vSafe5V past the window, or above it.
static void test_a_baseline_dip_that_does_not_come_back_still_stops() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
    f.in.vbus_mv = 4000;   // a sag that never ends: not a cut
    f.tick(r, 5000);
    CHECK_EQ(r.state() == ct::State::Unsafe || r.state() == ct::State::Stopped, true);
    Fake g; g.caps = {}; ct::Runner q(g);
    CHECK_EQ(q.start(g.caps, kFcpVooc, g.in, true), ct::Reason::None);
    g.in.vbus_mv = 6200;   // above the release level: never waited for
    g.tick(q, 300);
    CHECK_EQ(q.state(), ct::State::Unsafe);
    CHECK_EQ(q.reason(), ct::Reason::Release);
}
// Outside a recovery nothing is adopted: a session change in a Baseline that no legacy row sag preceded is still source lost.
static void test_session_change_in_baseline_without_a_sag_is_still_lost() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kFcpVooc, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= fcp_rows(r) && r.state() == ct::State::Baseline; }, 120000), true);
    ++f.in.session;
    f.tick(r, 3000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(r.reason(), ct::Reason::Lost);
}
// An explicit list runs exactly those units, in that order, each one detached, attached in its own mode, run and detached again.
static void test_custom_unit_list_runs_in_order() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc3, ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(seq_of(f) == "DLhD", true);   // two Legacy units in one PD-silent attach, the exit contract (h), then the run's closing detach: no attach after it
    CHECK_EQ(f.pd_requests, 0);
    CHECK_EQ(f.protocols.front(), fc::Proto::Qc3);   // Qc3 first, as listed
    CHECK_EQ(f.protocols.back(), fc::Proto::Qc2);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(f.in.vbus_mv, f.end_vbus());
}
// A run that ends (Done or Stopped) after a unit detach ends passive: no attach, so no Rd pulse into a charger still draining VBUS
// (Anker A120M 2026-12-20: Rd on 380 ms after the detach, off again 9 ms later, the charger went dark). Rule: never present the Rd
// for less than a CC debounce only to remove it.
// ... and the list START's kept attach read counts from START's contract: the first EPR exit of the run finds it held for 1500 ms. A START
// contract that was younger, and an attach of the run's own, keep the settle.
static void test_the_kept_attach_brings_its_list_time() {
    enum Case { Held, Young, OwnAttach };
    for (const Case c : {Held, Young, OwnAttach}) {
        Fake f = epr_capable_fake(); f.step_ms = 20;
        f.epr_caps = f.info_list;
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.pos = 1; f.in.pd.mv = 5000;
        ct::Runner r(f); f.runner = &r;
        f.in.start_ms = c == Held ? 1200 : c == Young ? 20 : 0;
        CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr)}, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.in.pd.epr_mode; }, 60000), true);
        CHECK_EQ(f.keeps, c == OwnAttach ? 0 : 1);
        CHECK_EQ(run_until(f, r, [&] { return !f.caps.epr; }, 60000), true);
        const uint32_t back = f.in.now; const size_t asked = f.req_times.size();
        CHECK_EQ(run_until(f, r, [&] { return f.req_times.size() > asked; }, 60000), true);
        const uint32_t took = f.req_times[asked] - back;
        CHECK_EQ(c == Held ? took >= 400 && took <= 700 : took >= ct::kListSettleMs, true);
    }
}
// The run's first Pd unit goes on in START's own attach (Input::start_ms) instead of a detach and an attach. A dip, a Hard Reset, a new
// session or another list since, a self-powered K2, a one-wire cable, a D+/D- unit first or the Deep cable check keep the detach.
static void test_the_first_pd_unit_keeps_starts_attach() {
    enum Case { Kept, NoStart, Dip, HardReset, Session, List, OneWire, LegacyFirst, Deep };
    for (const Case c : {Kept, NoStart, Dip, HardReset, Session, List, OneWire, LegacyFirst, Deep}) {
        Fake f; ct::Runner r(f);
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.pos = 1; f.in.pd.mv = 5000;
        f.runner = &r; f.in.start_ms = c == NoStart ? 0 : 900; f.in.one_wire = c == OneWire;
        auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), c == LegacyFirst ? std::initializer_list<ct::Unit>{ct::Unit::Qc2, ct::Unit::Pd}
                                                                                    : std::initializer_list<ct::Unit>{ct::Unit::Pd, ct::Unit::Qc2});
        if (c == Deep) o.level = ct::Level::Deep;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        r.hold(true); f.tick(r, 200);
        if (c == Dip) { f.in.vbus_mv = 4600; f.tick(r, 20); f.in.vbus_mv = 5000; }
        if (c == HardReset) ++f.in.pd.source_hard_resets;
        if (c == Session) ++f.in.session;
        if (c == List) f.caps.pdos[f.caps.num_pdos - 1] = pd::decode_pdo(((20000u / 50) << 10) | 150);
        f.tick(r, 200); r.hold(false);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.keeps, c == Kept ? 1 : 0);
        CHECK_EQ(f.seq.front(), c == Kept ? 'K' : 'D');
        CHECK_EQ(f.reuse_log == (c == Kept ? "k" : "-"), true);   // START's identity answers serve the probe of that attach only
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Fail), 0u);
    }
}
// The dark time of a detach: 100 ms, with the Rd off for 200 ms in all, behind a plain attach; 300 ms when the attach saw a contract above
// 21 V, a Hard Reset, a dip, an FCP or SCP level, or when nobody watched it from its beginning (START's own without Input::start_ms).
static void test_a_plain_detach_needs_100_ms_of_dark() {
    enum Case { Plain, FastDrop, UnknownStart, HeldDip, Epr, HardReset, Dip, ScpLevel, Scp5V };
    for (const Case c : {Plain, FastDrop, UnknownStart, HeldDip, Epr, HardReset, Dip, ScpLevel, Scp5V}) {
        Fake f; f.step_ms = 5; f.dark_ms = c == FastDrop ? 10 : 600; ct::Runner r(f);
        f.in.pd.state = pd::SinkState::Ready; f.in.pd.pos = 1; f.in.pd.mv = 5000; f.in.start_ms = c == UnknownStart ? 0 : 900;
        if (c == Epr) { f.caps.epr = true; f.caps.num_pdos = 8; f.caps.pdos[7] = pd::decode_pdo((560u << 10) | 300); }
        const bool scp = c == ScpLevel || c == Scp5V;
        auto o = scp ? with_units(ct::bit(A::Scp), {ct::Unit::Scp}) : with_units(ct::bit(A::Qc2) | ct::bit(c == Epr ? A::Epr : A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
        if (c == Scp5V) o.level = ct::Level::Light;   // the 5 V row alone
        // Which detach is judged: START's (1), the QC2 unit's (2) or the PD unit's (3).
        const int which = c == UnknownStart || c == HeldDip || c == Plain || c == FastDrop ? 1 : scp ? 2 : 3;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        if (c == HeldDip) { r.hold(true); f.tick(r, 50); f.in.vbus_mv = 4600; f.tick(r, 5); f.in.vbus_mv = 5000; f.tick(r, 50); r.hold(false); }
        uint32_t t0 = 0, took = 0; bool hit = false;
        for (unsigned n = 0; n < 600000 && !took; n += 5) {
            f.tick(r, 5);
            if (!hit && f.detaches == which - 1 && f.attaches_pd && r.state() == ct::State::Baseline) {
                if (c == HardReset) { hit = true; ++f.in.pd.source_hard_resets; }
                if (c == Dip) { hit = true; f.in.vbus_mv = 4600; f.tick(r, 5); f.in.vbus_mv = 5000; }
            }
            if (f.detaches == which && !t0) t0 = f.detach_times.back();
            if (t0 && r.state() != ct::State::Detach) took = f.in.now - t0;
        }
        const uint32_t dark = c == Plain || c == Scp5V ? ct::kDetachPlainDarkMs : ct::kDetachDarkHoldMs;
        const uint32_t want = c == FastDrop ? ct::kDetachOffMinMs : f.dark_ms + dark;
        if (took + 5 < want || took > want + 15) printf("plain detach case %d: %u ms, want %u\n", int(c), unsigned(took), unsigned(want));
        CHECK_EQ(took + 5 >= want && took <= want + 15, true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 600000), true);
        CHECK_EQ(r.state(), ct::State::Done);
    }
}
static void test_a_run_that_ends_detached_presents_no_rd() {
    {   // Done after the last unit's detach: the sequence ends with that detach, the Rd stays off, nothing re-attaches
        Fake f; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(seq_of(f) == "DLhDPD", true);
        CHECK_EQ(f.seq.back(), 'D');
        CHECK_EQ(f.rd_on, false);
        CHECK_EQ(f.attaches_pd, 1); CHECK_EQ(f.attaches_legacy, 1);   // the two units' own attaches only
        CHECK_EQ(f.holds, 1);   // the legacy exit's own, before the Qc2 unit's detach
        f.tick(r, 5000);   // later ticks present nothing either
        CHECK_EQ(seq_of(f) == "DLhDPD", true); CHECK_EQ(f.rd_on, false);
        CHECK_EQ(r.busy(), false);
    }
    {   // Stopped (cancel) while detached: the same
        Fake f; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.detaches > 0 && !f.rd_on; }, 60000), true);
        const std::string before(f.seq.begin(), f.seq.end());
        r.cancel(f.in);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 60000), true);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(std::string(f.seq.begin(), f.seq.end()) == before, true);   // nothing was attached or detached for the stop
        CHECK_EQ(f.rd_on, false);
    }
}
// pattern legacy-exit-pd-contract: the Rd-off that ends a PD-silent attach on a source that listed PD comes from a 5 V contract:
// hold(Pd) first (the PD-silent attach turned PD-active on the same Rd), the detach once the contract stands (Anker A120M latch).
static void test_a_legacy_unit_ends_on_a_5v_contract_before_the_rd_off() {
    for (const bool pd_next : {false, true}) {   // the run's end after the legacy unit, and a Legacy -> Pd unit boundary
        Fake f; f.step_ms = 10; ct::Runner r(f);
        const auto o = pd_next ? with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd}) : with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        uint32_t hold_at = 0;
        for (unsigned n = 0; n < 300000 && f.detaches < 2; n += 10) {   // one poll per step
            f.tick(r, 10);
            if (f.holds == 1 && !hold_at) hold_at = f.in.now;
        }
        CHECK_EQ(f.detaches, 2);
        CHECK_EQ(f.detach_contract.size(), size_t(2));
        CHECK_EQ(f.detach_contract[1], true);   // the Rd-off found the 5 V contract standing
        CHECK_EQ(f.holds, 1); CHECK_EQ(f.holds_pd, 1); CHECK_EQ(f.holds_legacy, 0);
        const uint32_t waited = f.detach_times.back() - hold_at;
        CHECK_EQ(waited + 10 >= f.hold_ms, true);     // the contract needs the source's answer first (the fake's comeback)
        CHECK_EQ(waited < ct::kLegacyExitMs, true);   // and it ended on the contract, not on the bound
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).substr(0, 4).c_str(), "DLhD");
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), pd_next ? "DLhDPD" : "DLhD");
        CHECK_EQ(f.rd_on, false);
    }
}
// No contract inside kLegacyExitMs: the detach follows anyway (the run goes on, the log names why).
static void test_a_legacy_exit_without_a_contract_detaches_at_the_bound() {
    for (const int mode : {0, 1}) {   // 0 the contract never comes, 1 the source never answers the Soft_Reset at all
        Fake f; f.step_ms = 10; ct::Runner r(f);
        if (mode == 0) f.no_contract = true; else f.silent_after_rd = true;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        uint32_t hold_at = 0;
        for (unsigned n = 0; n < 300000 && f.detaches < 2; n += 10) { f.tick(r, 10); if (f.holds == 1 && !hold_at) hold_at = f.in.now; }
        CHECK_EQ(f.detaches, 2);
        const uint32_t waited = f.detach_times.back() - hold_at;
        CHECK_EQ(waited >= ct::kLegacyExitMs, true);
        CHECK_EQ(waited <= ct::kLegacyExitMs + 20, true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), "DLhD");
    }
}
// A Hard Reset (either side's) inside the exit wait moves the bound: the Rd-off waits for the recovery (Anker A120M 2026-12-21: the
// bound fired inside the Hard Reset recovery). hr_at: offsets from the hold at which the source resets; gone: VBUS stays dark after it.
struct ExitRun { uint32_t hold_at = 0, detach_at = 0; bool contract = false; };
static ExitRun legacy_exit_run(Fake& f, ct::Runner& r, const std::vector<uint32_t>& hr_at, bool gone) {
    ExitRun x; size_t next_hr = 0;
    for (unsigned n = 0; n < 300000 && f.detaches < 2; n += 10) {
        f.tick(r, 10);
        if (f.holds == 1 && !x.hold_at) x.hold_at = f.in.now;
        if (x.hold_at && next_hr < hr_at.size() && f.in.now >= x.hold_at + hr_at[next_hr]) {
            ++next_hr; f.source_hard_reset();
            if (gone) { f.dip_until = 0; f.in.vbus_mv = 0; }
        }
    }
    if (f.detaches >= 2) { x.detach_at = f.detach_times.back(); x.contract = f.detach_contract.back(); }
    return x;
}
static void test_a_hard_reset_in_the_legacy_exit_wait_moves_the_bound() {
    const auto units = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    {   // the contract returns at +4.0 s (past the plain 3 s bound): the Rd-off waits for it
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 1500; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, units, f.in, true), ct::Reason::None);
        const ExitRun x = legacy_exit_run(f, r, {2500}, false);
        CHECK_EQ(x.contract, true);
        CHECK_EQ(x.detach_at - x.hold_at >= 4000, true); CHECK_EQ(x.detach_at - x.hold_at <= 4030, true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
        CHECK_EQ(r.state(), ct::State::Done);
    }
    {   // the source resets and never answers again (VBUS stuck low, not dark): kLegacyExitHrMs after the Hard Reset
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 600000; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, units, f.in, true), ct::Reason::None);
        const ExitRun x = legacy_exit_run(f, r, {2500}, false);
        CHECK_EQ(x.contract, false);
        CHECK_EQ(x.detach_at - x.hold_at >= 2500 + ct::kLegacyExitHrMs, true); CHECK_EQ(x.detach_at - x.hold_at <= 2500 + ct::kLegacyExitHrMs + 30, true);
    }
    {   // the source is gone after the reset (VBUS dark): kLegacyExitGoneMs after it, not the full wait
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 600000; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, units, f.in, true), ct::Reason::None);
        const ExitRun x = legacy_exit_run(f, r, {1000}, true);
        CHECK_EQ(x.contract, false);
        CHECK_EQ(x.detach_at - x.hold_at >= 1000 + ct::kLegacyExitGoneMs, true); CHECK_EQ(x.detach_at - x.hold_at <= 1000 + ct::kLegacyExitGoneMs + 30, true);
    }
    {   // a source that keeps resetting: the cap from the hold ends it
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 600000; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, units, f.in, true), ct::Reason::None);
        const ExitRun x = legacy_exit_run(f, r, {1000, 3000, 5000, 7000, 9000, 11000, 13000}, false);
        CHECK_EQ(x.contract, false);
        CHECK_EQ(x.detach_at - x.hold_at >= ct::kLegacyExitCapMs, true); CHECK_EQ(x.detach_at - x.hold_at <= ct::kLegacyExitCapMs + 30, true);
    }
    {   // no Hard Reset: the plain bound as before
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, units, f.in, true), ct::Reason::None);
        const ExitRun x = legacy_exit_run(f, r, {}, false);
        CHECK_EQ(x.detach_at - x.hold_at >= ct::kLegacyExitMs, true); CHECK_EQ(x.detach_at - x.hold_at <= ct::kLegacyExitMs + 30, true);
    }
}
// A source that acknowledges nothing in the exit (Input::deaf) is detached at kLegacyExitDeafMs. A frame, a Hard Reset, VBUS off vSafe5V and
// an attach that set an FCP level each bring the whole wait back; so does an exit where it is only silent. The limit leaves room for the
// answer to the driver's Get_Source_Cap at 400 ms (a frame at 490 ms still counts).
static_assert(ct::kLegacyExitDeafMs >= 500);
static void test_a_deaf_source_ends_the_legacy_exit_early() {
    enum Case { Deaf, Silent, Talks, HardReset, Dip, FcpLevel, NextAttach };
    for (const Case c : {Deaf, Silent, Talks, HardReset, Dip, FcpLevel, NextAttach}) {
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.silent_after_rd = c != HardReset; ct::Runner r(f);
        const bool fcp = c == FcpLevel || c == NextAttach;
        auto o = fcp ? with_units(ct::bit(A::Fcp) | ct::bit(A::Qc2), {ct::Unit::Fcp}) : with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        if (c == NextAttach) o.level = ct::Level::Light;   // the 5 V row alone sets no level
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        uint32_t hold_at = 0;
        for (unsigned n = 0; n < 300000 && f.detaches < 2; n += 10) {
            const uint32_t in_exit = hold_at ? f.in.now - hold_at : 0;
            f.in.deaf = c != Silent && in_exit >= 410 && !(c == Talks && in_exit >= 490);
            if (c == HardReset && in_exit == 450) f.source_hard_reset();
            if (c == Dip && in_exit == 100) f.in.vbus_mv = 4600;   // before the source reads deaf, as a port restart does
            if (c == Dip && in_exit == 120) f.in.vbus_mv = 5000;
            f.tick(r, 10);
            if (f.holds == 1 && !hold_at) hold_at = f.in.now;
        }
        CHECK_EQ(f.detaches, 2);
        const uint32_t waited = f.detach_times.back() - hold_at;
        const uint32_t want = c == Deaf || c == NextAttach ? ct::kLegacyExitDeafMs : ct::kLegacyExitMs;
        if (c == HardReset) CHECK_EQ(waited > ct::kLegacyExitDeafMs + 500, true);
        else { if (waited < want || waited > want + 20) printf("deaf exit case %d: %u ms\n", int(c), unsigned(waited)); CHECK_EQ(waited >= want && waited <= want + 20, true); }
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        if (c == Deaf) CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);   // not a dark charger
    }
}
// A source that never listed PD has nothing to talk to: the run ends as before (no hold, one detach).
// A legacy exit that ends "no contract (hard reset)" is a charger that stopped finishing transitions and goes dark (Anker
// A120M): the run carries it as the handover outcome Dark, the Results warning says what to do. Every other ending of
// the wait is not it, and a charger a later unit still attaches to is not dark.
static void test_a_hard_reset_without_a_contract_in_the_legacy_exit_reads_as_a_dark_charger() {
    const auto one = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    const auto run = [&](Fake& f, ct::Runner& r, const ct::Options& o, const std::vector<uint32_t>& hr_at, bool gone) {
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        legacy_exit_run(f, r, hr_at, gone);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 600000), true);
    };
    {   // the source resets and never gives a contract again
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 600000; ct::Runner r(f);
        run(f, r, one, {2500}, false);
        CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::Dark);
        const char* w = ct::handover_warning(r.handover().outcome);
        CHECK_EQ(w != nullptr, true);
        if (w) { CHECK_STR(w, "Charger dark: unplug 3min"); CHECK_EQ(std::strlen(w) <= 25, true); }   // the Results line's cells
    }
    {   // no Hard Reset: a charger whose PD stays silent (Baseus 140W after FCP) or never gets to Ready is normal
        Fake f; f.step_ms = 10; f.silent_after_rd = true; ct::Runner r(f);
        run(f, r, one, {}, false);
        CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);
        Fake g; g.step_ms = 10; g.no_contract = true; ct::Runner q(g);
        run(g, q, one, {}, false);
        CHECK_EQ(q.handover().outcome, ct::HandoverOutcome::FellBack);
    }
    {   // the contract comes back after the Hard Reset
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 1500; ct::Runner r(f);
        run(f, r, one, {2500}, false);
        CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);
    }
    {   // the next unit still attaches: the charger is not dark
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 7600; ct::Runner r(f);
        run(f, r, with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd}), {2500}, false);
        CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);
    }
}
static void test_a_legacy_exit_on_a_non_pd_source_is_unchanged() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.holds, 0);
    CHECK_STR(std::string(f.seq.begin(), f.seq.end()).c_str(), "DLD");
}
// A cancel while the exit contract is awaited ends the run at once (Stopped, no wait, no detach of the runner's own: the owner drops
// the Rd); a cancel inside the legacy attach, before the exit, hands the PD policy back and leaves the Rd to the owner (no rescan).
static void test_a_cancel_around_the_legacy_exit() {
    {   // during the wait: the contract comes 10 s late, so the wait is still open
        Fake f; f.step_ms = 10; f.contract_delay_ms = 10000; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.holds == 1; }, 300000), true);
        f.tick(r, 200);
        CHECK_EQ(r.state(), ct::State::Attach);
        CHECK_EQ(r.attaching(), false);   // the Rd never left: no attach scan
        const int det = f.detaches;
        r.cancel(f.in); f.tick(r, 100);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(f.detaches, det);
        CHECK_EQ(f.restores, 0); CHECK_EQ(f.rescans, 0);   // the hold already gave the PD policy back
        CHECK_EQ(f.rd_on, true);
    }
    {   // inside the legacy attach (a row is running): no exit, the old end
        Fake f; f.step_ms = 10; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1 && r.state() == ct::State::Baseline; }, 300000), true);
        r.cancel(f.in); f.tick(r, 3000);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(f.holds, 0);
        CHECK_EQ(f.restores, 1); CHECK_EQ(f.rescans, 0);
    }
}
// A run that ends attached is unchanged: no unit boundary was crossed, so no detach and no attach are added; the contract lingers.
static void test_a_run_that_ends_attached_keeps_its_attach() {
    Fake f; ct::Runner r(f); r.start(f.caps, kPd, f.in, true);
    for (unsigned n = 0; n < 150 && f.pd_requests < 2; ++n) f.tick(r, 100);
    CHECK_EQ(f.pd_requests, 2);
    const int det = f.detaches, apd = f.attaches_pd, alg = f.attaches_legacy;   // the run's own planned attach, if any, is before the cancel
    CHECK_EQ(f.rd_on, true);
    r.cancel(f.in); f.tick(r, 3000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(f.detaches, det); CHECK_EQ(f.attaches_pd, apd); CHECK_EQ(f.attaches_legacy, alg);   // the stop adds neither
    CHECK_EQ(f.rd_on, true);
    CHECK_EQ(f.in.vbus_mv, 5000);   // released to 5 V
}
// A Pd unit attaches in Pd mode and the PD rows take over the START caps only until the first attach that hears a list.
static void test_pd_unit_attaches_with_a_contract() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 100000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(seq_of(f) == "DPD", true);
    CHECK_EQ(f.attaches_legacy, 0);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Skip, true);
}
// A unit that fails does not stop the run: the next unit still runs.
static void test_a_failed_unit_does_not_stop_the_run() {
    Fake f; ct::Runner r(f);
    f.request_ok = false;   // the first unit's handshakes all fail; the charger behaves for the next one
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.unit() == ct::Unit::Qc3; }), true);
    f.request_ok = true;
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.attaches_legacy, 1);   // the failed unit did not end the PD-silent session
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Fail) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Fail), 0u);
}
// ---- journal helpers ---------------------------------------------------------------------------
static ct::Reason journaled_start(Fake& f, ct::Runner& r, cj::Journal& j, ct::Options o) {
    f.jr = &j; f.rn = &r; f.jopts = o;
    const auto reason = r.start(f.caps, o, f.in, true);
    j.begin(r.run_id(), o, r.evidence(), r.steps());
    j.meta({.units = o.units});                         // the UI journals the unit order too: a resumed run keeps it
    return reason;
}
// A fresh boot: new Fake and Runner, the journal read back and restored (nothing is requested).
struct JStore {   // the littlefs volume of a boot; the disk is the "flash" that survives a reboot
    k2::fs::Fs fs; cj::Journal j;
    explicit JStore(k2test::RamDisk& d) : fs(d, 96), j(fs) { bool fm = false; fs.mount_or_format(fm); }
};
struct Boot {
    k2test::RamDisk& fl; JStore js; Fake f; ct::Runner r; cj::Journal& j; cj::Replay rep;
    bool planned_ = false;   // this boot's /rd.rec said Reattach: the reboot was the charger test's planned re-attach
    explicit Boot(k2test::RamDisk& flash) : fl(flash), js(flash), r(f), j(js.j) {
        j.replay(rep);
        f.jr = &j; f.rn = &r;
        // rdcomeback::begin() reads the same record on the device; restore() takes the flag as its last argument.
        planned_ = rdintent::planned_reattach(rdintent::load(js.fs).kind);
        if (rep.found && rep.unfinished) {
            j.adopt(rep);   // the journal mirrors the run read back: later changes are written as changes to its section files
            f.jopts = rep.options;
            r.restore(rep.options, rep.evidence, rep.run_id, {rep.steps.data(), rep.count}, rep.phase, rep.phase_index, rep.resumed,
                      rep.attempt_index, rep.attempts, planned_);
        }
    }
};
static const ct::Step* find_step(const ct::Runner& r, size_t idx) { return &r.steps()[idx]; }

// Where a unit sits in the run's order (-1: not in it), and whether the rows follow that order.
static int rank_of(const ct::Runner& r, ct::Unit u) {
    const auto order = r.unit_order();
    for (size_t n = 0; n < order.size(); ++n) if (order[n] == u) return int(n);
    return -1;
}
static bool rows_in_unit_order(const ct::Runner& r) {
    int last = -1;
    for (const auto& s : r.steps()) {
        const int k = rank_of(r, ct::unit_of(s));
        if (k < last) return false;
        last = k;
    }
    return true;
}
// The default order (user decision 2026-11-06): the OEM vendor fast modes by company (Huawei, Samsung, OPPO / OnePlus / vivo),
// then USB PD (its rows end with the Xiaomi chain row), then the legacy / standard D+/D- protocols (QC, UFCS), the risky low
// PPS/AVS rows last of all. The rows of a run are laid out in the same order.
static void test_default_unit_order_is_vendor_modes_then_pd_then_legacy() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::Options{.selected = ~0u}, f.in, true), ct::Reason::None);
    const ct::Unit want[] = {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc, ct::Unit::Vooc, ct::Unit::SuperVooc, ct::Unit::SuperVooc65,
                             ct::Unit::Vivo, ct::Unit::Pd, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus, ct::Unit::PdLow};
    const auto got = r.unit_order();
    CHECK_EQ(got.size(), std::size(want));
    for (size_t n = 0; n < got.size() && n < std::size(want); ++n) CHECK_EQ(int(got[n]), int(want[n]));
    CHECK_EQ(rows_in_unit_order(r), true);
    // Only the units a selection needs, in the same relative order.
    Fake g; ct::Runner s(g);
    const uint32_t some = ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed) | ct::bit(A::Vooc) | ct::bit(A::Fcp) | ct::bit(A::Ufcs);
    CHECK_EQ(s.start(g.caps, ct::Options{.selected = some}, g.in, true), ct::Reason::None);
    const ct::Unit want2[] = {ct::Unit::Fcp, ct::Unit::Vooc, ct::Unit::Pd, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::PdLow};
    CHECK_EQ(s.unit_order().size(), std::size(want2));
    for (size_t n = 0; n < s.unit_order().size() && n < std::size(want2); ++n) CHECK_EQ(int(s.unit_order()[n]), int(want2[n]));
    CHECK_EQ(rows_in_unit_order(s), true);
    // A custom list keeps what the user chose (a Pd unit first, then a Legacy one).
    Fake h; ct::Runner t(h);
    CHECK_EQ(t.start(h.caps, with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Pd, ct::Unit::Qc2}), h.in, true), ct::Reason::None);
    CHECK_EQ(rank_of(t, ct::Unit::Pd), 0); CHECK_EQ(rank_of(t, ct::Unit::Qc2), 1);
    CHECK_EQ(rows_in_unit_order(t), true);
}
// The sessions (docs/features/CHARGER_TEST_FLOW.md): the units run in the default order and every run of consecutive Legacy units shares one
// PD-silent attach; a detach plus fresh attach happens only where the session mode changes.
static void test_default_order_runs_vendor_modes_before_pd_before_legacy() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::Options{.selected = ~0u}, f.in, true), ct::Reason::None);
    std::vector<ct::Unit> order;
    for (unsigned n = 0; n < 400000 && r.state() != ct::State::Done; n += 100) {
        f.tick(r, 100);
        if (r.unit() != ct::Unit::Count && (order.empty() || order.back() != r.unit())) order.push_back(r.unit());
    }
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    const ct::Unit want[] = {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc, ct::Unit::Vooc, ct::Unit::SuperVooc, ct::Unit::SuperVooc65,
                             ct::Unit::Vivo, ct::Unit::Pd, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus, ct::Unit::Qc3};
    // (the fake source has no PPS/AVS step below 5 V, so PdLow itself only appears for a list that has such rows; the QC3+ rows ride
    // the QC3 session between the QC3 unit's Class A and Class B rows, so Qc3 shows twice)
    CHECK_EQ(order.size(), std::size(want));
    for (size_t n = 0; n < order.size() && n < std::size(want); ++n) CHECK_EQ(int(order[n]), int(want[n]));
    CHECK_EQ(int(order.back()), int(ct::Unit::Qc3));   // the run ends on a Legacy unit: the closing detach follows it, no attach
    CHECK_EQ(seq_of(f).substr(seq_of(f).size() - 2) == "hD", true);
    f.tick(r, 3000);
    CHECK_EQ(f.in.vbus_mv, f.end_vbus());
    CHECK_EQ(rows_in_unit_order(r), true);
}
// Vendor modes, then PD, then the standard protocols: three sessions, the PD one in the middle. The run ends on a Legacy unit, so
// its closing detach hands the sink back as a normal Pd attach.
static void test_pd_between_vendor_and_legacy_units() {
    Fake f; ct::Runner r(f);
    const ct::Options o{.selected = ct::bit(A::Fcp) | ct::bit(A::Vooc) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2) | ct::bit(A::Qc3)};
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    CHECK_EQ(seq_of(f) == "DLhDPDLhD", true);
    int last = -1;
    for (const auto& s : f.records) {
        const int k = rank_of(r, ct::unit_of(s));
        CHECK_EQ(k >= last, true); last = std::max(last, k);
    }
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
    CHECK_EQ(rows_in_unit_order(r), true);
    CHECK_EQ(f.in.vbus_mv, f.end_vbus());
}
// The PD rows are planned again from the list the first attach hears. They sit in the middle of the rows now: the rows behind them
// move up or down with the new count, the order stays, and the journal that holds the plan is written again.
static void test_pd_replan_in_the_middle_keeps_the_rows_in_order() {
    Fake f; ct::Runner r(f);
    const pd::SourceCaps full = f.caps;
    f.caps.num_pdos = 2;   // 5 V and 9 V only from the first attach on
    const ct::Options o{.selected = ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)};
    CHECK_EQ(r.start(full, o, f.in, true), ct::Reason::None);
    const size_t planned = r.steps().size();
    f.tick(r, 300000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    CHECK_EQ(r.steps().size() < planned, true);
    CHECK_EQ(f.plan_changes >= 1, true);
    CHECK_EQ(rows_in_unit_order(r), true);
    unsigned fixed = 0, qc2_pass = 0;
    for (const auto& s : r.steps()) { fixed += s.algorithm == A::Pd3Fixed && s.verdict != ct::Verdict::Skip; qc2_pass += s.algorithm == A::Qc2 && s.verdict == ct::Verdict::Pass; }
    CHECK_EQ(fixed, 2u); CHECK_EQ(qc2_pass, 3u);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
}
// A START without a source list plans one placeholder row per PD unit; the first attach that hears a list replaces them and the
// journal follows: a reboot right after reads the same rows (group, algorithm, level) the run holds.
static void test_pd_replan_rewrites_the_journal() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    const ct::Options o{.selected = ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)};
    f.jr = &j; f.rn = &r; f.jopts = o;
    CHECK_EQ(r.start(pd::SourceCaps{}, o, f.in, true), ct::Reason::None);
    j.begin(r.run_id(), o, r.evidence(), r.steps());
    const size_t placeholder_rows = r.steps().size();
    CHECK_EQ(run_until(f, r, [&] { return f.plan_changes > 0; }, 100000), true);
    CHECK_EQ(r.steps().size() != placeholder_rows, true);
    cj::Replay rep; j.replay(rep);
    CHECK_EQ(rep.count, r.steps().size());
    for (size_t n = 0; n < rep.count && n < r.steps().size(); ++n) {
        CHECK_EQ(int(rep.steps[n].group), int(r.steps()[n].group));
        CHECK_EQ(int(rep.steps[n].algorithm), int(r.steps()[n].algorithm));
        CHECK_EQ(int(rep.steps[n].mv), int(r.steps()[n].mv));
    }
}
// A reboot in the middle of the first vendor unit resumes that unit and goes on in the same order: the rest of the vendor modes,
// PD, then the standard protocols.
static void test_resume_in_a_vendor_unit_goes_on_in_the_default_order() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    const ct::Options o{.selected = ct::bit(A::Fcp) | ct::bit(A::Vooc) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)};
    journaled_start(f, r, j, o);
    for (int n = 0; n < 4000 && f.phases.empty(); ++n) f.tick(r, 100);
    CHECK_EQ(f.phases.empty(), false);
    if (f.phases.empty()) return;
    CHECK_EQ(int(f.phases[0].first), int(ct::Phase::Handover));
    CHECK_EQ(int(ct::unit_of(r.steps()[f.phases[0].second])), int(ct::Unit::Fcp));
    Boot b(fl);
    CHECK_EQ(b.rep.unfinished, true); CHECK_EQ(b.r.resumable(), true);
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    b.f.tick(b.r, 400000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Done));
    CHECK_EQ(b.r.unit_order().size(), 5u);
    CHECK_EQ(int(b.r.unit_order()[0]), int(ct::Unit::Fcp)); CHECK_EQ(int(b.r.unit_order()[1]), int(ct::Unit::Vooc));
    CHECK_EQ(int(b.r.unit_order()[2]), int(ct::Unit::Pd)); CHECK_EQ(int(b.r.unit_order()[3]), int(ct::Unit::Qc2));
    CHECK_EQ(int(b.r.unit_order()[4]), int(ct::Unit::PdLow));
    int last = -1;
    for (const auto& s : b.f.records) {
        const int k = rank_of(b.r, ct::unit_of(s));
        CHECK_EQ(k >= last, true); last = std::max(last, k);
    }
    CHECK_EQ(int(b.f.records.front().group), int(ct::Group::Fcp));
    CHECK_EQ(count_unit_verdict(b.r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(b.r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    for (const auto& s : b.r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
}
// A reboot in a PD request, with the vendor modes behind it and the standard protocols ahead: the finished units are not run again,
// the PD unit goes on in the live contract and the Legacy unit after it still gets its own attach.
static void test_resume_in_the_pd_unit_runs_the_legacy_units_after_it() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    const ct::Options o{.selected = ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2)};
    journaled_start(f, r, j, o);
    auto in_pd_request = [&] {
        for (const auto& p : f.phases) if (p.first == ct::Phase::Request && ct::unit_of(r.steps()[p.second]) == ct::Unit::Pd) return true;
        return false;
    };
    for (int n = 0; n < 8000 && !in_pd_request(); ++n) f.tick(r, 100);   // Fcp's rows first, then the first PD request above 5 V
    CHECK_EQ(in_pd_request(), true);
    if (!in_pd_request()) return;
    Boot b(fl);
    CHECK_EQ(b.rep.unfinished, true); CHECK_EQ(b.r.resumable(), true);
    CHECK_EQ(count_unit_verdict(b.r, ct::Unit::Fcp, ct::Verdict::Pass) > 0, true);   // done before the cut, kept
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    b.f.tick(b.r, 400000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Done));
    for (const auto& s : b.f.records) CHECK_EQ(int(s.group) != int(ct::Group::Fcp), true);   // the vendor unit is not asked again
    CHECK_EQ(count_unit_verdict(b.r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(b.r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(b.f.attaches_legacy, 1);
    CHECK_EQ(b.f.in.vbus_mv, b.f.end_vbus());
}
static void test_consecutive_legacy_units_share_one_attach() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Fcp, ct::Unit::Qc2, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.attaches_legacy, 1);   // one PD-silent attach for all three
    CHECK_EQ(f.detaches, 2);          // the one before it and the run's closing one
    CHECK_EQ(seq_of(f) == "DLhD", true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    // A Legacy unit followed by a Pd unit is a session boundary: detach, fresh Pd attach.
    Fake g; ct::Runner s(g);
    const auto p = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
    CHECK_EQ(s.start(g.caps, p, g.in, true), ct::Reason::None);
    g.tick(s, 200000);
    CHECK_EQ(s.state(), ct::State::Done);
    CHECK_EQ(seq_of(g) == "DLhDPD", true);
}
// The shared session is only kept while the line stays PD-quiet at 5 V: PD traffic between two Legacy units ends it with a
// detach and a fresh attach, so the next unit still runs.
// The tests of the PD-quiet wait run it at its conservative value; the default (0) starts inside the source's announcement.
static void wait_quiet() { CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), ct::kLegacyQuietMs), true); }
static void test_legacy_session_that_sees_pd_traffic_is_renewed() {
    Fake f; ct::Runner r(f);
    wait_quiet();
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.unit() == ct::Unit::Qc2 && f.fc_requests > 0; }, 60000), true);
    f.chatter_until = f.in.now + 3000;   // the charger starts sending caps again
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.attaches_legacy, 2);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
}
// A source that ignores UFCS but starts PD cable discovery on CC while the engine listens (Baseus FH22 charger, 2026-11-07: SOP' frames
// ~280 ms after the handshake, every run) must not turn the UFCS row into "PD active". The engine's own answer decides: no
// response. The rest of the unit's rows prove nothing either and carry the same reason.
static void test_silent_ufcs_source_reports_no_response_not_pd_active() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 0; }, 60000), true);
    f.in.fc_state = fc::State::Negotiating;
    f.chatter_until = f.in.now + 100000;   // PD frames on CC from now on (the cable query)
    f.tick(r, 300);
    CHECK_EQ(int(r.steps()[0].verdict), int(ct::Verdict::Running));   // the PD frames alone end nothing
    const auto deaf = [&] { f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoResponse; f.in.fc_tries = 5; f.in.vbus_mv = 5000; };
    deaf();   // the early try: asked again at the usual time
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 1; }, 1500), true);
    deaf();
    f.tick(r, 1100);
    CHECK_EQ(int(r.steps()[0].verdict), int(ct::Verdict::Skip));   // a source that never answered UFCS did not offer it: no fail
    CHECK_EQ(int(r.steps()[0].reason), int(ct::Reason::Request));
    CHECK_EQ(int(r.steps()[0].detail), int(fc::Fail::NoResponse));
    for (const auto& s : r.steps()) CHECK_EQ(int(s.reason), int(s.reason == ct::Reason::PdActive ? ct::Reason::None : s.reason));
    for (const auto& s : r.steps())
        if (s.group == ct::Group::Ufcs && s.verdict == ct::Verdict::Skip) {
            CHECK_EQ(int(s.reason), int(ct::Reason::Request));
            CHECK_EQ(int(s.detail), int(fc::Fail::NoResponse));
        }
}
// UFCS opens the attach: one try of its handshake inside the first wait. An answer makes it the session; without one the lines are free 500 ms
// before the usual handshake, which comes at its usual time and decides the rows as without the try.
static void test_ufcs_first_is_tried_inside_the_first_wait() {
    enum { Answers, Late, Silent, SilentOpen, HardReset, HeardThenDeaf, NoQuiet, NotPd, Dcp, SelfCut, Cases };
    struct Out { std::vector<uint32_t> asked; uint32_t freed = 0, done = 0; std::vector<int> v; };
    const auto run = [](int k) {
        Fake f; f.step_ms = 20; ct::Runner r(f);
        if (k == NotPd || k == Dcp) { f.caps = {}; f.in.pd_seen_attach = false; }
        if (k == Dcp) f.in.lines = ct::Lines::Short;
        if (k == Late || k == Silent) f.no_handshake_proto = fc::Proto::Ufcs;
        if (k == SelfCut) { f.cut_on_requests = {1}; f.cut_delay_ms = 40; }
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}), f.in, true), ct::Reason::None);
        f.in.pd_fresh_ms = k == NoQuiet ? 0 : UINT32_MAX;
        for (int n = 0; n < 1000 && !(f.attaches_legacy == 1 && r.state() != ct::State::Attach); ++n) f.tick(r, 20);
        const uint32_t t0 = f.in.now;
        Out o; int seen = 0; const int rel = f.fc_releases;
        while (r.busy() && f.in.now - t0 < 60000) {
            f.tick(r, 20);
            if (f.fc_requests > seen) {
                seen = f.fc_requests;
                if (o.asked.size() < 2) o.asked.push_back(f.in.now - t0);
                if (seen == 1 && (k == SilentOpen || k == HardReset || k == HeardThenDeaf)) { f.in.fc_state = fc::State::Negotiating; f.in.fc_heard = k == HeardThenDeaf; }
                if (k == Late) f.no_handshake_proto = fc::Proto::Qc3Plus;
            }
            if (k == HardReset && seen == 1 && f.in.now - t0 - o.asked[0] == 100) ++f.in.pd.source_hard_resets;
            if (k == HeardThenDeaf && seen == 1 && f.in.now - t0 == 700) { f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoResponse; }
            if (!o.freed && f.fc_releases > rel) o.freed = f.in.now - t0;
        }
        CHECK_EQ(r.state(), ct::State::Done);
        o.done = f.in.now - t0;
        for (const auto& s : r.steps()) o.v.push_back(int(s.verdict) * 65536 + int(s.reason) * 256 + s.detail);
        return o;
    };
    const Out usual = run(NoQuiet), early = run(Answers);   // no quiet stretch: never tried early
    CHECK_EQ(usual.asked[0] >= ct::kLegacyFirstWaitMs && usual.asked[0] <= ct::kLegacyFirstWaitMs + 60, true);
    CHECK_EQ(early.asked[0] <= 40, true);
    CHECK_EQ(early.v == usual.v, true);
    CHECK_EQ(usual.done - early.done >= 900, true);
    for (const int k : {Late, Silent, SilentOpen, HardReset}) {
        const Out o = run(k);
        CHECK_EQ(o.asked.size() == 2 && o.asked[0] <= 40, true);
        CHECK_EQ(o.freed && o.freed <= ct::kLegacyFirstWaitMs - ct::kUfcsRedetectMs + 20, true);
        CHECK_EQ(o.asked[1] >= ct::kLegacyFirstWaitMs && o.asked[1] <= usual.asked[0] + 20, true);
        if (k != Silent) CHECK_EQ(o.v == usual.v, true);
        else for (const int v : o.v) CHECK_EQ(v, int(ct::Verdict::Skip) * 65536 + int(ct::Reason::Request) * 256 + int(fc::Fail::NoHandshake));
    }
    const Out heard = run(HeardThenDeaf);   // a source that spoke has the row: past the try's end, and its failure stands
    CHECK_EQ(heard.asked.size(), 1u);
    CHECK_EQ(heard.freed >= 700, true);
    CHECK_EQ(run(NotPd).asked[0] >= ct::kLegacyFirstWaitMs, true);   // the DCP check may still want the lines
    CHECK_EQ(run(Dcp).asked[0] <= 40, true);
    CHECK_EQ(run(SelfCut).v == usual.v, true);   // the port cuts its output under the try: the row is asked again as any cut row
}
// Waits: about a second after the PD-silent attach settles before the first handshake, 500 ms of D+/D- discharge between units
// counted from the release (a >5 V row's settle back at 5 V already spent it) but never under a 300 ms Baseline, AFC no more than the others (the engine's AFC settle
// waits for the short). A charger that ignores a detection inside 500 ms of the release (redetect_gap_ms) is never asked early.
static void test_legacy_waits_between_units() {
    Fake f; ct::Runner r(f); f.redetect_gap_ms = ct::kLegacyGapMs;
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Afc) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Afc, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1 && r.state() == ct::State::Baseline; }, 60000), true);
    const uint32_t t_attached = f.in.now;   // the PD-silent attach has settled
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 0; }, 10000), true);
    CHECK_EQ(f.in.now - t_attached >= ct::kLegacyFirstWaitMs, true);
    CHECK_EQ(f.in.now - t_attached < ct::kLegacyFirstWaitMs + 400, true);
    CHECK_EQ(int(f.protocols.front()), int(fc::Proto::Qc2));
    // AFC: the gap after QC2's release, no wait of its own.
    CHECK_EQ(run_until(f, r, [&] { return r.unit() == ct::Unit::Afc; }, 60000), true);
    const uint32_t t_afc = f.in.now; const int n0 = f.fc_requests;
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > n0; }, 10000), true);
    CHECK_EQ(int(f.protocols.back()), int(fc::Proto::Afc));
    CHECK_EQ(f.in.now - f.fc_released_at >= ct::kLegacyGapMs, true);
    // QC2's 12 V row came back to 5 V for 500 ms: the gap is spent, only the kLegacyBaselineMinMs floor is left
    CHECK_EQ(f.in.now - t_afc >= ct::kLegacyBaselineMinMs, true);
    CHECK_EQ(f.in.now - t_afc < ct::kLegacyBaselineMinMs + 300, true);
    // The unit after AFC has no pre-wait beyond the gap.
    CHECK_EQ(run_until(f, r, [&] { return r.unit() == ct::Unit::Qc3; }, 60000), true);
    const uint32_t t_qc3 = f.in.now; const int n1 = f.fc_requests;
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > n1; }, 10000), true);
    CHECK_EQ(f.in.now - f.fc_released_at >= ct::kLegacyGapMs, true);
    CHECK_EQ(f.in.now - t_qc3 >= ct::kLegacyBaselineMinMs, true);
    CHECK_EQ(f.in.now - t_qc3 < ct::kLegacyGapMs + 300, true);
    CHECK_EQ(f.redetect_refused, 0);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
}
// The ACCP timeout exit holds the lines after the engine reads Idle: the Runner waits for it (Input::fc_exiting) before the next
// unit's first handshake (its own waits already cover the 700 ms; the flag is the guarantee).
static void test_runner_waits_for_the_accp_exit() {
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::GapMs), 100), true);       // the shortest waits the soak draws
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::SteadyMs), 200), true);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::FirstWaitMs), 300), true);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 0), true);
    Fake f; ct::Runner r(f); f.accp_exit_ms = 3000;   // longer than the Runner's own waits (a Baseline settle of 500 ms plus the 300 ms floor): only the flag holds it back
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Afc) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Afc, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 120000), true);
    CHECK_EQ(f.started_exiting, 0);
    CHECK_EQ(f.fc_requests >= 3, true);
    CHECK_EQ(count_verdict_any(r, ct::Verdict::Fail), 0u);
    ct::legacy_tune_reset();
}
// The A/B knob of the ACCP exit: 0 or 1 only, default 1, pushed into the engine, reset with the others.
static void test_accp_exit_knob() {
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::AccpExit), 1u);
    CHECK_EQ(k2::fc::accp_exit_mode(), 1u);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::AccpExit), 2), false);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::AccpExit), 0), true);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::AccpExit), 0u);
    CHECK_EQ(k2::fc::accp_exit_mode(), 0u);
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::AccpExit), 1u);
    CHECK_EQ(k2::fc::accp_exit_mode(), 1u);
}
// The Legacy timing knobs: first_wait_ms and gap_ms shorten the waits, quiet_ms 0 starts the handshake while the source still floods caps,
// a Hold under 300 ms is refused, and a new Runner (a Fake) starts from the constants.
static void test_legacy_tune_knobs() {
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 299), false);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 300), true);
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune_set(9, 1), false);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::SweepEarly), 1u);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::SweepEarly), 2), false);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::Chain), 2u);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 3), false);   // a level, not a time: only the known ones
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 0), true);
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::Chain), 0u);
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::QuietMs), 0u);                              // the default starts inside the source's announcement
    CHECK_EQ(ct::legacy_guard_override(), true);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), k2::link::kCapsStaleMs), true);
    CHECK_EQ(ct::legacy_guard_override(), false);                                       // waiting the caps out: no override
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), k2::link::kCapsStaleMs - 1), true);
    CHECK_EQ(ct::legacy_guard_override(), true);
    ct::legacy_tune_reset();
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::GapMs), 60001), false);
    {   // quiet_ms 2500: a flood of 4 s after the attach is waited out, plus the quiet time
        Fake f; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), ct::kLegacyQuietMs), true);
        f.attach_flood_ms = 4000;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 60000), true);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 0; }, 20000), true);
        CHECK_EQ(f.in.now - t0 >= 4000 + ct::kLegacyQuietMs, true);
    }
    {   // quiet_ms 0, first_wait 300: the handshake starts inside the flood
        Fake f; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), 0), true);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::FirstWaitMs), 300), true);
        f.attach_flood_ms = 4000;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 60000), true);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 0; }, 20000), true);
        CHECK_EQ(f.in.now - t0 < 2000, true);
        CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::QuietMs), 0u);
    }
    {   // gap_ms 100 between two units: shorter than the 500 ms discharge
        Fake f; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::GapMs), 100), true);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 1), true);   // each unit its own session: a joined one has no gap
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.unit() == ct::Unit::Qc3; }, 60000), true);
        const uint32_t t1 = f.in.now; const int n1 = f.fc_requests;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > n1; }, 10000), true);
        CHECK_EQ(f.in.now - t1 < ct::kLegacyGapMs, true);
    }
    ct::legacy_tune_reset();
    Fake f;
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::GapMs), uint32_t(ct::kLegacyGapMs));
}
// hold_ms down to 300 shortens a Legacy row's hold; a PD row keeps the floor its transition capture needs.
static void test_hold_knob_goes_to_300_and_pd_rows_keep_the_capture_floor() {
    for (const bool pd_row : {false, true}) {
        Fake f; f.noise_mv = 25; ct::Runner r(f);   // not flat: no row closes early
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 300), true);
        if (pd_row) CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        else CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Holding; }, 100000), true);
        const uint32_t left = r.hold_left_ms(f.in.now);        // The hold counts from the band's stable start (kStableMs before Holding): 300 ms is already over, the PD floor is not.
        if (pd_row) CHECK_EQ(left >= ct::progcheck::kPostMs, true);
        else CHECK_EQ(left, 0u);
        ct::legacy_tune_reset();
    }
}
// Host timing model of a Baseus-like legacy run (every D+/D- unit passes, VBUS jumps at once): the per-unit busy time is the
// Runner's own waits (attach, first wait, holds, releases, gaps, watches). Printed for the before/after of the legacy-fast plan.
static uint32_t legacy_run_timing(bool print, unsigned step_ms = 100) {
    Fake f; f.step_ms = step_ms; ct::Runner r(f);
    const ct::Unit units[] = {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus};
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc) | ct::bit(A::Ufcs) | ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) |
                              ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB) | ct::bit(A::Qc3Plus),
                              {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 600000), true);
    const uint32_t total = f.in.now - t0;
    for (const auto& s : r.steps()) CHECK_EQ(int(s.verdict), int(ct::Verdict::Pass));
    if (print) {
        std::printf("[legacy-timing]");
        for (const ct::Unit u : units) std::printf(" %s %.1f", ct::name(u), double(r.unit_time_ms(u)) / 1000.0);
        std::printf(" total %.1f s\n", double(total) / 1000.0);
    }
    return total;
}
// 51.4 s before the legacy-fast plan (2026-12-08), 34.9 s after it (34.1 before the 300 ms Baseline floor).
static void test_legacy_run_timing() { CHECK_EQ(legacy_run_timing(true) < 36000, true); }
// The Review estimate follows the legacy hold, gap and first wait: inside the host model's two runs (every unit passes).
static void test_review_estimate_follows_the_legacy_timing() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc) | ct::bit(A::Ufcs) | ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) |
                              ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB) | ct::bit(A::Qc3Plus),
                              {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc, ct::Unit::Ufcs, ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus});
    const uint32_t est = r.preview(f.caps, o, f.in).estimate_ms, fast = legacy_run_timing(false, 20), slow = legacy_run_timing(false);
    // fast: the device's poll period and an output that jumps, every raised row closes at 250 ms; slow: 100 ms polls, too few for the
    // flat test, every raised row holds 500 ms. A charger with real rises lies between.
    std::printf("[legacy-estimate] %.1f s vs run %.1f to %.1f s\n", double(est) / 1000.0, double(fast) / 1000.0, double(slow) / 1000.0);
    CHECK_EQ(est >= fast && est <= slow, true);
}
// The Review estimate of a Xiaomi EPR charger (28 V, two PPS, UFCS, QC) against the run times on it, 2026-12-29: Light 7.2 s
// measured on 1.4.3-686, Medium and Deep that build's 49.4 and 77.2 s less what the PD rows and the cable check lost since. Within 15 %.
static void test_review_estimate_is_near_the_measured_runs() {
    struct Case { ct::Level l; uint32_t ms; };
    for (const Case c : {Case{ct::Level::Light, 5900}, Case{ct::Level::Medium, 32000}, Case{ct::Level::Deep, 52500}}) {
        Fake f; f.caps = {}; f.caps.valid = true; f.caps.spec_rev = 2; f.caps.active_cc = 1; f.caps.num_pdos = 6;
        const auto fixed = [](unsigned mv, unsigned ma) { return ((mv / 50) << 10) | (ma / 10); };
        const uint32_t raw[] = {fixed(5000, 3000) | (1u << 23), fixed(9000, 3000), fixed(15000, 3000), fixed(20000, 5000),
                                0xC0000000u | (110u << 17) | (50u << 8) | 100, 0xC0000000u | (210u << 17) | (50u << 8) | 100};
        for (unsigned i = 0; i < 6; ++i) f.caps.pdos[i] = pd::decode_pdo(raw[i]);
        f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
        f.in.pd.xiaomi_svid = f.in.pd.xiaomi_authed = true; f.in.src_vid = 0x2717;
        const uint32_t sel = ct::kDefaultAlgorithms & ~(ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc));
        const uint32_t est = ct::Runner::preview(f.caps, ct::with_level({.selected = sel}, c.l), f.in).estimate_ms;
        std::printf("[estimate] %s %.1f s vs %.1f s\n", ct::name(c.l), double(est) / 1000.0, double(c.ms) / 1000.0);
        CHECK_EQ(est * 100 >= c.ms * 85 && est * 100 <= c.ms * 115, true);
    }
}
// The early D+ bias: on the attach that opens with an HVDCP unit, from kEarlyBiasMs of steady 5 V up to the first request, whose time
// it does not move. Any dip, load, PD frame (but the source's unanswered repeats) or Hard Reset under it ends it, and a retry attach or another first unit never has one.
static void test_early_bias_runs_in_the_settle_of_an_hvdcp_unit() {
    const auto start = [](Fake& f, ct::Runner& r, uint32_t sel, ct::Unit u) {
        CHECK_EQ(r.start(f.caps, with_units(sel, {u}), f.in, true), ct::Reason::None);
    };
    uint32_t plain = 0;
    for (const bool ok : {false, true}) for (const auto& [sel, u] : {std::pair{ct::bit(A::Fcp), ct::Unit::Fcp}, std::pair{ct::bit(A::Qc2), ct::Unit::Qc2},
                                                                    std::pair{ct::bit(A::Qc3), ct::Unit::Qc3}}) {
        Fake f; ct::Runner r(f); f.bias_ok = ok;
        start(f, r, sel, u);
        CHECK_EQ(run_until(f, r, [&] { return f.in.fc_state != fc::State::Idle; }, 60000), true);
        CHECK_EQ(f.biases, 1);
        const uint32_t req = f.fc_times.at(0);
        CHECK_EQ(req - f.bias_at >= 900 && req - f.bias_at <= 1300, true);
        CHECK_EQ(ok ? req - f.bias_last <= 100 : f.bias_last == f.bias_at, true);   // asked again at every poll, or never
        if (u == ct::Unit::Fcp) { if (!ok) plain = req; else CHECK_EQ(req, plain); }
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        CHECK_EQ(f.biases, 1);   // the first unit of the attach only
    }
    for (const auto& [sel, u] : {std::pair{ct::bit(A::Vooc), ct::Unit::Vooc}, std::pair{ct::bit(A::Scp), ct::Unit::Scp}, std::pair{ct::bit(A::Afc), ct::Unit::Afc},
                                 std::pair{ct::bit(A::Ufcs), ct::Unit::Ufcs}, std::pair{ct::bit(A::Pd3Fixed), ct::Unit::Pd}}) {
        Fake f; ct::Runner r(f);
        start(f, r, sel, u);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        CHECK_EQ(f.biases, 0);
    }
    for (const int upset : {0, 1, 2, 3}) {   // a PD frame, a Hard Reset, a load, a dip
        Fake f; ct::Runner r(f);
        start(f, r, ct::bit(A::Fcp), ct::Unit::Fcp);
        CHECK_EQ(run_until(f, r, [&] { return f.biases == 1; }, 60000), true);
        f.tick(r, 100);
        CHECK_EQ(f.bias_last > f.bias_at, true);
        const uint32_t quiet = f.in.pd_quiet_ms;
        if (upset == 0) f.in.pd_quiet_ms = f.in.pd_fresh_ms = 0;
        if (upset == 1) ++f.in.pd.source_hard_resets;
        if (upset == 2) f.in.inline_load = true;
        if (upset == 3) f.in.vbus_mv = 4500;
        r.poll(f.in, f.caps);
        const uint32_t last = f.bias_last;
        f.in.pd_quiet_ms = quiet; f.in.pd_fresh_ms = UINT32_MAX; f.in.inline_load = false; f.in.vbus_mv = 5000;
        run_until(f, r, [&] { return f.fc_requests > 0; }, 5000);
        CHECK_EQ(f.biases, 1);
        CHECK_EQ(f.bias_last, last);
    }
}
// Most PD chargers repeat their list into the PD-silent attach for seconds. The repeats neither delay nor end the bias; another frame in the settle
// starts its kEarlyBiasMs again.
static void test_early_bias_runs_under_the_sources_repeats() {
    struct Out { uint32_t bias, last, req; };
    const auto run = [](bool repeats, uint32_t frame_at) {
        Fake f; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Fcp), {ct::Unit::Fcp}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.handed; }, 60000), true);
        if (repeats) { f.chatter_from = 0; f.chatter_until = UINT32_MAX; }
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] {
            f.in.pd_fresh_ms = frame_at && f.in.now - t0 >= frame_at ? f.in.now - t0 - frame_at : UINT32_MAX;
            return f.fc_requests > 0;
        }, 60000), true);
        CHECK_EQ(f.biases, 1);
        return Out{f.bias_at - t0, f.bias_last - t0, f.fc_times.at(0) - t0};
    };
    const Out quiet = run(false, 0), repeats = run(true, 0), frame = run(true, 300);
    CHECK_EQ(repeats.bias, quiet.bias);
    CHECK_EQ(repeats.req, quiet.req);
    CHECK_EQ(repeats.req - repeats.last <= 100, true);
    CHECK_EQ(frame.bias >= 300 + ct::kEarlyBiasMs, true);
    CHECK_EQ(frame.req, quiet.req);
}
// The same bias in the Baseline behind a UFCS unit: the first HVDCP request comes at the same moment, its handshake is already running. Not behind
// any other unit (an SCP or FCP exit may restart the port).
static void test_early_bias_runs_in_the_baseline_behind_ufcs() {
    struct Out { uint32_t req, bias; int biases; std::vector<int> v; };
    const auto run = [](ct::Unit first, A a, bool ok) {
        Fake f; ct::Runner r(f); f.bias_ok = ok; f.step_ms = 20;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(a) | ct::bit(A::Qc2), {first, ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return !f.protocols.empty() && f.protocols.back() != fc::Proto::Qc2 && r.state() == ct::State::Releasing &&
                                              r.steps()[r.index() + 1].group == ct::Group::Qc2; }, 200000), true);
        const int before = f.biases;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Baseline; }, 20000), true);
        CHECK_EQ(run_until(f, r, [&] { return f.protocols.back() == fc::Proto::Qc2; }, 20000), true);
        Out o{f.fc_times.back(), f.bias_at, f.biases - before, {}};
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        CHECK_EQ(f.biases - before, o.biases);
        for (const auto& s : r.steps()) o.v.push_back(int(s.verdict) * 256 + int(s.reason));
        return o;
    };
    const Out on = run(ct::Unit::Ufcs, A::Ufcs, true), off = run(ct::Unit::Ufcs, A::Ufcs, false);
    CHECK_EQ(on.biases, 1); CHECK_EQ(off.biases, 1);
    CHECK_EQ(on.req, off.req);
    CHECK_EQ(on.req - on.bias >= ct::kLegacyBaselineMinMs - 40, true);
    CHECK_EQ(on.v == off.v, true);
    CHECK_EQ(run(ct::Unit::Afc, A::Afc, true).biases, 0);
    CHECK_EQ(run(ct::Unit::Scp, A::Scp, true).biases, 0);
    CHECK_EQ(run(ct::Unit::Vooc, A::Vooc, true).biases, 0);
}
// Behind the port restart of an SCP / FCP exit the port settles as in a fresh attach: the bias runs in front of AFC, FCP and QC, after kEarlyBiasMs of
// steady 5 V, and moves no request. Not in front of another unit, nor on a port that also cut its output by itself.
static void test_early_bias_runs_behind_a_port_restart() {
    struct Out { uint32_t back, bias, last, req; int biases; std::vector<int> v; };
    const auto run = [](A a, ct::Unit u, fc::Proto p, bool ok, bool twice) {
        Fake f; ct::Runner r(f); f.bias_ok = ok; f.step_ms = 20; f.restart_dark_ms = 900;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Scp) | ct::bit(a), {ct::Unit::Scp, u}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Pending) == 0 && f.fc_releases > 0 &&
                                              r.state() == ct::State::Releasing; }, 200000), true);
        const int before = f.biases;
        f.restart_at = f.fc_released_at + 800;
        if (twice) {
            CHECK_EQ(run_until(f, r, [&] { return !f.restart_at; }, 5000), true);
            f.restart_at = f.in.now + 100;
        }
        CHECK_EQ(run_until(f, r, [&] { return !f.protocols.empty() && f.protocols.back() == p; }, 20000), true);
        Out o{f.port_back_at, f.bias_at, f.bias_last, f.fc_times.back(), f.biases - before, {}};
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        CHECK_EQ(f.biases - before, o.biases);
        for (const auto& s : r.steps()) o.v.push_back(int(s.verdict) * 256 + int(s.reason));
        return o;
    };
    for (const auto& [a, u, p] : {std::tuple{A::Afc, ct::Unit::Afc, fc::Proto::Afc}, std::tuple{A::Qc2, ct::Unit::Qc2, fc::Proto::Qc2}, std::tuple{A::Fcp, ct::Unit::Fcp, fc::Proto::Fcp}}) {
        const Out on = run(a, u, p, true, false), off = run(a, u, p, false, false);
        CHECK_EQ(on.biases, 1);
        CHECK_EQ(on.bias - on.back >= ct::kEarlyBiasMs && on.bias - on.back <= ct::kEarlyBiasMs + 60, true);
        CHECK_EQ(on.req - on.last <= 60, true);          // asked for up to the request, through the Baseline
        CHECK_EQ(on.req - on.bias >= 1000, true);
        CHECK_EQ(on.req - on.back, off.req - off.back);
        CHECK_EQ(on.v == off.v, true);
        CHECK_EQ(run(a, u, p, true, true).biases, 0);
    }
    CHECK_EQ(run(A::Vooc, ct::Unit::Vooc, fc::Proto::Vooc, true, false).biases, 0);
}
// A port that went dark, spoke no PD and has no DCP verdict yet keeps its lines free for that check.
static void test_early_bias_leaves_the_dcp_check_its_window() {
    for (const bool judged : {false, true}) {
        Fake f; f.caps = {}; ct::Runner r(f);
        if (judged) f.in.lines = ct::Lines::Short;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Fcp), {ct::Unit::Fcp}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests > 0; }, 60000), true);
        CHECK_EQ(f.biases, judged ? 1 : 0);
    }
}
// QC3 rides the QC2 session (Chain 2): one HVDCP handshake for both units, every verdict as with Chain 1. Only after a QC2 row that
// passed, or a 20 V row that ended "Class A" with the output still at 12 V; one that fell back gets a QC3 session of its own.
static void test_qc3_rides_the_qc2_session() {
    struct Run { std::vector<int> v; int joins, requests, fc_releases; uint32_t ms; };
    auto run = [](uint32_t chain, uint32_t selected, bool no_20v, bool joinable, bool top = false) {
        Fake f; ct::Runner r(f); f.qc2_top_12v = top; if (top) f.fc_max_mv = 12000;
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), chain), true);
        f.qc2_no_20v = no_20v; f.joinable = joinable;
        const uint32_t t0 = f.in.now;
        CHECK_EQ(r.start(f.caps, with_units(selected, {ct::Unit::Qc2, ct::Unit::Qc3}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        Run out{{}, f.joins, f.fc_requests, f.fc_releases, f.in.now - t0};
        for (const auto& s : r.steps()) out.v.push_back(int(s.verdict) * 256 + int(s.reason));
        ct::legacy_tune_reset();
        return out;
    };
    constexpr uint32_t kA = ct::bit(A::Qc2) | ct::bit(A::Qc3), kB = kA | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB);
    const Run own = run(1, kA, false, true), shared = run(2, kA, false, true);
    CHECK_EQ(own.joins, 0);
    CHECK_EQ(shared.joins, 1);
    CHECK_EQ(shared.v == own.v, true);
    CHECK_EQ(shared.requests, own.requests);
    CHECK_EQ(shared.fc_releases, own.fc_releases - 1);
    CHECK_EQ(shared.ms + 300 < own.ms, true);
    const Run refused = run(2, kA, false, false);   // the engine refuses the join: the row's own session, the same verdicts
    CHECK_EQ(refused.v == own.v, true);
    const Run b = run(2, kB, false, true);          // a real Class B charger: QC2 20 V passed, the session goes on
    CHECK_EQ(b.joins, 1);
    CHECK_EQ(b.v == run(1, kB, false, true).v, true);
    const Run a = run(2, kB, true, true), a1 = run(1, kB, true, true);
    CHECK_EQ(a.joins, 0);
    CHECK_EQ(a.v == a1.v, true);
    CHECK_EQ(a.ms, a1.ms);
    for (const bool ok : {true, false}) {   // Class A, held at 12 V: the same rows, one session (refused: a session of its own)
        const Run t = run(2, kB, false, ok, true), t1 = run(1, kB, false, true, true);
        CHECK_EQ(t.joins, 1);
        CHECK_EQ(t1.joins, 0);
        CHECK_EQ(t.v == t1.v, true);
        if (ok) CHECK_EQ(t.ms + 300 < t1.ms, true);
    }
    const Run no12 = run(2, ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3), false, true, true);   // no 12 V row passed before it: nothing says the session holds
    CHECK_EQ(no12.joins, 0);
}
// QC3+ rides the QC3 session (Chain 2, user 2026-12-08): the QC3+ rows run after the QC3 unit's Class A rows and before its Class B
// rows, in the same session (two joins, no release, no unit gap); the Results order and every verdict stay as with Chain 1.
static void test_qc3plus_rides_the_qc3_session() {
    struct Run { std::vector<fc::Proto> p; std::vector<int> v, grid; int joins, fc_releases; uint32_t ms; };
    auto run = [](uint32_t chain, int shape) {   // 0 every level passes; 1 FH22 (no QC3+, Class A, held); 2 FH22 with the lines released
        Fake f; ct::Runner r(f);
        CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), chain), true);
        if (shape) { f.no_response_proto = fc::Proto::Qc3Plus; f.fc_max_mv = 12000; f.model_held = shape == 1; }
        const auto o = with_units(ct::bit(A::Qc3) | ct::bit(A::Qc3ClassB) | ct::bit(A::Qc3Plus), {ct::Unit::Qc3, ct::Unit::Qc3Plus});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        Run out{f.protocols, {}, grid_keys(r), f.joins, f.fc_releases, f.in.now - t0};
        for (const auto& s : r.steps()) out.v.push_back(int(s.verdict) * 256 + int(s.reason));
        ct::legacy_tune_reset();
        return out;
    };
    // No Class B planned: QC3+ still rides the QC3 session after the last QC3 row (one join, no take-back). A refused join opens
    // the QC3+ row's own session (the engine stops the old one first, ChargerTestSession::join_fc): the same verdicts.
    for (const bool refuse : {false, true}) {
        Fake f; ct::Runner r(f); f.joinable = !refuse;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc3) | ct::bit(A::Qc3Plus), {ct::Unit::Qc3, ct::Unit::Qc3Plus}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 400000), true);
        CHECK_EQ(f.joins, 1);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3Plus, ct::Verdict::Pass), 5u);
    }
    using P = fc::Proto;
    for (const int shape : {0, 1, 2}) {
        const Run own = run(1, shape), shared = run(2, shape);
        CHECK_EQ(shared.v == own.v, true);
        CHECK_EQ(shared.grid == own.grid, true);   // the Results order stays as planned
        CHECK_EQ(own.joins, 0);
        if (shape == 2) CHECK_EQ(shared.ms <= own.ms, true);   // as many sessions as before: QC3B opens its own
        else CHECK_EQ(shared.ms < own.ms, true);
        if (shape == 0) {
            const std::vector<P> want = {P::Qc3, P::Qc3, P::Qc3, P::Qc3, P::Qc3, P::Qc3Plus, P::Qc3Plus, P::Qc3Plus, P::Qc3Plus, P::Qc3Plus, P::Qc3, P::Qc3, P::Qc3};
            CHECK_EQ(shared.p == want, true);
            CHECK_EQ(shared.joins, 2);
            CHECK_EQ(shared.fc_releases, own.fc_releases - 1);
        } else {
            const std::vector<P> want = {P::Qc3, P::Qc3, P::Qc3, P::Qc3, P::Qc3, P::Qc3Plus, P::Qc3Plus, P::Qc3};
            CHECK_EQ(shared.p == want, true);
            CHECK_EQ(shared.joins, shape == 1 ? 2 : 1);   // released lines: the Class B row opens its own session
        }
    }
}
// The own-release watch (kOwnReleaseCapsMs) only before a row that rides the same attach: the last unit's release before the run's
// end, or before a PD unit's detach, does not wait for an announcement that changes nothing. A unit that goes on still waits for it.
static void test_own_release_watch_only_when_the_attach_goes_on() {
    for (const bool pd_after : {false, true}) {
        Fake f; ct::Runner r(f);
        const auto o = pd_after ? with_units(ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed), {ct::Unit::Fcp, ct::Unit::Pd}) : with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        size_t last = 0;
        for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].group == ct::Group::Fcp) last = n;
        CHECK_EQ(run_until(f, r, [&] { return r.steps()[last].verdict == ct::Verdict::Pass; }, 120000), true);
        const uint32_t t = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Detach || !r.busy(); }, 60000), true);   // the session's end
        CHECK_EQ(f.in.now - t < ct::kOwnReleaseCapsMs, true);
    }
    Fake f; ct::Runner r(f); f.reannounce_after_ms = 300; f.reannounce_ms = 2000;   // the next unit rides the attach: the answer is waited out
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Qc2), {ct::Unit::Fcp, ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
    CHECK_EQ(f.attaches_legacy, 1);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
}
// A port with no CC at START that never spoke PD announces nothing after our release: no watch between two units. A port with CC, one that
// was heard, and a session that wrote an FCP level keep it.
static void test_a_port_without_cc_is_not_watched_after_our_release() {
    enum Case { NoCc, WithCc, PdHeard, FcpLevel };
    for (const Case c : {NoCc, WithCc, PdHeard, FcpLevel}) {
        Fake f; f.caps = {}; f.silent_after_rd = true; f.never_dark = true; f.in.no_cc = c != WithCc; f.step_ms = 10; ct::Runner r(f);
        const auto first = c == FcpLevel ? ct::Unit::Fcp : ct::Unit::Qc2; const auto group = c == FcpLevel ? ct::Group::Fcp : ct::Group::Qc2;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Fcp) | ct::bit(A::Qc2), {first, c == FcpLevel ? ct::Unit::Qc2 : ct::Unit::Fcp}), f.in, true), ct::Reason::None);
        size_t last = 0;
        for (size_t n = 0; n < r.steps().size(); ++n) if (r.steps()[n].group == group) last = n;
        const auto done = [&] { return r.steps()[last].verdict == ct::Verdict::Pass; };
        for (unsigned n = 0; n < 120000 && !done(); n += 10) { if (c == PdHeard && f.fc_requests == 1) f.in.pd_seen_attach = true; f.tick(r, 10); f.in.pd_seen_attach = false; }
        CHECK_EQ(done(), true);
        const uint32_t t0 = f.in.now; const int asked = f.fc_requests;
        for (unsigned n = 0; n < 60000 && f.fc_requests == asked; n += 10) f.tick(r, 10);
        CHECK_EQ(f.attaches_legacy, 1);   // the same attach
        if (c == NoCc) CHECK_EQ(f.in.now - t0 < 1000, true); else CHECK_EQ(f.in.now - t0 >= ct::kOwnReleaseCapsMs, true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        CHECK_EQ(r.state(), ct::State::Done);
    }
}
// A Deep run's UFCS session that still asks its last questions: the watch behind our release counts from the session's end, no row changes.
static void test_the_last_ufcs_questions_only_shift_the_release() {
    uint32_t took[2] = {};
    std::vector<ct::Verdict> rows[2];
    for (const int asks : {0, 1}) {
        Fake f; f.step_ms = 10; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Ufcs, ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        const auto left = [&](ct::Group g) { unsigned n = 0; for (const auto& s : r.steps()) n += s.group == g && s.verdict == ct::Verdict::Pending; return n; };
        for (unsigned n = 0; n < 200000 && left(ct::Group::Ufcs); n += 10) f.tick(r, 10);
        const uint32_t t0 = f.in.now; const int asked = f.fc_requests;
        if (asks) f.ufcs_ask_ms = 1200;
        for (unsigned n = 0; n < 60000 && f.fc_requests == asked; n += 10) f.tick(r, 10);
        took[asks] = f.in.now - t0;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        for (const auto& s : r.steps()) rows[asks].push_back(s.verdict);
    }
    std::printf("behind UFCS: %u ms, with questions %u ms\n", unsigned(took[0]), unsigned(took[1]));
    CHECK_EQ(took[1] >= took[0] + 1100 && took[1] <= took[0] + 1300, true);
    CHECK_EQ(rows[0] == rows[1], true);
}
// Which release asks: Medium the four information questions, Deep all, Light none, each once, behind the unit's last row at 5 V. A cancel
// or a release with rows still to run (the early try nobody answered) asks nothing.
static void test_ufcs_questions_wait_for_the_last_row() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 5500, 1000, 2000), ufcs_mode(2, 5500, 11000, 1000, 3000)});
    for (const auto level : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) for (const bool cancel : {false, true}) {
        Fake f; f.step_ms = 10; f.serve_caps = &caps; ct::Runner r(f); f.rn = &r;
        auto o = with_units(ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Ufcs, ct::Unit::Qc2}); o.level = level;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        if (cancel) {
            CHECK_EQ(run_until(f, r, [&] { return count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Pass) > 0; }, 100000), true);
            r.cancel(f.in);
        }
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        int asked = 0;
        for (const int n : f.ufcs_asked) asked += n;
        CHECK_EQ(!f.ufcs_asked.empty(), true);
        CHECK_EQ(asked, cancel || level == ct::Level::Light ? 0 : level == ct::Level::Deep ? int(k2::ufcs::kAsks) : int(k2::ufcs::kAsksInfo));
        if (asked) CHECK_EQ(f.ufcs_asked.back(), asked);
    }
}
// A run that ends asks nothing more: a load or the loop lock on the first or the closing 5 V row (Inline and Loop end the run), and a stop,
// a load or the loop lock while the questions go out. The Exit goes at once and once: one release behind the event, of any protocol.
static void test_a_run_that_ends_asks_a_ufcs_source_nothing() {
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 3000)});
    enum End { Load, Loop, Stop };
    enum When { FirstRow, LastRow, Asking, Qc2Row };
    for (const auto level : {ct::Level::Medium, ct::Level::Deep}) for (const When when : {FirstRow, LastRow, Asking, Qc2Row}) for (const End end : {Load, Loop, Stop}) {
        Fake f; f.step_ms = 10; f.serve_caps = &caps; f.ufcs_ask_for = 2000; ct::Runner r(f); f.rn = &r;
        auto o = when == Qc2Row ? with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}) : with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}); o.level = level;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const auto live = [&] {
            if (when == Asking) return f.ufcs_ask_ms && f.in.fc_exiting && f.in.now - f.fc_released_at >= 200;
            if (f.protocols.empty() || r.state() != ct::State::Holding || f.in.vbus_mv != 5000) return false;
            return when != LastRow || !count_unit_verdict(r, ct::Unit::Ufcs, ct::Verdict::Pending);
        };
        for (unsigned n = 0; n < 200000 && !live(); n += 10) f.tick(r, 10);   // a 5 V row is held less than run_until's step
        CHECK_EQ(live(), true);
        const int before = f.fc_releases; const size_t asked = f.ufcs_asked.size(); const uint32_t at = f.in.now;
        if (end == Stop) r.cancel(f.in); else if (end == Load) f.in.inline_load = true; else f.in.loop_lock = true;
        for (int i = 0; i < 100; i++) f.tick(r, 10);
        CHECK_EQ(f.fc_releases - before, 1);
        for (size_t i = asked; i < f.ufcs_asked.size(); i++) CHECK_EQ(f.ufcs_asked[i], 0);
        f.in.inline_load = f.in.loop_lock = false;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 20000), true);
        CHECK_EQ(f.in.now - at <= 1700, true);   // the 1 s above, 0.5 s of steady 5 V
        CHECK_EQ(int(r.reason()), int(end == Stop ? ct::Reason::Cancelled : end == Load ? ct::Reason::Inline : ct::Reason::Loop));
    }
}
// The source is lost behind a last question: the K2's bus reset cuts its output (1.44 s, Anker A120M, 2026-12-30) from cut_ms after the
// session is over. No UFCS row changes, and the QC2 unit waits for VBUS and then as long as behind any port restart. Both with the
// release watched (own_rel_) and, behind an FCP unit whose release brought no announcement, not watched.
static void test_a_source_lost_on_the_last_questions_costs_no_row() {
    const auto low = ufcs_caps_of({ufcs_mode(1, 3400, 5500, 1000, 2000)});   // no level above 5.5 V: the release holds 5 V for no time of its own
    for (const bool watched : {true, false}) for (const auto* modes : {static_cast<const decltype(low)*>(nullptr), &low}) {
        std::vector<ct::Verdict> rows[2];
        for (const int cut_ms : {-1, 0, 20, 100, 300}) {
            Fake f; f.serve_caps = modes; f.step_ms = 10; f.port_boot_ms = 1200; f.restart_dark_ms = 1440; ct::Runner r(f); f.rn = &r;
            f.ufcs_ask_for = 300; f.ufcs_cut_ms = cut_ms;
            const auto o = watched ? with_units(ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Ufcs, ct::Unit::Qc2})
                                   : with_units(ct::bit(A::Fcp) | ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Fcp, ct::Unit::Ufcs, ct::Unit::Qc2});
            CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
            CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
            const uint32_t over = f.ufcs_over_at;
            CHECK_EQ(over != 0, true);
            std::printf("lost on the last question: watched %d low %d cut +%d: QC2 %u ms behind it, VBUS back %d\n", watched, modes != nullptr, cut_ms,
                        unsigned([&] { for (const uint32_t t : f.fc_times) if (t > over) return t - over; return 0u; }()), int(f.port_back_at) - int(over));
            CHECK_EQ(r.state(), ct::State::Done);
            CHECK_EQ(f.boot_refused, 0);
            auto& v = rows[cut_ms >= 0]; v.clear();
            for (const auto& s : r.steps()) v.push_back(s.verdict);
            if (cut_ms < 0) { rows[1] = v; continue; }
            CHECK_EQ(rows[0] == v, true);
            uint32_t first = 0;
            for (const uint32_t t : f.fc_times) if (t > over) { first = t; break; }
            CHECK_EQ(first >= f.port_back_at + ct::kLegacySteadyMs + ct::kLegacyFirstWaitMs, true);
        }
    }
}
// The per-unit time split: each unit's busy ms add up to the run's (the [CT] line at the end prints them).
static void test_unit_time_split_adds_up_to_the_run() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Fcp), {ct::Unit::Qc2, ct::Unit::Fcp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 300000), true);
    const uint32_t total = f.in.now - t0;
    const uint32_t qc2 = r.unit_time_ms(ct::Unit::Qc2), fcp = r.unit_time_ms(ct::Unit::Fcp);
    CHECK_EQ(qc2 > 1000, true);
    CHECK_EQ(fcp > 1000, true);
    CHECK_EQ(r.unit_time_ms(ct::Unit::Scp), 0u);
    CHECK_EQ(qc2 + fcp <= total, true);
    CHECK_EQ(total - (qc2 + fcp) < 1000, true);   // what is left is the Verify 5V settle before the first unit
    Fake g; g.in.now = f.in.now; CHECK_EQ(r.start(g.caps, o, g.in, true), ct::Reason::None);   // a new run counts from zero
    CHECK_EQ(r.unit_time_ms(ct::Unit::Qc2), 0u);
}
// A charger that keeps PD alive (re-sends its caps for ever): one longer retry, then every row of the unit is "blocked by PD"
// and the next unit still gets its own attach.
static void test_legacy_attach_that_never_falls_back_is_blocked_by_pd() {
    Fake f; ct::Runner r(f);
    wait_quiet();
    f.stays_pd = true;
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 400000), true);
    CHECK_EQ(f.in.now - t0 >= ct::kLegacyGiveUpMs + ct::kLegacyRetryMs, true);   // the retry really waited the longer time
    CHECK_EQ(f.fc_requests, 0);
    const auto qc2 = count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::BlockedByPd, false);
    CHECK_EQ(qc2 > 0, true);
    CHECK_EQ(qc2, count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip));
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Skip, ct::Reason::BlockedByPd, false) > 0, true);
    CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::StayedPd);
    // Qc2: attach, give up, detach, retry attach; Qc3 got its own attach (the retry after a first block is shorter).
    CHECK_EQ(f.attaches_legacy >= 3, true);
    CHECK_EQ(f.detaches >= 4, true);
}
// Dark covers the handover's earlier finding only while no attach comes up: a charger that proves alive gets it back.
static void test_a_dark_legacy_exit_keeps_the_earlier_handover_outcome() {
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd});
    const auto dark_then_alive = [](Fake& f, ct::Runner& r, ct::HandoverOutcome before) {
        CHECK_EQ(run_until(f, r, [&] { return f.holds_pd == 1; }, 400000), true);   // QC3's legacy exit
        CHECK_EQ(r.handover().outcome, before);
        f.tick(r, 2500);
        f.source_hard_reset();
        CHECK_EQ(run_until(f, r, [&] { return r.handover().outcome == ct::HandoverOutcome::Dark; }, 20000), true);
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 600000), true);
        CHECK_EQ(r.handover().outcome, before);
    };
    {   // PD stayed up through the QC2 unit
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 7600; ct::Runner r(f);
        wait_quiet();
        f.stays_pd = true;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 3; }, 400000), true);
        f.stays_pd = false;
        dark_then_alive(f, r, ct::HandoverOutcome::StayedPd);
    }
    {   // the K2 rebooted in the QC2 handover once too often
        Fake p; ct::Runner plan(p);
        CHECK_EQ(plan.start(p.caps, o, p.in, true), ct::Reason::None);
        const std::vector<ct::Step> rows(plan.steps().begin(), plan.steps().end());
        Fake f; f.step_ms = 10; f.contract_delay_ms = 60000; f.reset_dark_ms = 7600; ct::Runner r(f);
        r.restore(o, plan.evidence(), 1, rows, ct::Phase::Handover, 0, 0, size_t(ct::Unit::Qc2), uint8_t(ct::kRebootBudget - 1), false);
        CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::Reboot);
        CHECK_EQ(r.resume(f.in, true), ct::Reason::None);
        dark_then_alive(f, r, ct::HandoverOutcome::Reboot);
    }
}
// User 2026-11-29: a VOOC-family / VIVO unit on a source that speaks PD gives up after one window, no longer retry.
static void test_bbk_unit_on_a_pd_source_gives_up_quick() {
    for (const auto u : {ct::Unit::Vooc, ct::Unit::Vivo}) {
        Fake f; ct::Runner r(f);
        wait_quiet();
        f.stays_pd = true;
        const auto o = with_units(ct::bit(u == ct::Unit::Vooc ? A::Vooc : A::Vivo), {u});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 400000), true);
        CHECK_EQ(f.in.now - t0 < ct::kLegacyGiveUpMs + ct::kLegacyRetryMs / 2, true);
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Skip, ct::Reason::BlockedByPd, false) > 0, true);
        CHECK_EQ(f.attaches_legacy, 1);   // no second attach
    }
}
// User 2026-11-29: the first VOOC-family unit blocked by PD on a PD source skips the family's other units with it (one wait, not three);
// VIVO is not in the family and still gets its own attach.
static void test_vooc_family_blocked_once_skips_the_rest() {
    Fake f; ct::Runner r(f);
    wait_quiet();
    f.stays_pd = true;
    const auto o = with_units(ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) | ct::bit(A::Vivo),
                              {ct::Unit::Vooc, ct::Unit::SuperVooc, ct::Unit::SuperVooc65, ct::Unit::Vivo});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 400000), true);
    for (const auto u : {ct::Unit::Vooc, ct::Unit::SuperVooc, ct::Unit::SuperVooc65, ct::Unit::Vivo})
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Skip, ct::Reason::BlockedByPd, false) > 0, true);
    CHECK_EQ(f.attaches_legacy, 2);                                       // VOOC's and VIVO's
    CHECK_EQ(f.in.now - t0 < 2 * ct::kLegacyGiveUpMs + 10000, true);
}
// User 2026-11-29: the VOOC and VIVO rows run only on OPPO / OnePlus / vivo chargers. A known VID outside them skips the rows at
// the plan, nothing asked; an unknown VID, a BBK VID or the OPPO SVID on the wire keeps them. Other units never follow the VID.
static void test_bbk_rows_follow_the_vid() {
    const auto o = with_units(ct::bit(A::Vooc) | ct::bit(A::Vivo) | ct::bit(A::Qc2), {ct::Unit::Vooc, ct::Unit::Vivo, ct::Unit::Qc2});
    for (const uint16_t vid : {uint16_t(0x2717), uint16_t(0x22D9), uint16_t(0x2A70), uint16_t(0x2D95), uint16_t(0)}) {
        Fake f; ct::Runner r(f); f.in.src_vid = vid;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const bool gated = vid == 0x2717;
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Skip, ct::Reason::NotBbk, false) > 0, gated);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Vivo, ct::Verdict::Skip, ct::Reason::NotBbk, false) > 0, gated);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::NotBbk, false), 0u);
    }
    Fake f; ct::Runner r(f); f.in.src_vid = 0x2717; f.in.pd.oppo_svid = true;
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Vooc, ct::Verdict::Skip, ct::Reason::NotBbk, false), 0u);
}
// The same charger that lets go of PD during the longer retry: the unit runs normally.
static void test_legacy_retry_that_falls_back_runs_the_unit() {
    Fake f; ct::Runner r(f);
    wait_quiet();
    f.stays_pd = true;
    const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 2; }, 100000), true);
    f.stays_pd = false;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::BlockedByPd, false), 0u);
    CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);
}
// A source with a CJ21-style give-up (hard-reset cycles before it disables PD) is waited out within the first window.
static void test_legacy_attach_waits_out_hard_reset_cycles() {
    Fake f; ct::Runner r(f);
    f.give_up_ms = 12000;
    const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.attaches_legacy, 1);   // no retry needed
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(r.handover().outcome, ct::HandoverOutcome::FellBack);
}
// A source that goes quiet in the PD-silent attach and then revives PD on its own: it Hard Resets (VBUS leaves vSafe5V on its own,
// sagging through 3 V or all the way dark) and announces its caps again. That sag is the source's, not an unsafe release: the Baseline
// waits for the output, the caps that follow end the unit as PD-active, the next legacy unit meets the same PD (blocked), and the
// Pd unit still runs. The run is Done, never Unsafe (GaN3 65W, 2026-11-08: "unsafe (5V release failed)" before any row ran).
static void test_silent_attach_source_that_revives_pd_does_not_go_unsafe() {
    for (const uint32_t dark_ms : {600u, 1500u}) {   // how long VBUS sags to 3 V and the list stays dark
        Fake f; ct::Runner r(f); f.reset_dark_ms = dark_ms;
        wait_quiet();
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.handed && r.state() == ct::State::Baseline && r.unit() == ct::Unit::Qc2; }, 60000), true);
        f.chatter_until = f.in.now + 1000000;   // from here on the source sends caps again, in every PD-silent attach
        f.reset_at = f.in.now + 100;            // its Hard Reset, 100 ms into the Baseline
        bool unsafe = false;
        for (unsigned n = 0; n < 4000 && r.state() != ct::State::Done; ++n) {
            f.tick(r, 100);
            unsafe = unsafe || r.state() == ct::State::Unsafe;
        }
        CHECK_EQ(unsafe, false);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::PdActive, false) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Skip, ct::Reason::BlockedByPd, false) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(f.fc_requests, 0);
    }
}
// pattern silent-sink-output-off (GaN3 65W A2412-65CC, 2026-11-08): the source switches its output off when the sink stays silent on
// PD in a PD-silent attach, and only a PD attach brings it back. VBUS gone past the Baseline's adopt window before any legacy row
// ran is the charger's answer "PD only", not a lost or unsafe source: every legacy unit of the run is skipped as PdOnly (the later
// ones without another silent attach), the sink comes back as a PD attach and the Pd unit passes. Done, never Unsafe.
static void test_silent_sink_output_off_skips_legacy_units_and_runs_pd() {
    const std::array<std::array<ct::Unit, 3>, 2> orders = {{{ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd}, {ct::Unit::Pd, ct::Unit::Qc2, ct::Unit::Qc3}}};
    for (const auto& order : orders) {
        Fake f; ct::Runner r(f); f.silent_off_ms = 3600;   // the attach is verified quiet at ~3 s: the output goes off in the first Baseline, before its handshake
        wait_quiet();
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {order[0], order[1], order[2]});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        bool unsafe = false;
        for (unsigned n = 0; n < 4000 && r.state() != ct::State::Done && r.state() != ct::State::Stopped; ++n) {
            f.tick(r, 100);
            unsafe = unsafe || r.state() == ct::State::Unsafe;
        }
        CHECK_EQ(unsafe, false);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::PdOnly, false) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Skip, ct::Reason::PdOnly, false) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::Lost, false), 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(f.attaches_legacy, 1);   // the second legacy unit meets no second silent attach
        CHECK_EQ(seq_of(f).back(), 'D');  // the run ends detached: no attach after it
        CHECK_EQ(f.fc_requests, 0);
    }
}
// The ride-out is bounded: VBUS that stays under vSafe5V past the adopt window ends the run (Unsafe, which then clears as Stopped once
// VBUS has stayed under vSafe5V for kUnsafeGoneMs: nothing elevated is left), and VBUS above vSafe5V never waits and never clears.
static void test_silent_baseline_sag_that_never_returns_is_still_unsafe() {
    for (const int mv : {3000, 7000}) {
        Fake f; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.handed && r.state() == ct::State::Baseline && r.unit() == ct::Unit::Qc2; }, 60000), true);
        f.in.vbus_mv = mv;
        f.tick(r, 300);
        CHECK_EQ(r.state() == ct::State::Unsafe, mv == 7000);   // 7 V: at once; 3 V: not yet, the window is open
        bool was_unsafe = false;
        for (uint32_t t = 0; t < ct::kRecoverMs + 1000; t += 100) { f.tick(r, 100); was_unsafe = was_unsafe || r.state() == ct::State::Unsafe; }   // bounded by kRecoverMs from the Baseline's start
        CHECK_EQ(was_unsafe, true);
        if (mv == 7000) CHECK_EQ(int(r.state()), int(ct::State::Unsafe));
        else {
            f.tick(r, ct::kUnsafeGoneMs + 500);   // 3 V holds nothing elevated: the run stops, no unplug asked for ever
            CHECK_EQ(int(r.state()), int(ct::State::Stopped));
        }
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass), 0u);
    }
}
// Runs a Qc2 -> Qc3 -> Pd order until the second legacy unit's Baseline: a legacy row of the run (Qc2's) has a verdict, none of the
// Qc3 unit's own has run.
static bool run_to_second_legacy_baseline(Fake& f, ct::Runner& r) {
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd});
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 1);   // QC3 in a session of its own: one that joins QC2's has no Baseline
    const bool there = r.start(f.caps, o, f.in, true) == ct::Reason::None &&
                       run_until(f, r, [&] { return f.handed && r.state() == ct::State::Baseline && r.unit() == ct::Unit::Qc3; }, 120000);
    ct::legacy_tune_reset();
    return there && count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0;
}
// OnePlus 120 W SUPERVOOC brick on USB-C, 2026-11-11: the vendor units ran in the PD-silent
// attach; at the next unit's Baseline the source took its Rp and its output away (VBUS 4.08 V, then bleeding down, no current, the
// session changed). That is the source's own cut, not an elevated source. The Baseline only ever waited that out before the first
// legacy row of the RUN: the earlier units' rows switched the wait off ("UNSAFE: unplug source / 5V release failed", every later unit
// skipped). The window belongs to the unit: this unit has run nothing, so the cut ends the unit as a lost source and the next unit
// gets its own attach.
static void test_later_unit_output_cut_in_its_baseline_is_a_lost_unit_not_unsafe() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(run_to_second_legacy_baseline(f, r), true);   // the cut comes at once: QC2's 12 V settle spent the unit gap
    CHECK_EQ(int(r.state()), int(ct::State::Baseline));
    f.in.pd_quiet_ms = 1000000;   // the session reading stays unchanged, as on hardware (the Rp is not seen as a new attach)
    bool unsafe = false; uint32_t cut_t = 0;
    for (unsigned n = 0; n < 6000 && r.state() != ct::State::Done && r.state() != ct::State::Stopped; ++n) {
        if (r.unit() == ct::Unit::Qc3 && r.state() != ct::State::Detach) {   // 4.08 V, bleeding to 0.6 V over ~6 s
            cut_t += 100;
            f.in.vbus_mv = std::max(600, 4080 - int(cut_t) * 58 / 100);
        }
        f.tick(r, 100);
        unsafe = unsafe || r.state() == ct::State::Unsafe;
    }
    CHECK_EQ(unsafe, false);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Skip, ct::Reason::Lost, false) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Skip, ct::Reason::Release, false), 0u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);   // what ran before stays
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);    // the next unit got its own attach
}
// What stays: a later unit's Baseline that finds VBUS ABOVE vSafe5V is an elevated source (Unsafe at once), and VBUS that sits under
// vSafe5V for good (a decay that stops at 3 V) still ends the run Unsafe -> Stopped after the window, as for the first unit.
static void test_later_unit_elevated_or_stuck_baseline_still_ends_unsafe() {
    for (const int mv : {3000, 7000}) {
        Fake f; ct::Runner r(f);
        CHECK_EQ(run_to_second_legacy_baseline(f, r), true);
        f.in.vbus_mv = mv;
        f.tick(r, 300);
        CHECK_EQ(r.state() == ct::State::Unsafe, mv == 7000);
        bool was_unsafe = false;
        for (uint32_t t = 0; t < ct::kRecoverMs + 1000; t += 100) { f.tick(r, 100); was_unsafe = was_unsafe || r.state() == ct::State::Unsafe; }
        CHECK_EQ(was_unsafe, true);
        if (mv == 7000) CHECK_EQ(int(r.state()), int(ct::State::Unsafe));
        else {
            f.tick(r, ct::kUnsafeGoneMs + 500);
            CHECK_EQ(int(r.state()), int(ct::State::Stopped));
        }
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass), 0u);
    }
}
// pattern usb-a-never-dark: START on a port with no CC and VBUS already up (no Rp, no Rd of ours): the first detach is the short one
// instead of waiting kDetachDarkMs for an output that never goes dark.
static void test_start_on_a_port_without_cc_detaches_quickly() {
    for (const bool no_cc : {false, true}) {
        Fake f; ct::Runner r(f);
        f.never_dark = true; f.in.no_cc = no_cc; f.caps.active_cc = 0;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 30000), true);
        const uint32_t took = f.in.now - t0;
        if (no_cc) CHECK_EQ(took < ct::kDetachQuickMs + 1000, true);
        else CHECK_EQ(took >= ct::kDetachDarkMs, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    }
}
// pattern usb-a-never-dark: Rp present (A-to-C cable), no caps ever heard, VBUS steady at 5 V after the Rd off: the first detach is the
// short one too. A source that sags (a slow C charger) or one that listed PD keeps the long wait.
// A USB-A port (VBUS up, no Rp, no Rd of the K2's at START) keeps its output whatever the Rd does: neither the first detach nor the run's last
// one waits for a dark line. Everything that says otherwise keeps the wait.
static void test_a_port_without_cc_waits_for_no_dark() {
    enum Case { UsbA, RdOn, PdFrame, Dip, Sags };
    for (const Case c : {UsbA, RdOn, PdFrame, Dip, Sags}) {
        Fake f; f.caps = {}; f.silent_after_rd = true; f.never_dark = true; f.in.no_cc = true; f.in.rd_off = c != RdOn;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.detaches == 1; }, 5000), true);
        if (c == Sags) { f.in.vbus_mv = 4500; f.tick(r, 100); f.in.vbus_mv = 5000; }
        uint32_t t0 = f.detach_times.back();
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 30000), true);
        const uint32_t first = f.in.now - t0;
        if (c == RdOn || c == Sags) CHECK_EQ(first >= ct::kDetachQuickMs, true); else CHECK_EQ(first <= 200, true);
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests == 1; }, 30000), true);
        if (c == PdFrame) f.in.pd_seen_attach = true;
        if (c == Dip) { f.in.vbus_mv = 4600; f.tick(r, 100); f.in.vbus_mv = 5000; }
        f.tick(r, 100); f.in.pd_seen_attach = false;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy(); }, 200000), true);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.detaches, 2); CHECK_EQ(f.rd_on, false);   // the detach itself stays: the Rd is off, D+/D- are let go
        const uint32_t last = f.in.now - f.detach_times.back();
        if (c == UsbA || c == RdOn) CHECK_EQ(last <= 200, true); else CHECK_EQ(last >= ct::kDetachQuickMs, true);
    }
    // Between two units the wait stays: the Pd attach has to be a new one.
    Fake f; f.caps = {}; f.silent_after_rd = true; f.never_dark = true; f.in.no_cc = f.in.rd_off = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed), {ct::Unit::Pd, ct::Unit::Fcp}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.detaches == 2; }, 100000), true);
    const uint32_t t0 = f.detach_times.back();
    CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 30000), true);
    CHECK_EQ(f.in.now - t0 >= ct::kDetachQuickMs, true);
}
static void test_first_detach_on_an_always_on_port_without_pd_is_short() {
    for (const int arm : {0, 1, 2}) {   // 0 always on, no caps; 1 VBUS sags for 4 s (a slow charger); 2 always on but PD was listed
        Fake f; ct::Runner r(f);
        f.caps.active_cc = 1; f.caps.valid = arm == 2; f.never_dark = arm != 1; f.dark_ms = 4000;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 30000), true);
        const uint32_t took = f.in.now - t0;
        if (arm == 0) { CHECK_EQ(took < ct::kDetachQuickMs + 1000, true); printf("first detach, always-on port without PD: %u ms (was at least %u ms)\n", unsigned(took), unsigned(ct::kDetachDarkMs)); }
        else if (arm == 1) CHECK_EQ(took >= 4000u, true);
        else CHECK_EQ(took >= ct::kDetachDarkMs, true);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
    }
}
// pattern release-leaves-vbus-up: a D+/D- release after a high level (QC2 Class B at 12 V) that leaves VBUS up is answered with an
// Rd off (the source returns to 5 V on a detach) before the run is called unsafe. A port that stays up through the Rd off is unsafe.
static void test_release_that_leaves_vbus_up_falls_back_to_an_rd_off() {
    for (const int arm : {0, 1, 2, 3}) {   // 0 falls back, 1 the port stays up, 2 two units, 3 an inline load (the fallback never cuts it)
        Fake f; ct::Runner r(f);
        f.never_dark = arm == 1;
        const auto o = arm == 2 ? with_units(ct::bit(A::Qc2) | ct::bit(A::Fcp), {ct::Unit::Qc2, ct::Unit::Fcp})
                                : with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.release_ok = false;   // the D+/D- release does not bring VBUS down
        if (arm == 3) { CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= 1; }, 100000), true); f.in.inline_load = true; }
        CHECK_EQ(run_until(f, r, [&] { return !r.busy() || r.state() == ct::State::Unsafe; }, 300000), true);
        if (arm == 1 || arm == 3) {
            CHECK_EQ(int(r.state()), int(ct::State::Unsafe));
            CHECK_EQ(int(r.reason()), int(ct::Reason::Release));
            CHECK_EQ(f.detaches, arm == 1 ? 2 : 1);   // arm 1 tried the Rd off once; the inline load was never cut
            CHECK_EQ(f.attaches_pd >= (arm == 1 ? 1 : 0), true);   // Rd is given back
        } else {
            CHECK_EQ(int(r.state()), int(ct::State::Done));
            CHECK_EQ(f.detaches, arm == 2 ? 3 : 2);   // each unit's own detach (the second unit follows the fallback's) plus the fallbacks
            CHECK_EQ(f.attaches_legacy, arm == 2 ? 2 : 1);
            CHECK_EQ(f.seq.back(), 'D');   // the run ends detached, no attach (the unit detach already gave the PD policy back)
            for (const auto& s : r.steps()) CHECK_EQ(int(s.reason) == int(ct::Reason::Release), false);
        }
    }
}
// A release that leaves the output under vSafe5V with the source still on it (a QC3 charger stayed at 3.8 V after the 0 V D+/D-
// reset) takes the same Rd off: the run goes on. A port that is dark, or on a 2 V standby, stays a lost source.
static void test_release_that_leaves_vbus_under_5v_falls_back_to_an_rd_off() {
    for (const int mv : {3000, 3806, 4700, 2999, 0}) {
        Fake f; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Fcp), {ct::Unit::Qc2, ct::Unit::Fcp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.release_ok = false;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_releases >= 1; }, 100000), true);
        f.in.vbus_mv = mv; f.in.fc_state = k2::fc::State::Idle; f.release_ok = true;
        CHECK_EQ(run_until(f, r, [&] { return !r.busy() || r.state() == ct::State::Unsafe; }, 300000), true);
        const bool left_up = mv >= 3000;
        CHECK_EQ(int(r.state()), int(left_up ? ct::State::Done : ct::State::Stopped));
        CHECK_EQ(int(r.reason() == ct::Reason::Lost), int(!left_up));
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pass, ct::Reason::None, false) > 0, left_up);
    }
}
// pattern rp-without-vbus (a charger's top C port): Rp is on the line but VBUS does not come after the Rd. The Rd is cycled
// kLegacyNoVbusMs into the attach, not after kLegacyGiveUpMs. Without an Rp (a dead port) the 20 s wait stays.
static void test_legacy_attach_with_rp_but_no_vbus_cycles_rd_early() {
    for (const bool rp : {true, false}) {
        Fake f; ct::Runner r(f);
        f.no_vbus_after_rd = true; f.caps.active_cc = rp ? 1 : 0;
        const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.attaches_legacy == 1; }, 30000), true);
        const uint32_t t1 = f.in.now;
        const bool again = run_until(f, r, [&] { return f.attaches_legacy == 2; }, 30000);
        CHECK_EQ(again, true);
        const uint32_t gap = f.in.now - t1;
        if (rp) CHECK_EQ(gap < ct::kLegacyNoVbusMs + ct::kDetachDarkMs, true);
        else CHECK_EQ(gap >= ct::kLegacyGiveUpMs, true);
        f.no_vbus_after_rd = false;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    }
}
// A Pd unit whose attach never brings VBUS or the source list back fails its rows with NoReattach; the run still ends. A
// source that is back with its list but has not yet granted the 5 V contract is not a failure: the rows go on.
static void test_pd_attach_without_vbus_or_caps_is_no_reattach() {
    for (int mode = 0; mode < 3; ++mode) {
        Fake f; ct::Runner r(f);
        if (mode == 0) f.no_vbus_after_rd = true;
        if (mode == 1) f.silent_after_rd = true;
        if (mode == 2) f.no_contract = true;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
        unsigned noreattach = 0;
        for (const auto& s : r.steps()) {
            CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
            if (s.reason == ct::Reason::NoReattach) {
                ++noreattach;
                // a genuine NoReattach records the live VBUS at the fail (5000 with a silent source, 0 when the
                // source never brought VBUS up), not a clamped 0
                CHECK_EQ(s.measured_mv, mode == 0 ? 0u : 5000u);
            }
        }
        if (mode < 2) { CHECK_EQ(noreattach > 0, true); CHECK_EQ(f.pd_requests, 0); }
        else { CHECK_EQ(noreattach, 0u); CHECK_EQ(f.pd_requests > 0, true); }
        CHECK_EQ(f.rd_on, false);   // the run ends detached: the Rd stays off
    }
}
// Reason::WrongVoltage (#43, after Withdrawn): a 5 V contract (PS_RDY at PDO 1) held at the wrong voltage
// on VBUS when kAttachContractMs runs out (pattern shared-bus-split).
constexpr ct::Reason kWrongVoltage = ct::Reason::WrongVoltage;
// pattern shared-bus-split (2026-11-09): the attach's 5 V contract is granted
// (PS_RDY at PDO 1) but the source holds 7.6 V on VBUS the whole time (the other output's PPS level),
// decaying to 1.63 V before the timeout. When kAttachContractMs runs out the unit's rows must fail with
// WrongVoltage and the HIGHEST VBUS seen during the wait (7600), not the reading at the timeout (1633).
// Today they fail NoReattach with 1633 (red).
static void test_pd_attach_5v_contract_held_at_wrong_voltage_fails_wrong_voltage() {
    Fake f; ct::Runner r(f);
    f.attach_wrong_mv = 7600; f.wrong_decay_rel = 2000; f.wrong_decay_mv = 1633;
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    unsigned wrong = 0;
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
        if (s.group != ct::Group::Pd) continue;
        CHECK_EQ(s.verdict, ct::Verdict::Fail);
        CHECK_EQ(s.reason, kWrongVoltage);
        CHECK_EQ(s.measured_mv, 7600u);   // the highest of the wait, not the 1633 read at the timeout
        ++wrong;
    }
    CHECK_EQ(wrong > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
}
// The streamB2 replay (2026-11-09): the attach's 5 V contract is
// granted at 7.6 V (PS_RDY at PDO 1, the other output's PPS level) and ~2 s into the 3 s kAttachContractMs wait
// the splitter cuts VBUS and Rp and never comes back. PS_RDY was SEEN during the wait, so the rows must fail
// WrongVoltage with the highest VBUS of the wait (7600) - not NoReattach. Today the teardown wins: the Rp-restart
// re-arms the wait, the contract is gone at the timeout, and the rows fail NoReattach (red).
static void test_pd_attach_5v_contract_then_rp_cut_before_timeout_fails_wrong_voltage() {
    Fake f; ct::Runner r(f);
    f.attach_wrong_mv = 7600;   // the contract lands at 7.6 V
    f.rp_drop_rel = 2700;       // VBUS+Rp cut 2 s into the 3 s wait (the caps arrived at back_ms 700)
    // rp_back_rel = 0: the source never comes back
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    unsigned wrong = 0;
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
        if (s.group != ct::Group::Pd) continue;
        CHECK_EQ(s.verdict, ct::Verdict::Fail);
        CHECK_EQ(s.reason, kWrongVoltage);
        CHECK_EQ(s.measured_mv, 7600u);   // the highest of the wait, latched before the cut
        ++wrong;
    }
    CHECK_EQ(wrong > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
}
// pattern ra-on-the-cable-cc (Xiaomi 120W USB-A, 2026-12-17): a Pd attach under the Ra hears nothing; the session drops the identity
// ~1.5 s in and the source answers the plain Rd ~1.1 s later, past the 2 s caps wait. The wait starts again at the drop, so the unit
// runs; without the drop it still fails NoReattach. VBUS stays up throughout (an A port).
static void test_a_one_wire_cable_restarts_the_pd_attach_wait() {
    for (const bool one_wire : {false, true}) {
        Fake f; ct::Runner r(f);
        f.never_dark = true;
        const auto list = f.caps;
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        bool given = false;
        CHECK_EQ(run_until(f, r, [&] {
            if (f.attaches_pd >= 1 && f.rd_on && !given) {
                const uint32_t t = f.in.now - f.rd_on_at;
                if (one_wire && t >= 1500) f.in.one_wire = true;
                if (t >= 2600) {
                    given = true; f.caps = list; f.caps.valid = true; f.caps.active_cc = 1; ++f.in.caps_rx;
                    f.in.pd.state = pd::SinkState::Ready; f.in.pd.result = pd::SinkResult::Ok; f.in.pd.mv = 5000; f.in.pd.pos = 1;
                }
            }
            return r.state() == ct::State::Done;
        }, 200000), true);
        CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach) > 0, !one_wire);
    }
}
// No caps at all after the attach: still NoReattach ("no PD after re-attach"), never WrongVoltage - a contract
// that was never granted cannot hold a wrong voltage.
static void test_pd_attach_without_any_caps_stays_no_reattach() {
    Fake f; ct::Runner r(f);
    f.silent_after_rd = true;   // the source answers the Rd with VBUS but never announces a list
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach) > 0, true);
    CHECK_EQ(count_reason_all(r, kWrongVoltage), 0u);
}
// pattern slow-rp-wake: during the attach wait the source's Rp drops (caps gone, no active CC, VBUS dark)
// 1.5 s after the caps and its standby pull-up brings fresh caps back 3.2 s after the caps - past
// kAttachContractMs (3000 ms) from the first caps. The wait restarts once at the drop, so the unit runs.
// Today the timer runs on and the unit fails NoReattach at 3.0 s (red).
static void test_pd_attach_rp_drop_restarts_the_wait_once() {
    Fake f; ct::Runner r(f);
    f.no_contract = true;      // the 5 V contract is still being negotiated when the Rp drops
    f.rp_drop_rel = 2200;      // 1.5 s after the caps (back_ms 700 + 1500)
    f.rp_back_rel = 3900;      // 3.2 s after the caps
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
    CHECK_EQ(count_reason_all(r, kWrongVoltage), 0u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);   // the unit ran
}
// (B5, pattern shared-bus-split; the streamB2 replay values of 2026-11-09 - PS_RDY at PDO 1
// with VBUS held at 7600 - and the B5 run of 2026-11-10, VBUS 8470): with a live PDO 1 contract and
// VBUS outside vSafe5V, START's preflight refuses WrongVoltage, and the refusal's log line names the measured level
// ("VBUS 8.5 V on a 5 V contract (shared bus)") - not Release with a bare mV. Without the contract (a source holding
// 7.6 V with no PD) it stays Release, and a safe 5 V under the contract runs.
static void test_preflight_pdo1_contract_at_wrong_voltage_refuses_wrong_voltage() {
    Fake f;
    f.in.vbus_mv = 7600;   // streamB2 replay: the PDO 1 contract is granted, VBUS stays at 7.6 V
    f.in.pd.state = pd::SinkState::Ready; f.in.pd.pos = 1; f.in.pd.mv = 5000;
    const auto pv = ct::Runner::preview(f.caps, kPd, f.in);
    CHECK_EQ(pv.refusal, ct::Reason::WrongVoltage);
    CHECK_EQ(pv.refusal_mv, 7600u);   // the measured level rides with the refusal (the card/summary records it)
    {   // the recorded refusal: the remote summary reads reason(), the log line names the level
        ct::Runner r(f);
        g_stub.log_text.clear();
        r.note_preflight_refusal(pv.refusal, 7600);
        CHECK_EQ(r.reason(), ct::Reason::WrongVoltage);
        CHECK_EQ(r.refusal_mv(), 7600u);
        CHECK_EQ(g_stub.log_text.find("[TEST] preflight refused: VBUS 7.6 V on a 5 V contract (shared bus)") != std::string::npos, true);
        char buf[32];
        CHECK_EQ(ct::refusal_footer_text(ct::Reason::WrongVoltage, 8470, buf), 27u);   // the B5 run's 8.47 V reads 8.5 V
        CHECK_STR(buf, "VBUS 8.5 V on a 5V contract");
        CHECK_EQ(ct::refusal_footer_text(ct::Reason::WrongVoltage, 8960, buf), 27u);   // rounds up across the volt: 9.0 V, not 8.0 V
        CHECK_STR(buf, "VBUS 9.0 V on a 5V contract");
    }
    {   // no contract at the same voltage: a source with no PD at 7.6 V is a plain unsafe VBUS
        Fake f2; f2.in.vbus_mv = 7600;
        const auto pv2 = ct::Runner::preview(f2.caps, kPd, f2.in);
        CHECK_EQ(pv2.refusal, ct::Reason::Release);
        CHECK_EQ(pv2.refusal_mv, 7600u);
    }
    {   // a safe 5 V under the PDO 1 contract: nothing to refuse
        Fake f3; f3.in.vbus_mv = 5000;
        f3.in.pd.state = pd::SinkState::Ready; f3.in.pd.pos = 1; f3.in.pd.mv = 5000;
        CHECK_EQ(ct::Runner::preview(f3.caps, kPd, f3.in).refusal, ct::Reason::None);
    }
}
// The PD plan comes from the list the first attach hears, not from START's.
static void test_pd_plan_comes_from_the_first_attach() {
    Fake f; ct::Runner r(f);
    const pd::SourceCaps full = f.caps;
    f.caps.num_pdos = 2;   // what the charger announces from now on: 5 V and 9 V only
    const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Qc2, ct::Unit::Pd});
    CHECK_EQ(r.start(full, o, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned fixed = 0;
    for (const auto& s : r.steps()) fixed += s.algorithm == A::Pd3Fixed && s.verdict != ct::Verdict::Skip;
    CHECK_EQ(fixed, 2u);
}
// A source that is gone for good ends the run as lost: the units behind it never start and no row is left pending.
static void test_source_gone_in_a_unit_skips_the_remaining_units() {
    Fake f; ct::Runner r(f);
    f.drop_at = 1; f.gone = true;   // the first handshake kills the source for good
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Afc), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Afc});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(f.attaches_legacy, 1);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass), 0u);
    CHECK_EQ(count_reason(r, ct::Group::Qc3, ct::Reason::Lost) > 0, true);
    CHECK_EQ(count_reason(r, ct::Group::Afc, ct::Reason::Lost) > 0, true);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pending || s.verdict == ct::Verdict::Running, false);
}
// A source lost inside a QC3 sweep: the run stops inside a Legacy attach and its owner takes the Rd off at once, so the end must
// not cycle CC. fusb302::rescan() waits out its plan on the main loop (453 ms in the pass that stopped the run, 48 V K2 with an
// Anker A120M, 2026-12-20).
static void test_a_source_lost_mid_sweep_ends_without_blocking_the_loop() {
    Fake f; ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.sweep_live().active; }, 900000), true);
    for (unsigned n = 0; n < 6000 && r.busy(); ++n) { f.in.vbus_mv = 0; f.tick(r, 100); }
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(r.reason(), ct::Reason::Lost);
    CHECK_EQ(f.restores, 1);          // the PD policy is handed back
    CHECK_EQ(f.blocked_ms, 0u);       // and no wait on the loop
}
// A user Stop in a legacy row and the source drops VBUS on the way out (Thunderbolt 3 dock, 2026-12-23): the run ends as cancelled about
// 2 s later. It waited 8 s for 5 V and then read "source lost".
static void test_a_stop_on_a_source_that_goes_dark_ends_as_cancelled() {
    Fake f; ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.sweep_live().active; }, 900000), true);
    r.cancel(f.in);
    unsigned ms = 0;
    for (; ms < 20000 && r.busy(); ms += 100) { f.in.vbus_mv = 0; f.tick(r, 100); }
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(r.reason(), ct::Reason::Cancelled);
    CHECK_COND(ms <= 2500);
    CHECK_EQ(f.restores, 1);
}
// Cancelling in the middle of a Legacy unit hands the sink back to the PD policy (the owner drops the Rd) and records the row.
static void test_cancel_during_a_unit_restores_the_pd_policy() {
    Fake f; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests == 1; }), true);
    r.cancel(f.in);
    f.tick(r, 20000);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(f.restores, 1); CHECK_EQ(f.rescans, 0);
    CHECK_EQ(f.in.vbus_mv, 5000);
}

// The row a stop interrupts was never judged: it is skipped "cancelled", recorded once, and counts as no failure (PD and legacy).
static void test_a_stopped_row_is_skipped_not_failed() {
    for (const bool legacy : {false, true}) {
        Fake f; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, legacy ? with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}) : kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] {
            const auto st = r.state();
            return (st == ct::State::Requesting || st == ct::State::Holding) && r.steps()[r.index()].verdict == ct::Verdict::Running;
        }), true);
        const size_t at = r.index();
        r.cancel(f.in);
        f.tick(r, 20000);
        CHECK_EQ(r.state(), ct::State::Stopped);
        CHECK_EQ(r.steps()[at].verdict, ct::Verdict::Skip);
        CHECK_EQ(r.steps()[at].reason, ct::Reason::Cancelled);
        for (const auto &s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Fail, false);
    }
}

// ---- reboot resume ---------------------------------------------------------------------------
static void test_resume_reboot_in_request() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    CHECK_EQ(journaled_start(f, r, j, kPd), ct::Reason::None);
    for (int n = 0; n < 2000 && f.phases.empty(); ++n) f.tick(r, 100);
    CHECK_EQ(f.phases.size(), 1u);
    CHECK_EQ(int(f.phases[0].first), int(ct::Phase::Request));
    const size_t cut = f.phases[0].second;
    CHECK_EQ(r.steps()[cut].mv > 5000, true);
    // Reboot: the journal is all that is left.
    Boot b(fl);
    CHECK_EQ(b.rep.unfinished, true); CHECK_EQ(int(b.rep.phase), int(cj::Phase::Request));
    CHECK_EQ(int(b.r.state()), int(ct::State::Stopped));
    // The first power loss in a request is not a verdict on the charger: the step stays Pending and is asked again.
    CHECK_EQ(int(find_step(b.r, cut)->verdict), int(ct::Verdict::Pending));
    CHECK_EQ(b.r.resumable(), true); CHECK_EQ(b.r.run_id(), r.run_id()); CHECK_EQ(b.r.resumed(), 0);
    // Never an above-5 V request after a reboot until the explicit resume.
    b.f.tick(b.r, 20000);
    CHECK_EQ(b.f.pd_requests + b.f.fc_requests, 0); CHECK_EQ(int(b.r.state()), int(ct::State::Stopped));
    // The loss counter is journaled and the marker is void: a second reboot before the resume does not count another loss.
    Boot again(fl);
    CHECK_EQ(int(find_step(again.r, cut)->verdict), int(ct::Verdict::Pending));
    CHECK_EQ(again.rep.phase == cj::Phase::None, true);
    CHECK_EQ(again.rep.attempt_index, size_t(ct::unit_of(r.steps()[cut]))); CHECK_EQ(int(again.rep.attempts), 1);   // the count belongs to the unit
    // Resume: Baseline, then the pending steps; the earlier results are kept.
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    CHECK_EQ(b.r.resumed(), 1);
    b.f.tick(b.r, 200000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Done));
    CHECK_EQ(int(find_step(b.r, cut)->reason) != int(ct::Reason::RebootLimit), true);
    CHECK_EQ(int(find_step(b.r, cut)->reason) != int(ct::Reason::RebootRequest), true);
    CHECK_EQ(b.f.pd_requests > 0, true); CHECK_EQ(b.f.in.vbus_mv, b.f.end_vbus());
    for (const auto& s : b.r.steps()) CHECK_EQ(int(s.verdict) != int(ct::Verdict::Pending) && int(s.verdict) != int(ct::Verdict::Running), true);
    const auto snap = remote::charger_test_snapshot(b.r);
    CHECK_EQ(snap.resumed, 1);
}
// The planned re-attach (rdintent::plan_reattach, the 6 A hunt on a self-powered K2) reboots the K2 on purpose: it writes the
// Reattach record (/rd.rec) before it drops the Rd, and the comeback boot's journal resumes the run. That resume is the
// planned re-attach, not a power loss: the "resumed" counter must stay 0 (ROADMAP 2026-11-09, "Planned re-attach counts as a
// resume"). An unplanned VBUS loss in the same run still counts 1.
static void test_resume_after_planned_reattach_is_not_counted() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    CHECK_EQ(journaled_start(f, r, j, kPd), ct::Reason::None);
    for (int n = 0; n < 2000 && f.phases.empty(); ++n) f.tick(r, 100);
    CHECK_EQ(f.phases.empty(), false);
    CHECK_EQ(int(f.phases[0].first), int(ct::Phase::Request));
    const size_t cut = f.phases[0].second;
    CHECK_EQ(r.steps()[cut].mv > 5000, true);
    // The planned re-attach wrote its intent marker before the reboot (rdcomeback::begin_reattach on the device):
    CHECK_EQ(rdintent::save(js.fs, rdintent::Intent{rdintent::IntentKind::Reattach, 2, {}}), true);
    Boot b(fl);   // the comeback boot: the marker says this reboot was planned
    CHECK_EQ(b.planned_, true);
    CHECK_EQ(b.rep.unfinished, true); CHECK_EQ(b.r.resumable(), true); CHECK_EQ(b.r.resumed(), 0);
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    CHECK_EQ(b.r.resumed(), 0);   // the planned re-attach is not counted as a resume
    b.j.resumed(b.r.resumed());   // what the UI journals right after a resume
    const auto snap = remote::charger_test_snapshot(b.r);
    CHECK_EQ(snap.resumed, 0);    // the wire carries no resume
    // Power goes again before the run ends, this time unplanned: by now the follower has rewritten the marker as Session
    // (the contract was Ready), so the next boot is not planned and the loss counts.
    CHECK_EQ(rdintent::save(js.fs, rdintent::Intent{rdintent::IntentKind::Session, 2, {}}), true);
    Boot c(fl);
    CHECK_EQ(c.planned_, false); CHECK_EQ(c.rep.resumed, 0);   // the journal replays the planned re-attach as no resume
    CHECK_EQ(c.r.resumable(), true);
    CHECK_EQ(int(c.r.resume(c.f.in, true)), int(ct::Reason::None));
    CHECK_EQ(c.r.resumed(), 1);   // the unplanned VBUS loss counts
    c.j.resumed(c.r.resumed());
    Boot d(fl);
    CHECK_EQ(d.rep.resumed, 1);
    const auto snap2 = remote::charger_test_snapshot(d.r);
    CHECK_EQ(snap2.resumed, 1);
}
// The reboot budget: a unit (protocol) may take the K2 down kRebootBudget (3) times. Losses 1 and 2 resume the same row, loss 3
// skips what is left of the unit ("rebooted 3x") and the next unit runs: never an endless boot loop on one protocol, and the run
// itself never stops for it. The count lives in the journal (at.rec, keyed by the unit), so it survives every power loss.
static void reboot_budget_case(const ct::Options& o, ct::Phase want, ct::Unit bad, ct::Unit next) {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    journaled_start(f, r, j, o);
    for (int n = 0; n < 4000 && f.phases.empty(); ++n) f.tick(r, 100);
    CHECK_EQ(f.phases.empty(), false);
    if (f.phases.empty()) return;
    CHECK_EQ(int(f.phases[0].first), int(want));
    const size_t cut = f.phases[0].second;
    CHECK_EQ(int(ct::unit_of(r.steps()[cut])), int(bad));
    auto asked = [&](const Fake& g) { for (const auto& p : g.phases) if (p.first == want) return true; return false; };   // (restore() journals the void marker first)
    for (unsigned loss = 1; loss < ct::kRebootBudget; ++loss) {   // losses 1 and 2: resume, the same row is asked again
        Boot b(fl);
        CHECK_EQ(b.rep.resumed, loss - 1);
        CHECK_EQ(int(find_step(b.r, cut)->verdict), int(ct::Verdict::Pending));
        CHECK_EQ(b.r.resumable(), true);
        CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
        b.j.resumed(b.r.resumed());                     // what the UI journals right after a resume
        for (int n = 0; n < 8000 && !asked(b.f); ++n) b.f.tick(b.r, 100);
        CHECK_EQ(asked(b.f), true);
        CHECK_EQ(b.f.phases.back().second, cut);
    }
    Boot c(fl);                                         // power goes a third time
    CHECK_EQ(c.rep.unfinished, true); CHECK_EQ(unsigned(c.rep.attempts), ct::kRebootBudget - 1); CHECK_EQ(c.rep.resumed, ct::kRebootBudget - 1);
    CHECK_STR(ct::name(ct::Reason::RebootLimit), "rebooted 3x");
    CHECK_EQ(int(find_step(c.r, cut)->verdict), int(ct::Verdict::Skip));
    CHECK_EQ(int(find_step(c.r, cut)->reason), int(ct::Reason::RebootLimit));
    for (const auto& s : c.r.steps()) {
        if (ct::unit_of(s) == bad) CHECK_EQ(int(s.verdict) != int(ct::Verdict::Pending), true);      // nothing of the unit is left to run
        if (ct::unit_of(s) == next) CHECK_EQ(int(s.verdict), int(ct::Verdict::Pending));              // the next unit is untouched
    }
    CHECK_EQ(c.r.resumable(), true);
    CHECK_EQ(int(c.r.resume(c.f.in, true)), int(ct::Reason::None));
    c.f.tick(c.r, 400000);
    CHECK_EQ(int(c.r.state()), int(ct::State::Done));
    CHECK_EQ(c.r.resumed(), ct::kRebootBudget);
    CHECK_EQ(int(find_step(c.r, cut)->reason), int(ct::Reason::RebootLimit));
    CHECK_EQ(count_unit_verdict(c.r, next, ct::Verdict::Pass) > 0, true);
    for (const auto& s : c.r.steps()) CHECK_EQ(int(s.verdict) != int(ct::Verdict::Pending) && int(s.verdict) != int(ct::Verdict::Running), true);
}
static void test_reboot_budget_skips_the_unit_on_the_third_loss() {
    reboot_budget_case(with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Pd, ct::Unit::Qc2}), ct::Phase::Request, ct::Unit::Pd, ct::Unit::Qc2);
    reboot_budget_case(with_units(ct::bit(A::Qc3) | ct::bit(A::Qc2), {ct::Unit::Qc3, ct::Unit::Qc2}), ct::Phase::Handover, ct::Unit::Qc3, ct::Unit::Qc2);
}
// The A-port run of 2026-11-06: UFCS took the K2's power away. The unit is the same story as any other: three losses skip it, the
// next unit runs, the run does not stop.
static void test_reboot_budget_covers_the_ufcs_unit() {
    reboot_budget_case(with_units(ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Ufcs, ct::Unit::Qc2}), ct::Phase::Handover, ct::Unit::Ufcs, ct::Unit::Qc2);
}
// The "Legacy only" preset (every algorithm except the PD fixed and PPS ones) plans no PD row at all, with or without a PD list.
static void test_legacy_preset_plans_no_pd_rows() {
    const uint32_t legacy = ct::kDefaultAlgorithms & ~(ct::kPdFixedAlgorithms | ct::kPpsAlgorithms);
    for (const bool caps_valid : {true, false}) {
        Fake f; f.caps.valid = caps_valid; ct::Runner r(f);
        const ct::Options o{.selected = legacy};
        CHECK_EQ(int(r.start(f.caps, o, f.in, true)), int(ct::Reason::None));
        unsigned pd_rows = 0;
        for (const auto& s : r.steps()) pd_rows += s.group == ct::Group::Pd || ct::unit_of(s) == ct::Unit::Pd || ct::unit_of(s) == ct::Unit::PdLow;
        CHECK_EQ(pd_rows, 0u);
        f.tick(r, 400000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        CHECK_EQ(f.pd_requests, 0);
        for (const auto& s : r.steps()) CHECK_EQ(int(s.verdict) != int(ct::Verdict::Pending) && int(s.verdict) != int(ct::Verdict::Running), true);
    }
}
// pattern usb-a-no-pd (2026-11-23 A-to-C cable: default-USB Rp, no PD, D+/D- open): a source that never announced PD. The Pd unit
// must skip with "not advertised", never fail "no PD after re-attach", and the run goes on with the other units.
static void test_default_run_on_a_source_without_pd_never_fails_a_pd_row() {
    Fake f; f.caps.valid = false; f.caps.active_cc = 1; f.never_dark = true; f.silent_after_rd = true; ct::Runner r(f);
    CHECK_EQ(int(r.start(f.caps, ct::Options{.level = ct::Level::Deep}, f.in, true)), int(ct::Reason::None));
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    unsigned pd_rows = 0;
    for (const auto& s : r.steps()) {
        if (ct::mode(ct::unit_of(s)) != ct::Mode::Pd) continue;
        ++pd_rows;
        CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip));   // the Xiaomi chain row too: it sends nothing and has no list to read
        CHECK_EQ(int(s.reason), int(ct::Reason::NoOffer));
    }
    CHECK_EQ(pd_rows > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Fail), 0u);
}
// A USB-A port (output never went dark at a detach) with no PD heard in any attach of the run: the Pd unit skips "no PD" without
// its own attach, and the legacy units around it share one PD-silent attach. A C port that went dark, PD traffic heard in an attach,
// a self-powered K2, or a Pd unit before any legacy attach keep the Pd attach.
static void test_usb_a_without_pd_skips_the_pd_attach() {
    for (const int arm : {0, 1, 2, 3, 4, 5}) {   // 0 USB-A no PD; 1 C port (goes dark); 2 PD message heard; 3 self-powered; 4 Pd first;
        Fake f; f.caps.valid = false; f.caps.active_cc = 1; f.never_dark = arm != 1; f.silent_after_rd = true;   // 5 Pd first, no CC at START
        if (arm == 3) f.in.self_powered = true;
        if (arm == 5) f.in.no_cc = true;
        ct::Runner r(f);
        const auto o = arm >= 4 ? with_units(ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Pd, ct::Unit::Fcp, ct::Unit::Qc2})
                                : with_units(ct::bit(A::Fcp) | ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Fcp, ct::Unit::Pd, ct::Unit::Qc2});
        CHECK_EQ(int(r.start(f.caps, o, f.in, true)), int(ct::Reason::None));
        if (arm == 2) { CHECK_EQ(run_until(f, r, [&] { return f.fc_requests >= 1; }, 100000), true); f.in.pd_seen_attach = true; }
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 300000), true);
        unsigned pd_rows = 0;
        for (const auto& s : r.steps()) {
            if (ct::mode(ct::unit_of(s)) != ct::Mode::Pd) { CHECK_EQ(int(s.verdict), int(ct::Verdict::Pass)); continue; }
            ++pd_rows;
            CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip));
            CHECK_EQ(int(s.reason), arm == 3 ? int(s.reason) : int(ct::Reason::NoOffer));
        }
        CHECK_EQ(pd_rows > 0, true);
        if (arm == 2) printf("[DEBUG-c1] seq %.*s\n", int(f.seq.size()), f.seq.data());
        if (arm == 0) { CHECK_EQ(f.attaches_pd, 0); CHECK_EQ(f.seq.back(), 'D'); CHECK_EQ(f.attaches_legacy, 1); }   // no Pd unit ran; the run ends detached, no attach
        else if (arm == 3) CHECK_EQ(f.holds_pd >= 1, true);
        else CHECK_EQ(f.attaches_pd >= 1, true);   // the Pd unit's own attach (the run's end adds none)
    }
}
// A source that never lets go of VBUS (a USB-A port, or a run on the measured VBUS): the default plan finishes, a self-powered K2
// never detaches, and a non-self-powered one does not wait out the long dark window at each unit.
static void test_always_on_source_never_stalls() {
    {
        Fake f; f.in.self_powered = true; ct::Runner r(f);
        CHECK_EQ(int(r.start(f.caps, ct::Options{}, f.in, true)), int(ct::Reason::None));
        f.tick(r, 900000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true); CHECK_EQ(f.restores, 0);
    }
    {
        Fake f; f.never_dark = true; ct::Runner r(f);
        CHECK_EQ(int(r.start(f.caps, with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Pd}), f.in, true)), int(ct::Reason::None));
        f.tick(r, 900000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
    }
}
// Losses before any phase marker (a step that dies on a 5 V level) are bounded too: past kMaxResumes the run is not offered again.
static void test_resume_count_is_bounded() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    journaled_start(f, r, j, kPd);
    for (unsigned n = 0; n < ct::kMaxResumes + 2; ++n) {
        Boot b(fl);
        if (!b.r.resumable()) { CHECK_EQ(n >= ct::kMaxResumes, true); break; }
        CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
        // The resumed run dies at once, before any step: the journal only keeps the counter.
        b.j.resumed(b.r.resumed());
        CHECK_EQ(unsigned(b.r.resumed()), n + 1);
    }
    Boot end(fl);
    CHECK_EQ(end.r.resumable(), false);
}
// Self-powered run, hardware 2026-11-06 (brick on the top plug, K2 powered by its VBUS): the resumed boot arms the spoof and
// the cable after resume(), which bumps the attach session. The Baseline took that for a lost source, skipped every row
// "source lost" and the UI closed the journal ("stopped (source lost)", rev 4). A session change at the resume is adopted.
static void test_resumed_baseline_adopts_a_session_change() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    journaled_start(f, r, j, kPd);
    for (int n = 0; n < 2000 && f.phases.empty(); ++n) f.tick(r, 100);
    Boot b(fl);
    CHECK_EQ(b.r.resumable(), true);
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    ++b.f.in.session;                                   // the page arms the spoof / reads the cable: a new attach session
    b.f.tick(b.r, 300000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Done));
    CHECK_EQ(count_reason(b.r, ct::Group::Pd, ct::Reason::Lost), 0u);
    for (const auto& s : b.r.steps()) if (!ct::is_mi_chain(s)) CHECK_EQ(int(s.verdict) != int(ct::Verdict::Pending) && int(s.verdict) != int(ct::Verdict::Skip), true);
}
// A self-powered K2 that loses VBUS is dying: the run is not finalized. Nothing is skipped, the rows stay Pending, the state is
// Stopped + suspended (resumable), and the journal still holds the phase marker so the next boot resumes it.
static void test_self_powered_vbus_loss_suspends_the_run() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    journaled_start(f, r, j, kPd);
    for (int n = 0; n < 2000 && f.phases.empty(); ++n) f.tick(r, 100);
    Boot b(fl);                                          // the first reboot (power loss), then the self-powered resume
    b.f.in.self_powered = true;
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    b.j.resumed(b.r.resumed());
    auto asked = [&] { for (const auto& p : b.f.phases) if (p.first == ct::Phase::Request) return true; return false; };
    for (int n = 0; n < 4000 && !asked(); ++n) b.f.tick(b.r, 100);
    CHECK_EQ(asked(), true);
    b.f.in.vbus_mv = 0;
    b.f.tick(b.r, 3000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Stopped));
    CHECK_EQ(b.r.suspended(), true);
    CHECK_EQ(b.r.resumable(), true);
    CHECK_EQ(count_reason(b.r, ct::Group::Pd, ct::Reason::Lost), 0u);
    bool pending = false;
    for (const auto& s : b.r.steps()) { CHECK_EQ(int(s.verdict) != int(ct::Verdict::Skip), true); pending |= s.verdict == ct::Verdict::Pending; }
    CHECK_EQ(pending, true);
    // Power comes back without a reboot: the same Runner resumes from memory and finishes the run.
    b.f.in.vbus_mv = 5000; ++b.f.in.session;
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::None));
    CHECK_EQ(b.r.suspended(), false);
    b.f.tick(b.r, 300000);
    CHECK_EQ(int(b.r.state()), int(ct::State::Done));
    CHECK_EQ(count_reason(b.r, ct::Group::Pd, ct::Reason::Lost), 0u);
}
// A HID-powered K2 is unchanged: the same loss still ends the run as "source lost".
static void test_hid_powered_vbus_loss_still_stops_the_run() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
    for (int n = 0; n < 2000 && !f.pd_requests; ++n) f.tick(r, 100);
    f.in.vbus_mv = 0;
    f.tick(r, 60000);
    CHECK_EQ(r.suspended(), false);
    CHECK_EQ(int(r.state()), int(ct::State::Stopped));
    CHECK_EQ(count_reason(r, ct::Group::Pd, ct::Reason::Lost) > 0, true);
}
// Holding BACK at boot cancels the resume: the run is closed, the next boot starts clean.
static void test_resume_cancel_key() {
    CHECK_EQ(ct::resume_wanted(false, true), true);                // every run resumes by itself: nothing held, gate ready
    CHECK_EQ(ct::resume_wanted(true, true), false);                // BACK held: cancel
    CHECK_EQ(ct::resume_wanted(false, false), false);              // no measurement ready yet: not now
}
// Power-loss injection over a whole PD + legacy plan: the power goes just before each Env call in turn (every request, release,
// detach, attach, phase marker and step record), the K2 reboots into the journal, resumes, and the finished run equals the
// uninterrupted one step by step, plus the resumed counter.
static void expect_same_steps(const ct::Runner& ref, const ct::Runner& got, size_t cut) {
    CHECK_EQ(got.steps().size(), ref.steps().size());
    if (got.steps().size() != ref.steps().size()) { std::printf("  cut %zu: %zu steps, expected %zu\n", cut, got.steps().size(), ref.steps().size()); return; }
    unsigned bad = 0;
    for (size_t i = 0; i < ref.steps().size(); ++i) {
        const auto& a = ref.steps()[i]; const auto& b = got.steps()[i];
        const bool same = a.algorithm == b.algorithm && a.group == b.group && a.pos == b.pos && a.mv == b.mv && a.ma == b.ma &&
                          a.verdict == b.verdict && a.reason == b.reason && a.measured_mv == b.measured_mv && a.continuous == b.continuous;
        if (!same && bad++ < 3)
            std::printf("  cut %zu step %zu: %s/%u %s(%s) -> %s(%s) [pos %u/%u ma %u/%u meas %u/%u]\n", cut, i, ct::name(a.algorithm), a.mv, ct::name(a.verdict),
                        ct::name(a.reason), ct::name(b.verdict), ct::name(b.reason), unsigned(a.pos), unsigned(b.pos), unsigned(a.ma),
                        unsigned(b.ma), unsigned(a.measured_mv), unsigned(b.measured_mv));
    }
    CHECK_EQ(bad, 0u);
}
static void test_power_loss_at_every_event_matches_an_uninterrupted_run() {
    const ct::Options o{};
    Fake rf; ct::Runner ref(rf);
    CHECK_EQ(int(ref.start(rf.caps, o, rf.in, true)), int(ct::Reason::None));
    rf.tick(ref, 400000);
    CHECK_EQ(int(ref.state()), int(ct::State::Done));
    const size_t total = rf.events;
    CHECK_EQ(total > 100, true);
    size_t resumed_runs = 0;
    for (size_t k = 0; k < total; ++k) {
        k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
        Fake f; ct::Runner r(f);
        f.jr = &j; f.rn = &r; f.cut_event = k;
        if (r.start(f.caps, o, f.in, true) != ct::Reason::None) { CHECK_EQ(0, 1); continue; }
        if (f.dead) continue;                          // power lost before the run was ever journaled: nothing to resume
        j.begin(r.run_id(), o, r.evidence(), r.steps());
        for (int n = 0; n < 4000 && !f.dead && r.state() != ct::State::Done; ++n) f.tick(r, 100);
        CHECK_EQ(f.dead, true);
        f.k2_rebooted();
        ct::Runner r2(f); f.rn = &r2;
        cj::Replay rep; j.replay(rep);
        // Power lost after the last row was journaled (the closing detach / re-attach calls): the card is complete, nothing to resume.
        if (rep.found && !rep.unfinished) {
            for (size_t n = 0; n < rep.count; ++n) CHECK_EQ(int(rep.steps[n].verdict) != int(ct::Verdict::Pending), true);
            continue;
        }
        CHECK_EQ(rep.found && rep.unfinished, true);
        if (!rep.found) continue;
        r2.restore(rep.options, rep.evidence, rep.run_id, {rep.steps.data(), rep.count}, rep.phase, rep.phase_index, rep.resumed,
                   rep.attempt_index, rep.attempts);
        CHECK_EQ(r2.resumable(), true);
        CHECK_EQ(int(r2.resume(f.in, true)), int(ct::Reason::None));
        for (int n = 0; n < 4000 && r2.state() != ct::State::Done && r2.state() != ct::State::Stopped; ++n) f.tick(r2, 100);
        CHECK_EQ(int(r2.state()), int(ct::State::Done));
        CHECK_EQ(r2.resumed(), 1);
        expect_same_steps(ref, r2, k);
        f.tick(r2, 3000);                              // the charger's re-attach after the final detach takes its back_ms
        CHECK_EQ(f.in.vbus_mv, f.end_vbus());
        ++resumed_runs;
    }
    CHECK_EQ(resumed_runs > total / 2, true);
}
// A run that ends for good tells its environment BEFORE it skips the rest: the journal is closed first, so a power loss anywhere
// in the skip rows cannot leave a stopped run that the next boot resumes. Power lost at every event of a cancel.
static void test_a_final_stop_closes_before_it_skips() {
    const auto setup = [](Fake& f, ct::Runner& r, cj::Journal& j) {
        journaled_start(f, r, j, kPd);
        for (int n = 0; n < 2000 && f.pd_requests < 1; ++n) f.tick(r, 100);
        f.tick(r, 600);
    };
    size_t total = 0;
    {
        k2test::RamDisk fl(96); JStore js(fl);
        Fake f; ct::Runner r(f); setup(f, r, js.j);
        CHECK_EQ(f.pd_requests >= 1, true);
        CHECK_EQ(f.closings.size(), 0u);               // nothing closed while it runs
        const size_t before = f.events;
        r.cancel(f.in);
        for (int n = 0; n < 400 && r.state() != ct::State::Stopped; ++n) f.tick(r, 100);
        CHECK_EQ(int(r.state()), int(ct::State::Stopped));
        total = f.events - before;
        CHECK_EQ(f.closings.size(), 1u);
        for (size_t n = 0; n < f.closings[0] && n < f.records.size(); ++n) CHECK_EQ(int(f.records[n].verdict) != int(ct::Verdict::Skip), true);
        CHECK_EQ(f.records.size() > f.closings[0], true);   // skip rows follow the close
        cj::Replay rep; js.j.replay(rep); CHECK_EQ(rep.found && !rep.unfinished, true);
    }
    CHECK_EQ(total > 3, true);
    size_t cut_before = 0, cut_after = 0;
    for (size_t k = 0; k <= total; ++k) {
        k2test::RamDisk fl(96); JStore js(fl);
        Fake f; ct::Runner r(f); setup(f, r, js.j);
        f.cut_event = f.events + k;
        r.cancel(f.in);
        for (int n = 0; n < 400 && !f.dead && r.state() != ct::State::Stopped; ++n) f.tick(r, 100);
        f.k2_rebooted();
        cj::Replay rep; js.j.replay(rep);
        CHECK_EQ(rep.found, true);
        // Once the close was called the run is closed, wherever in the skip rows the power went.
        if (!f.closings.empty()) { CHECK_EQ(rep.unfinished, false); ++cut_after; }
        else ++cut_before;
    }
    CHECK_EQ(cut_before > 0 && cut_after > 0, true);
}
static void test_resume_refusals_and_abandon() {
    k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
    Fake f; ct::Runner r(f);
    journaled_start(f, r, j, kPd);
    for (int n = 0; n < 2000 && f.phases.empty(); ++n) f.tick(r, 100);
    Boot b(fl);
    b.f.in.inline_load = true;
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::Inline));
    CHECK_EQ(int(b.r.state()), int(ct::State::Stopped)); CHECK_EQ(b.r.resumed(), 0);
    b.f.in.inline_load = false; b.f.in.vbus_mv = -1;
    CHECK_EQ(int(b.r.resume(b.f.in, true)), int(ct::Reason::NoMonitor));
    CHECK_EQ(int(b.r.resume(b.f.in, false)) != int(ct::Reason::None), true);
    CHECK_EQ(b.f.pd_requests + b.f.fc_requests + b.f.releases, 0);
    // Abandon: results stay, Finish keeps the next boot from asking again.
    b.j.finish(uint8_t(ct::State::Stopped), uint8_t(ct::Reason::Cancelled));
    Boot next(fl);
    CHECK_EQ(next.rep.unfinished, false); CHECK_EQ(next.rep.found, true);
    CHECK_EQ(int(next.r.state()), int(ct::State::Idle));
    // A finished run is not resumable.
    CHECK_EQ(b.r.resumable(), true);
}

// EPR entry that a charger cuts with a Hard Reset (Baseus 140W, 2026-11-05, pattern epr-entry-hard-reset): the entry is retried
// after the source's list and 5 V contract have settled, at most kEprEntryRetries times; the retries are on the card.
static Fake epr_run_fake() {
    Fake f;
    f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    f.caps.pdos[0] = pd::decode_pdo(f.caps.pdos[0].raw | (1u << 23));   // EPR Mode Capable, SPR list only
    f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    f.epr_caps = f.caps; f.epr_caps.epr = true; f.epr_caps.num_pdos = 10;
    f.epr_caps.pdos[7] = pd::decode_pdo((560u << 10) | 300);   // 28 V
    f.epr_caps.pdos[8] = pd::decode_pdo((720u << 10) | 300);   // 36 V
    f.epr_caps.pdos[9] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
    return f;
}
static const ct::Step* epr_row(const ct::Runner& r, unsigned mv) {
    for (const auto& s : r.steps()) if (s.algorithm == A::Epr && s.mv == mv) return &s;
    return nullptr;
}
static void test_epr_row_cut_by_a_source_hard_reset_passes_on_retry() {
    for (int cuts = 0; cuts <= 3; ++cuts) {
        Fake f = epr_run_fake(); f.entry_resets_row = cuts;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
        f.tick(r, 240000);
        CHECK_EQ(r.state(), ct::State::Done);
        const auto* s28 = epr_row(r, 28000); const auto* s36 = epr_row(r, 36000);
        CHECK_EQ(s28 != nullptr && s36 != nullptr, true);
        if (!s28 || !s36) continue;
        // The first row asked from SPR eats the cuts (the baseline entry came first, so the 36 V row, the first one top-down, is already in
        // EPR: the 28 V row is the one entered from SPR).
        for (const auto* s : {s28, s36}) CHECK_EQ(s->reason == ct::Reason::CapsChanged, false);
        // Each retry request comes only after the cut's partial window, the source's dark time, and the settle with its backoff.
        for (size_t k = 2; k < f.entry_times.size(); ++k)
            CHECK_EQ(f.entry_times[k] - f.entry_times[k - 1] >=
                     f.partial_ms + f.reset_dark_ms + ct::kEprSettleMs + ct::kEprSettleStepMs * uint32_t(k - 2), true);
        CHECK_EQ(f.entry_times.size(), size_t(2 + std::min(cuts, int(ct::kEprEntryRetries))));
        if (cuts <= int(ct::kEprEntryRetries)) {
            CHECK_EQ(s28->verdict == ct::Verdict::Pass && s36->verdict == ct::Verdict::Pass, true);
            CHECK_EQ(std::max(s28->tries, s36->tries), unsigned(cuts ? 1 + cuts : 0));
        } else {
            CHECK_EQ(s36->verdict == ct::Verdict::Pass, true);
            CHECK_EQ(s28->verdict == ct::Verdict::Fail && s28->reason == ct::Reason::HardReset, true);
            CHECK_EQ(s28->tries, unsigned(1 + ct::kEprEntryRetries));
        }
    }
}

// The baseline entry (the first EPR request of the run, position 0) is cut the same way: asked again after the settle, and the first
// EPR row carries the retries. Past the cap the EPR rows are skipped as refused and the run still finishes.
static void test_baseline_epr_entry_cut_by_a_source_hard_reset_is_retried() {
    for (int cuts = 0; cuts <= 3; ++cuts) {
        Fake f = epr_run_fake(); f.entry_resets_base = cuts;
        ct::Runner r(f);
        r.start(f.caps, {.selected = ct::bit(A::Epr)}, f.in, true);
        f.tick(r, 240000);
        CHECK_EQ(r.state(), ct::State::Done);
        for (size_t k = 1; k < f.entry_times.size() && k <= size_t(cuts); ++k)
            CHECK_EQ(f.entry_times[k] - f.entry_times[k - 1] >=
                     f.partial_ms + f.reset_dark_ms + ct::kEprSettleMs + ct::kEprSettleStepMs * uint32_t(k - 1), true);
        const auto* s36 = epr_row(r, 36000);   // the first EPR row, top-down
        if (cuts <= int(ct::kEprEntryRetries)) {
            CHECK_EQ(s36 != nullptr && s36->verdict == ct::Verdict::Pass, true);
            if (s36) CHECK_EQ(unsigned(s36->tries), unsigned(cuts ? 1 + cuts : 0));
        } else {
            for (const auto& s : r.steps())
                if (s.algorithm == A::Epr) CHECK_EQ(s.verdict == ct::Verdict::Pass, false);
        }
        for (const auto& s : r.steps()) CHECK_EQ(s.reason == ct::Reason::CapsChanged, false);
    }
}
// Resume after a reboot (review item A): the resumed run's rows equal the uninterrupted run's. The power goes before each Env call
// in turn, the K2 reboots into the journal and resumes. `make` builds the charger; every run starts from a fresh one.
template <class Make>
static unsigned power_loss_sweep(Make make, const ct::Options& o) {
    Fake rf = make(); ct::Runner ref(rf);
    CHECK_EQ(int(ref.start(rf.caps, o, rf.in, true)), int(ct::Reason::None));
    rf.tick(ref, 400000);
    CHECK_EQ(int(ref.state()), int(ct::State::Done));
    const size_t total = rf.events;
    unsigned resumed_runs = 0;
    for (size_t k = 0; k < total; ++k) {
        k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
        Fake f = make(); ct::Runner r(f);
        f.jr = &j; f.rn = &r; f.cut_event = k;
        if (r.start(f.caps, o, f.in, true) != ct::Reason::None) { CHECK_EQ(0, 1); continue; }
        if (f.dead) continue;
        j.begin(r.run_id(), o, r.evidence(), r.steps());
        j.meta({.units = o.units});                    // the UI journals the unit order too: a resumed run keeps it
        f.jopts = o;
        for (int n = 0; n < 4000 && !f.dead && r.state() != ct::State::Done; ++n) f.tick(r, 100);
        CHECK_EQ(f.dead, true);
        f.k2_rebooted();
        ct::Runner r2(f); f.rn = &r2;
        cj::Replay rep; j.replay(rep);
        if (rep.found && !rep.unfinished) continue;
        CHECK_EQ(rep.found && rep.unfinished, true);
        if (!rep.found) continue;
        j.adopt(rep); f.jopts = rep.options;
        r2.restore(rep.options, rep.evidence, rep.run_id, {rep.steps.data(), rep.count}, rep.phase, rep.phase_index, rep.resumed,
                   rep.attempt_index, rep.attempts);
        if (!r2.resumable()) continue;
        CHECK_EQ(int(r2.resume(f.in, true)), int(ct::Reason::None));
        for (int n = 0; n < 4000 && r2.state() != ct::State::Done && r2.state() != ct::State::Stopped; ++n) f.tick(r2, 100);
        CHECK_EQ(int(r2.state()), int(ct::State::Done));
        expect_same_steps(ref, r2, k);
        ++resumed_runs;
    }
    return resumed_runs;
}
// Item A1: the EPR proof (the source accepted EPR entry over a cable nobody read) is not in the journal as such. A resumed run
// whose EPR rows were still pending asked the cable gate again with no proof and skipped them "cable not 50V 5A".
static void test_resume_keeps_the_epr_proof_of_an_unread_cable() {
    const auto make = [] { Fake f = epr_run_fake(); f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000; return f; };
    const unsigned n = power_loss_sweep(make, {.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)});
    CHECK_EQ(n > 10u, true);
}
// One journal write holds the EPR rows: with the levels known from the informational list and the plan still to be written, the rows
// come at the entry's request, not at its answer. Every outcome ends with the rows, the evidence and the requests of a run whose
// journal was never behind (no early rows).
static Fake epr_early_fake() {
    Fake f = epr_run_fake();
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;
    f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;   // the run's EPR identity
    for (auto* c : {&f.caps, &f.epr_caps}) { c->pdos[4] = pd::decode_pdo((400u << 10) | 500); c->pdos[6] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 100); }   // 20 V 5 A, PPS 5-21 V 5 A
    f.info_mode = 1; f.info_list = f.epr_caps; f.entry_base_ms = 200; f.step_ms = 20;
    return f;
}
static const ct::Options kEprEarly{.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr) | ct::bit(A::Pps) | ct::bit(A::EprAvs)};
static size_t epr_rows(const ct::Runner& r, bool pending) {
    size_t n = 0;
    for (const auto& s : r.steps()) n += (s.algorithm == A::Epr || s.algorithm == A::EprAvs) && (!pending || s.verdict == ct::Verdict::Pending);
    return n;
}
static void test_the_epr_rows_come_with_the_plans_first_write() {
    enum { Same, OtherVolts, OtherAmps, Refused, Cut1, CutForGood, NoList, Stopped, Lost, Cases };
    for (int c = 0; c < Cases; ++c) {
        std::vector<ct::Step> rows[2]; std::vector<ct::Step> recs[2]; uint8_t flags[2] = {}; int asks[2] = {}, state[2] = {}, reb[2] = {}; size_t waits[2] = {}, early[2] = {};
        for (const int lazy : {0, 1}) {
            Fake f = epr_early_fake();
            if (c == OtherVolts) { f.info_list.pdos[8] = {}; f.info_list.num_pdos = 8; }
            if (c == OtherAmps) f.info_list.pdos[7] = pd::decode_pdo((560u << 10) | 500);
            if (c == Refused) { f.epr_refuse = true; f.epr_refuse_code = 1; }
            if (c == Cut1) f.entry_resets_base = 1;
            if (c == CutForGood) f.entry_resets_base = 9;
            if (c == NoList) f.info_mode = 2;
            k2test::RamDisk fl(96); JStore js(fl);
            ct::Runner r(f); f.jopts = kEprEarly;
            CHECK_EQ(int(r.start(f.caps, kEprEarly, f.in, true)), int(ct::Reason::None));
            if (lazy) {
                js.j.begin(r.run_id(), kEprEarly, r.evidence(), r.steps());
                f.jr = &js.j; f.rn = &r; f.jr_lazy = true;
                js.j.note_plan(std::span<const ct::Step>(r.steps()).first(1));   // the plan is still owed when the entry goes out
            }
            for (unsigned n = 0; n < 400000 && r.state() != ct::State::Done && r.state() != ct::State::Stopped; n += 20) {
                f.tick(r, 20);
                if (f.base_end_at || f.reset_at) early[lazy] = std::max(early[lazy], epr_rows(r, true));
                if (f.base_end_at && c == Stopped) r.cancel(f.in);
                if (f.base_end_at && c == Lost) f.in.vbus_mv = 300;
            }
            f.tick(r, 3000);
            rows[lazy].assign(r.steps().begin(), r.steps().end()); flags[lazy] = r.evidence().flags; asks[lazy] = f.pd_requests; state[lazy] = int(r.state());
            reb[lazy] = r.evidence().rebalanced; waits[lazy] = f.waited.size();
            for (const auto& s : f.records) if (s.algorithm == A::Epr || s.algorithm == A::EprAvs) recs[lazy].push_back(s);
            if (lazy && c == Same) {   // the header names the EPR list, though no row moved behind the entry
                cj::Replay rep; js.j.settle(r.run_id(), kEprEarly, r.evidence(), r.steps()); js.j.replay(rep);
                CHECK_EQ(rep.evidence.flags & ct::EprTable, ct::EprTable); CHECK_EQ(unsigned(rep.evidence.num_pdos), unsigned(r.evidence().num_pdos));
            }
        }
        CHECK_EQ(early[0], 0u); CHECK_EQ(early[1] > 0, c != NoList);
        CHECK_EQ(rows[0].size(), rows[1].size()); CHECK_EQ(recs[0].size(), recs[1].size());
        CHECK_EQ(int(flags[0]), int(flags[1])); CHECK_EQ(asks[0], asks[1]); CHECK_EQ(state[0], state[1]); CHECK_EQ(reb[0], reb[1]);
        CHECK_EQ(waits[0], 0u); if (c == Same) CHECK_EQ(waits[1], 0u);
        if (c == OtherVolts) CHECK_EQ(waits[1] > 0, true);   // written again, as without the early rows
        const auto same = [](const ct::Step& a, const ct::Step& b) {
            return a.algorithm == b.algorithm && a.group == b.group && a.pos == b.pos && a.pdo == b.pdo && a.mv == b.mv && a.ma == b.ma && a.avs == b.avs &&
                   a.continuous == b.continuous && a.verdict == b.verdict && a.reason == b.reason && a.detail == b.detail && a.measured_mv == b.measured_mv;
        };
        for (size_t n = 0; n < rows[0].size() && n < rows[1].size(); ++n) CHECK_EQ(same(rows[0][n], rows[1][n]), true);
        for (size_t n = 0; n < recs[0].size() && n < recs[1].size(); ++n) CHECK_EQ(same(recs[0][n], recs[1][n]), true);
    }
}
// The power goes at any point of such a run, the entry and the row behind it included: the resumed run ends with the same rows.
static void test_a_reboot_around_the_early_epr_rows() {
    for (const bool refuse : {false, true}) {
        const auto make = [=] { Fake f = epr_early_fake(); f.jr_lazy = true; f.epr_refuse = refuse; f.epr_refuse_code = 1; return f; };
        CHECK_EQ(power_loss_sweep(make, kEprEarly) > 10u, true);
    }
}
// Item A2: a run started with no list heard plans one placeholder row per PD unit; the real rows come with the first list
// (replan_pd). A reboot in a unit ahead of the PD unit restored the placeholders as the final plan: the PD unit ran one 5 V row.
static void test_resume_replans_the_late_pd_rows() {
    const auto make = [] { Fake f; f.saved = f.caps; f.caps.valid = false; return f; };
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Qc2, ct::Unit::Pd});
    const unsigned n = power_loss_sweep(make, o);
    CHECK_EQ(n > 10u, true);
}
// Item A2 with the PD unit first and EPR wanted: the resume lands in the live 5 V contract; the rows and the EPR entry follow.
static void test_resume_replans_the_late_pd_rows_with_epr() {
    const auto make = [] {
        Fake f = epr_run_fake(); f.saved = f.caps; f.caps.valid = false; f.in.pd.state = pd::SinkState::Idle; return f;
    };
    const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Epr), {ct::Unit::Pd});
    const unsigned n = power_loss_sweep(make, o);
    CHECK_EQ(n > 10u, true);
}
// A Reject leaves the source settling: an EPR entry right after it waits kRejectSettleMs. The source here Rejects the 20 V fixed row
// (the row that sits right before the EPR rows).
static void test_epr_entry_waits_after_a_rejected_row() {
    Fake f = epr_run_fake(); f.reject_mv = 20000;
    ct::Runner r(f);
    r.start(f.caps, {.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr)}, f.in, true);
    f.tick(r, 240000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.reject_times.empty(), false);
    const auto* s28 = epr_row(r, 28000);
    CHECK_EQ(s28 != nullptr && s28->verdict == ct::Verdict::Pass, true);
    // The entry (pos >= 8 asked from SPR) that follows the Reject comes at least kRejectSettleMs later.
    uint32_t next_entry = 0;
    if (!f.reject_times.empty())
        for (auto t : f.entry_times) if (t > f.reject_times.back()) { next_entry = t; break; }
    CHECK_EQ(next_entry != 0 && !f.reject_times.empty() && next_entry - f.reject_times.back() >= 1500u, true);   // literal: the plain release settle is only ~600 ms
    static_assert(ct::kRejectSettleMs >= 1500);
}

// ---- self-powered unit transitions: the pinned Rd keeps the supply, no unit boundary opens CC --------------------------
// The policy, per unit: a Pd unit re-announces its list with a Soft_Reset; a Legacy unit stays PD-silent behind the pinned Rd;
// the low programmable rows can latch the source's output off, so they are skipped (pattern latch-off-low-pps).
static void test_self_path_policy() {
    using P = ct::SelfPath;
    CHECK_EQ(int(ct::self_path(ct::Unit::Pd)), int(P::SoftReset));
    CHECK_EQ(int(ct::self_path(ct::Unit::PdLow)), int(P::NeedsExternalPower));
    for (const ct::Unit u : {ct::Unit::Qc2, ct::Unit::Qc3, ct::Unit::Qc3Plus, ct::Unit::Afc, ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Vooc,
                             ct::Unit::SuperVooc, ct::Unit::SuperVooc65, ct::Unit::Ufcs, ct::Unit::Vivo})
        CHECK_EQ(int(ct::self_path(u)), int(P::SilentHold));
    CHECK_EQ(ct::name(ct::Reason::NeedsExternalPower) != nullptr && ct::name(ct::Reason::NeedsExternalPower)[0] != 0, true);
}
// A self-powered Pd unit: Soft_Reset (hold), never a detach; VBUS never drops; the run ends without touching the sink again.
static void test_self_powered_pd_unit_soft_resets() {
    Fake f; f.in.self_powered = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 100000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(seq_of(f) == "h", true);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.attaches_pd + f.attaches_legacy, 0); CHECK_EQ(f.rescans, 0); CHECK_EQ(f.restores, 0);
    CHECK_EQ(f.min_vbus >= 4000, true);
    CHECK_EQ(f.pd_requests > 3, true);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Skip, true);
}
// Every Legacy unit: one PD-silent hold, the pinned Rd untouched, then the PD policy back with a Soft_Reset (no rescan, no CC open).
static void test_self_powered_legacy_units_hold_silently() {
    struct Row { A a; ct::Unit u; };
    for (const Row row : {Row{A::Qc2, ct::Unit::Qc2}, Row{A::Qc3, ct::Unit::Qc3}, Row{A::Afc, ct::Unit::Afc}, Row{A::Fcp, ct::Unit::Fcp},
                          Row{A::Scp, ct::Unit::Scp}, Row{A::Vooc, ct::Unit::Vooc}, Row{A::SuperVooc, ct::Unit::SuperVooc},
                          Row{A::Ufcs, ct::Unit::Ufcs}, Row{A::Vivo, ct::Unit::Vivo}}) {
        Fake f; f.in.self_powered = true; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(row.a), {row.u}), f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(seq_of(f) == "lh", true);   // the unit's silent hold, then the PD policy back
        CHECK_EQ(f.detaches, 0); CHECK_EQ(f.rescans, 0); CHECK_EQ(f.restores, 0);
        CHECK_EQ(f.min_vbus >= 4000, true);
        CHECK_EQ(f.holds_legacy, 1); CHECK_EQ(f.holds_pd, 1);
    }
}
// Units in the middle of a run: Pd -> Legacy -> end is three holds; Legacy -> Legacy shares the silent hold; Legacy -> Pd re-announces.
static void test_self_powered_unit_boundaries() {
    {
        Fake f; f.in.self_powered = true; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Pd, ct::Unit::Qc2});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(seq_of(f) == "hlh", true); CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
    }
    {
        Fake f; f.in.self_powered = true; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(seq_of(f) == "lh", true); CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    }
    {
        Fake f; f.in.self_powered = true; ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(seq_of(f) == "lh", true); CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
    }
}
// The low programmable rows end the run's PD part: skipped with their own reason, never requested, VBUS never touched.
static void test_self_powered_skips_the_low_programmable_rows() {
    Fake f; low_pps_caps(f); f.in.self_powered = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kLow3v3, f.in, true), ct::Reason::None);
    f.tick(r, 400000);
    CHECK_EQ(r.state(), ct::State::Done);
    unsigned low = 0, skipped = 0;
    for (const auto& s : r.steps()) {
        if (ct::unit_of(s) != ct::Unit::PdLow) continue;
        ++low; skipped += s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::NeedsExternalPower;
    }
    CHECK_EQ(low >= 1, true); CHECK_EQ(skipped, low);
    for (const auto& c : f.choices) CHECK_EQ(c.mv >= 5000, true);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.rescans, 0); CHECK_EQ(f.min_vbus >= 4000, true);
    CHECK_EQ(f.seq.front(), 'l');
    // the same list on a HID-powered K2 runs the low rows (nothing changes there)
    Fake g; low_pps_caps(g); ct::Runner s(g);
    CHECK_EQ(s.start(g.caps, kLow3v3, g.in, true), ct::Reason::None);
    g.tick(s, 400000);
    bool low_asked = false;
    for (const auto& c : g.choices) low_asked |= c.mv < 5000;
    CHECK_EQ(low_asked, true);
    CHECK_EQ(g.holds_legacy, 0);   /* a PD-silent hold is the self-powered kind; the Pd holds are the legacy exit's */ CHECK_EQ(g.detaches > 0, true);
}
// A Soft_Reset the source never answers: the Pd unit fails as "no PD after re-attach", the run still ends, VBUS is never cut.
static void test_self_powered_soft_reset_without_caps_fails_the_unit() {
    Fake f; f.in.self_powered = true; f.silent_after_rd = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason(r, ct::Group::Pd, ct::Reason::NoReattach) + count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Fail, ct::Reason::NoReattach, false) > 0, true);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
}
// A Legacy unit whose charger stays in PD is blocked once and not retried with a CC open: the run goes on, no detach.
static void test_self_powered_blocked_legacy_unit_never_detaches() {
    Fake f; f.in.self_powered = true; f.stays_pd = true; ct::Runner r(f);
    wait_quiet();
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Skip, ct::Reason::BlockedByPd, false) > 0, true);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.holds_legacy, 1); CHECK_EQ(f.min_vbus >= 4000, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
}
// Cancelling in the middle of a silent hold gives the PD policy back (a hold, not a rescan) and ends Stopped.
static void test_self_powered_cancel_in_a_legacy_hold_restores_pd() {
    Fake f; f.in.self_powered = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Qc2), {ct::Unit::Qc2}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.holds_legacy == 1; }), true);
    r.cancel(f.in);
    CHECK_EQ(r.state(), ct::State::Stopped);
    CHECK_EQ(f.holds_pd, 1); CHECK_EQ(f.rescans, 0); CHECK_EQ(f.detaches, 0);
}
// k2/selfpower-pd-contract: a self-powered K2 that took the source's 5 V contract at boot has the caps in hand at START. The
// PD rows are planned from them (no detach, no "not advertised"), and the evidence carries them.
static void test_self_powered_start_plans_from_the_held_caps() {
    Fake f; f.in.self_powered = true; f.in.pd_seen_attach = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(r.evidence().num_pdos > 0, true);
    for (const auto& s : r.steps()) if (ct::unit_of(s) == ct::Unit::Pd) CHECK_EQ(s.verdict == ct::Verdict::Skip, false);
    f.tick(r, 100000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_reason(r, ct::Group::Pd, ct::Reason::PdGaveUp), 0u);
}
// The source gave PD up before START (caps heard earlier in this attach, none now): the PD rows say so instead of "not advertised".
static void test_self_powered_start_without_caps_but_pd_seen_says_pd_gave_up() {
    Fake f; f.in.self_powered = true; f.in.pd_seen_attach = true; f.caps.valid = false; f.silent_after_rd = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Skip, ct::Reason::PdGaveUp, false) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Skip, ct::Reason::NoOffer, false), 0u);
    CHECK_EQ(f.detaches, 0); CHECK_EQ(f.min_vbus >= 4000, true);
    CHECK_EQ(ct::name(ct::Reason::PdGaveUp) != nullptr && ct::name(ct::Reason::PdGaveUp)[0] != 0, true);
}
// Not a self-powered K2, or no PD ever seen: unchanged, a missing list is "not advertised".
static void test_missing_caps_without_the_self_power_evidence_stay_not_advertised() {
    for (int mode = 0; mode < 2; ++mode) {
        Fake f; f.caps.valid = false; f.silent_after_rd = true;
        f.in.self_powered = mode == 1;            // 0: HID-powered with PD seen; 1: self-powered, PD never seen
        f.in.pd_seen_attach = mode == 0;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason(r, ct::Group::Pd, ct::Reason::PdGaveUp), 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Pd, ct::Verdict::Skip, ct::Reason::NoOffer, false) > 0, true);
    }
}

// ---- the cable identity (Ra mode + spoof) follows the unit mode (Baseus 70W, 2026-11-07, pattern ra-disables-legacy) ----------
// The Ra mode makes a charger ask for the cable's identity, and the Baseus then ignores the D+/D- handshakes for the whole run:
// 27 pass / 16 fail with the cable off, 1 pass / 27 fail with the EPR identity. The identity belongs to the Pd-mode units only:
// every Legacy attach asks for it off, every Pd attach for it on, before the attach itself.
static void test_identity_follows_the_unit_mode() {
    Fake f; f.ra_on = true; f.ra_dead_legacy = true; ct::Runner r(f);   // the START armed the identity; the charger is deaf to D+/D- under it
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Pd3Fixed), {ct::Unit::Pd, ct::Unit::Qc2, ct::Unit::Qc3});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.ra_dead_fc, 0);                                                                     // not one handshake went out under the Ra mode
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Fail) + count_unit_verdict(r, ct::Unit::Qc3, ct::Verdict::Fail), 0u);
    CHECK_EQ(f.ra_log == "Rr", true);                                                              // Pd attach on, the one shared Legacy attach off
    CHECK_EQ(f.ra_at_attach.substr(0, 2) == "R-", true);                                           // the state was set BEFORE each attach
}
// A Legacy unit before the Pd one: off for it, on again for the Pd attach (the identity has to answer the cable discovery there).
static void test_identity_is_back_for_the_pd_unit_after_a_legacy_one() {
    Fake f; f.ra_on = true; f.ra_dead_legacy = true; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Qc2) | ct::bit(A::Pd3Fixed), {ct::Unit::Qc2, ct::Unit::Pd});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(seq_of(f) == "DLhDPD", true);   // Legacy unit, its exit contract (h), Pd unit, then the closing detach
    CHECK_EQ(f.ra_log == "rR", true);
    CHECK_EQ(f.ra_at_attach.substr(0, 2) == "-R", true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);
    CHECK_EQ(f.ra_on, true);   // the run ends the way its last unit left it; the page's release_run drops the rest
}
// The full default order: every attach finds the identity matching its mode (Pd and PdLow with it, every Legacy attach without).
static void test_identity_matches_every_attach_of_the_default_order() {
    Fake f; f.ra_on = true; f.ra_dead_legacy = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::Options{.selected = ~0u}, f.in, true), ct::Reason::None);
    for (unsigned n = 0; n < 600000 && r.state() != ct::State::Done; n += 100) f.tick(r, 100);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.ra_dead_fc, 0);
    std::string modes;   // the attach calls only (a detach is not one)
    for (const char c : f.seq) if (c == 'P' || c == 'L') modes.push_back(c);
    CHECK_EQ(modes.size(), f.ra_at_attach.size());
    // The run's closing Pd attach (end_legacy) is not a unit attach: the identity is not asked for there, so it may find either.
    for (size_t n = 0; n + 1 < modes.size() && n < f.ra_at_attach.size(); ++n)
        CHECK_EQ(f.ra_at_attach[n] == 'R', modes[n] == 'P');
}
// A self-powered K2 never detaches (pinned Rd, no CC open), so the boot-time Ra stays for the whole run: the Runner asks for nothing.
static void test_self_powered_run_never_touches_the_identity() {
    Fake f; f.in.self_powered = true; f.ra_on = true; ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Qc2), {ct::Unit::Pd, ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(seq_of(f) == "hlh", true);
    CHECK_EQ(f.ra_log.empty(), true);
    CHECK_EQ(f.ra_on, true);
}

// ---- re-announced list after the cable discovery (pattern reannounce-after-cable-discovery) ------
// A Baseus-like 70 W source (EnerCore CJ11, hardware 2026-11-07, top plug, HID-powered): the first list is 5/9/12/15 V 3 A,
// 20 V 3.5 A and one PPS APDO 3.3-11 V 3.3 A. After the SOP' cable query it announces again with the PPS at 5 A (and, in the
// shifted variant, a wider APDO ahead of it).
static constexpr uint32_t kPps11v = 0xc0000000u | (110u << 17) | (33u << 8);   // PPS 3.3-11 V, current field ORed in (50 mA)
static pd::SourceCaps baseus70_caps() {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 6; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | (n == 4 ? 350 : 300));
    c.pdos[5] = pd::decode_pdo(kPps11v | 66);
    return c;
}
// The same list announced again: same fixed PDOs, the PPS APDO at 5 A. `shifted` puts a 3.3-21 V APDO in front of it (PDO 6).
static pd::SourceCaps baseus70_reannounced(bool shifted) {
    pd::SourceCaps c = baseus70_caps();
    if (!shifted) { c.pdos[5] = pd::decode_pdo(kPps11v | 100); return c; }
    c.num_pdos = 7;
    c.pdos[5] = pd::decode_pdo(0xc0000000u | (210u << 17) | (33u << 8) | 66);
    c.pdos[6] = pd::decode_pdo(kPps11v | 100);
    return c;
}
static bool a_pd_row_is_running(const ct::Runner& r) {
    for (const auto& s : r.steps()) if (s.group == ct::Group::Pd && s.verdict == ct::Verdict::Running) return true;
    return false;
}
// Before any PD row has started the plan follows the new list completely: the shifted slot, the wider APDO as rows of its own.
static void test_reannounce_before_the_first_row_replans() {
    Fake f; f.caps = baseus70_caps(); f.grown = baseus70_reannounced(true);
    f.grow_after_ms = 500; f.contract_delay_ms = 100;   // inside the baseline (500 ms settle after the contract), before the first row
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 170000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(only_pass_or_skip(r), true);
    CHECK_EQ(r.evidence().num_pdos, 7);
    unsigned wide = 0, narrow = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Pps || s.hunt) continue;
        wide += s.pos == 6; narrow += s.pos == 7;
        if (s.pos == 7) CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 5000);   // the row carries the current of the list in hand
        CHECK_EQ(s.verdict, ct::Verdict::Pass);
    }
    CHECK_EQ(wide > 0, true); CHECK_EQ(narrow > 0, true);
}
// A row is already out when the list comes again (the SOP' query runs beside the first row): nothing is re-planned, the rows
// that are still to run follow the new slots and currents.
static void test_reannounce_during_the_first_row_follows_the_new_slots() {
    for (const bool shifted : {false, true}) {
        Fake f; f.caps = baseus70_caps();
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r); }), true);
        f.caps = baseus70_reannounced(shifted); f.caps.valid = true;
        f.tick(r, 170000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        CHECK_EQ(only_pass_or_skip(r), true);
        CHECK_EQ(r.evidence().num_pdos, shifted ? 7 : 6);
        const uint8_t pps_slot = shifted ? 7 : 6;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Pps) continue;
            CHECK_EQ(s.pos, pps_slot); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 5000);
        }
        // No request goes to the slot that now holds the wider APDO (the old PPS slot); the PPS requests all use the new one.
        unsigned at_pps = 0;
        for (const auto& c : f.choices) { if (shifted) CHECK_EQ(c.pos != 6, true); at_pps += c.pos == pps_slot; }
        CHECK_EQ(at_pps > 0, true);
    }
}
// A list that is not a superset of the plan re-plans per row (pattern budget-reannounce-mid-run): the rows it no longer offers
// are withdrawn by the source and the rest follow and run. Only another wire revision is still "offers changed".
static void test_a_genuinely_different_list_replans_per_row_but_another_revision_is_caps_changed() {
    for (unsigned variant = 0; variant < 4; ++variant) {
        Fake f; f.caps = baseus70_caps();
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r); }), true);
        pd::SourceCaps c = baseus70_reannounced(false);
        if (variant == 0) c.pdos[4] = pd::decode_pdo(((20000u / 50) << 10) | 200);          // 20 V 3.5 A -> 2 A
        if (variant == 1) c.pdos[5] = pd::decode_pdo(0xc0000000u | (90u << 17) | (33u << 8) | 100);   // PPS 3.3-9 V
        if (variant == 2) { c.pdos[3] = c.pdos[4]; c.pdos[4] = c.pdos[5]; c.num_pdos = 5; c.pdos[5] = {}; }   // the 15 V PDO is gone
        if (variant == 3) c.spec_rev = 1;
        f.caps = c; f.caps.valid = true;
        f.tick(r, 170000);
        CHECK_EQ(r.state(), ct::State::Done);
        if (variant == 3) {   // another wire revision: a different charger, "offers changed" as before
            CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged) > 0, true);
            continue;
        }
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        if (variant == 0) {
            // 20 V 3.5 A -> 2 A is only a current drop: per the 2026-11-09 decision the fixed row keeps its row and runs
            // at the new, lower current word - nothing is withdrawn.
            CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
            for (const auto& s : r.steps())
                if (s.mv == 20000 && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 2000u); }
        } else {
            CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn) > 0, true);
        }
        CHECK_EQ(only_pass_or_skip(r), true);
        CHECK_EQ(f.replans.empty(), variant == 0);   // a word-only change is not a re-plan
    }
}

// ---- pattern budget-reannounce-mid-run: a mid-run re-announce that drops one offer re-plans the PD rows per row ----
// Anker 2-way splitter behind a Baseus 140 W (2026-11-09): first list 5/9/15 V 1.5 A + 20 V 2.5 A; ~4 s into
// the run it re-split its budget with the dock on its other output and re-announced 5 V 1.5 A, 9 V 3 A, 15 V 3 A (20 V gone).
static pd::SourceCaps splitter_caps() {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 4; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 15000, 20000}, mas[] = {150, 150, 150, 250};
    for (unsigned n = 0; n < 4; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | mas[n]);
    return c;
}
static pd::SourceCaps splitter_reannounced() {   // 20 V withdrawn, 9 V and 15 V raised to 3 A
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 3; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 15000}, mas[] = {150, 300, 300};
    for (unsigned n = 0; n < 3; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | mas[n]);
    return c;
}
static pd::SourceCaps splitter_without_9v() {   // the first list with the 9 V PDO gone: 5/15/20 V
    pd::SourceCaps c = splitter_caps();
    c.num_pdos = 3; c.pdos[1] = c.pdos[2]; c.pdos[2] = c.pdos[3]; c.pdos[3] = {};
    return c;
}
static const ct::Options kSplitterPd = with_units(ct::bit(A::Pd2Fixed) | ct::bit(A::Pd3Fixed), {ct::Unit::Pd});
// The re-announce lands between rows (while the 9 V row is in flight) or while the 15 V row is in flight: the 15 V row follows
// the new list and passes at the new 3 A word, the 20 V row is withdrawn by the source, the unit is not ended, one re-plan ran.
// The rows run from the top voltage down (20 V, 15 V, 9 V, 5 V), so the splitter's re-split lands on the 20 V row in
// flight (when 0): it is withdrawn, 15 V and 9 V follow the new list at the new 3 A word, 5 V runs last. When it lands
// later, with the 15 V row in flight (when 1), the 20 V rows have already passed and nothing is withdrawn.
static void test_midrun_reannounce_dropping_one_offer_replans_per_row() {
    for (const unsigned when : {0u, 1u}) {
        Fake f; f.caps = splitter_caps();
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
        if (when == 0) CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 20000; }), true);
        else CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
        f.caps = splitter_reannounced();
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        unsigned v15 = 0, v20 = 0;
        for (const auto& s : r.steps()) {
            if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 3000u); ++v15; }
            if (s.mv == 20000) {
                if (when == 0) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); }
                else CHECK_EQ(s.verdict, ct::Verdict::Pass);   // already run
                ++v20;
            }
        }
        CHECK_EQ(v15, 1u); CHECK_EQ(v20, 1u);
        // The 15 V request went to the new slot (PDO 3) in the re-planned case, one Request per row, never two in flight.
        unsigned at15 = 0;
        for (const auto& c : f.choices) if (c.pos == 3 && c.mv == 15000) ++at15;
        CHECK_EQ(at15, 1u);
        if (when == 0) {
            CHECK_EQ(f.pd_requests, 4u);   // 20 V (in flight when the list changed), 15 V, 9 V, 5 V: the re-plan sent no Request of its own
            CHECK_EQ(f.replans.size(), 1u);
            CHECK_EQ(f.replans[0][1] >= 1u, true);   // the 20 V row withdrawn in the one re-plan
            CHECK_EQ(r.evidence().rebalanced, 1u);
            CHECK_EQ(f.plan_changes >= 1, true);
        }
    }
}
// The row in flight when the list changes loses its offer (here the 15 V PDO is withdrawn while the 15 V row runs): it ends as
// withdrawn and is released to 5 V (the sink's single-Request gate serialises that release); the rows still offered follow the
// new list and run.
static void test_midrun_reannounce_withdrawing_the_row_in_flight_ends_it_and_releases() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
    const unsigned releases_before = f.releases;
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 3; c.raw_header = 0x7181;
    c.pdos[0] = pd::decode_pdo((100u << 10) | 150);   // 5 V 1.5 A
    c.pdos[1] = pd::decode_pdo((180u << 10) | 150);   // 9 V 1.5 A
    c.pdos[2] = pd::decode_pdo((400u << 10) | 250);   // 20 V 2.5 A: the 15 V PDO is withdrawn
    f.caps = c;
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    for (const auto& s : r.steps()) {
        if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); }
        if (s.mv == 20000 && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(s.pos, 4u); }   // it ran first, before the list changed
        if (s.mv && s.mv < 15000) CHECK_EQ(s.verdict, ct::Verdict::Pass);   // 9 V and 5 V run after it, on the new list
    }
    CHECK_EQ(f.releases > releases_before, true);   // the withdrawn row was released to 5 V
    CHECK_EQ(f.in.vbus_mv, f.end_vbus());
    CHECK_EQ(f.replans.size(), 1u);
    CHECK_EQ(f.replans[0][1] >= 1u, true);   // the row in flight counted as withdrawn
}
// A withdrawn PDO that comes back revives its rows (pending again, not left as withdrawn), as long as the unit has not ended;
// several re-announces in one run are normal (re-plan each time, no counter that gives up).
// The rows run top-down, so the 9 V PDO (still pending) is the one that goes away while the 15 V row is in flight.
static void test_a_withdrawn_pdo_that_comes_back_revives_its_rows() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
    f.caps = splitter_without_9v(); f.tick(r, 100);   // 9 V withdrawn
    CHECK_EQ(f.replans.size(), 1u);
    f.caps = splitter_caps(); f.tick(r, 100);   // the splitter re-balanced back: the 9 V PDO is offered again
    CHECK_EQ(f.replans.size(), 2u);
    f.caps = splitter_without_9v(); f.tick(r, 100);   // and away again
    CHECK_EQ(f.replans.size(), 3u);
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(r.evidence().rebalanced, 3u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(f.replans[1][2] >= 1u, true);   // the second re-plan brought the 9 V row back
    unsigned v9 = 0, v15 = 0;
    for (const auto& s : r.steps()) {
        if (s.mv == 9000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); ++v9; }
        if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); ++v15; }
    }
    CHECK_EQ(v9, 1u); CHECK_EQ(v15, 1u);   // the third re-announce withdrew it again before it ran; the 15 V row passed
}
// A re-announce that places no PD row at all - the row in flight included - is a re-split like any other (2026-11-17): every
// row it drops is withdrawn by the source, the re-split is counted, and only a changed wire revision is "offers changed".
static void test_a_reannounce_that_places_no_row_is_a_resplit_not_offers_changed() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests >= 1; }), true);   // the 20 V row (the first, top-down) is in flight
    f.caps = splitter_reannounced(); f.caps.num_pdos = 1;
    f.caps.pdos[0] = pd::decode_pdo((240u << 10) | 300);   // only a 12 V 3 A PDO: no offered voltage matches any row (not even the 5 V row in flight)
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn) >= 4u, true);
    CHECK_EQ(f.replans.size(), 1u);
    CHECK_EQ(r.evidence().rebalanced, 1u);
}

// ---- k2/resplit-all (2026-11-17): the Anker 2-way splitter trace ----
// Caps 5/9/12/15/20 V at 1.5 A. The rows run top-down; after the 20 V row passed the splitter re-announced 5 V 1.5 A + 9 V 3 A (the
// other port took the budget): 15 V and 12 V were gone. That is a re-split like any other:
// those rows are Withdrawn, the 9 V and 5 V rows run on the new list, then the unit stays open for kWithdrawnWaitMs for the offer to
// come back, then closes.
static pd::SourceCaps anker_caps() {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 5; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | 150);
    return c;
}
static pd::SourceCaps anker_resplit() {   // 5 V 1.5 A + 9 V 3 A
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 2; c.raw_header = 0x7181;
    c.pdos[0] = pd::decode_pdo((100u << 10) | 150);
    c.pdos[1] = pd::decode_pdo((180u << 10) | 300);
    return c;
}
static bool row_passed(const ct::Runner& r, unsigned mv) {
    for (const auto& s : r.steps()) if (s.mv == mv && !s.hunt && s.verdict == ct::Verdict::Pass) return true;
    return false;
}
// Runs the trace to the moment the splitter re-announces (the 20 V row just passed) and returns the time of the re-announce.
static uint32_t anker_to_resplit(Fake& f, ct::Runner& r) {
    f.caps = anker_caps();
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return row_passed(r, 20000); }), true);
    const uint32_t at = f.in.now;
    f.caps = anker_resplit();
    return at;
}
static unsigned anker_pending_rows(const ct::Runner& r) {   // the rows the re-split drops: 15 V, 12 V
    unsigned n = 0;
    for (const auto& s : r.steps()) if (s.mv >= 12000 && s.group == ct::Group::Pd && s.verdict == ct::Verdict::Pending) ++n;
    return n;
}
// (a) The re-announce drops the rows still to run at the top and the offer never comes back: the rows end Withdrawn - not
// CapsChanged - after the bounded wait, which the unit sits out once the rows the new list still offers (9 V, 5 V) have run (it
// closes no earlier than kWithdrawnWaitMs after the last of them).
static void test_resplit_dropping_the_pending_top_rows_waits_then_ends_withdrawn() {
    Fake f; ct::Runner r(f);
    anker_to_resplit(f, r);
    CHECK_EQ(anker_pending_rows(r), 2u);
    uint32_t closed_at = 0, last_row_at = 0;
    for (unsigned n = 0; n < 120000 && r.state() != ct::State::Done; n += 100) {
        f.tick(r, 100);
        if (!last_row_at && row_passed(r, 5000)) last_row_at = f.in.now;
        if (!closed_at && (r.state() == ct::State::Detach || r.state() == ct::State::Done)) closed_at = f.in.now;
    }
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 2u);
    CHECK_EQ(anker_pending_rows(r), 0u);
    CHECK_EQ(row_passed(r, 5000), true); CHECK_EQ(row_passed(r, 9000), true); CHECK_EQ(row_passed(r, 20000), true);
    CHECK_EQ(r.evidence().rebalanced, 1u);
    CHECK_EQ(f.replans.size(), 1u);
    if (!f.replans.empty()) CHECK_EQ(f.replans[0][1], 2u);   // the two dropped rows withdrawn in the one re-plan
    CHECK_EQ(last_row_at != 0 && closed_at != 0 && closed_at - last_row_at >= ct::kWithdrawnWaitMs, true);   // the unit waited for the offer
    CHECK_EQ(closed_at - last_row_at < ct::kWithdrawnWaitMs + 10000, true);                                  // ... and not much longer than the bound
}
// (b) The original list comes back inside the wait (the splitter's next re-announce, one 6.6 s period later): the withdrawn rows
// run against it and end exactly as in a run without the re-split; the 20 V row is not run again.
static void test_resplit_with_the_offer_back_inside_the_wait_runs_the_rows() {
    Fake c; ct::Runner control(c);   // control: no re-split
    c.caps = anker_caps();
    CHECK_EQ(control.start(c.caps, kSplitterPd, c.in, true), ct::Reason::None);
    c.tick(control, 200000);
    CHECK_EQ(control.state(), ct::State::Done);
    Fake f; ct::Runner r(f);
    anker_to_resplit(f, r);
    f.tick(r, 6600);
    CHECK_EQ(r.state() != ct::State::Done && r.state() != ct::State::Detach, true);   // the unit is still open
    CHECK_EQ(anker_pending_rows(r), 0u);
    f.caps = anker_caps();
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(r.steps().size(), control.steps().size());
    for (size_t n = 0; n < std::min(r.steps().size(), control.steps().size()); ++n) {
        CHECK_EQ(r.steps()[n].verdict, control.steps()[n].verdict);
        CHECK_EQ(r.steps()[n].reason, control.steps()[n].reason);
        CHECK_EQ(r.steps()[n].tries, control.steps()[n].tries);
    }
    CHECK_EQ(row_passed(r, 12000) && row_passed(r, 15000) && row_passed(r, 20000), true);
    CHECK_EQ(r.evidence().rebalanced, 2u);   // away and back
    unsigned at20 = 0;                       // the passed 20 V row was not asked again
    for (const auto& ch : f.choices) if (ch.mv == 20000) ++at20;
    CHECK_EQ(at20, 1u);
}
// (c) The offer comes back only after the unit has closed: the rows stay Withdrawn (nothing is run after the unit's end).
static void test_resplit_with_the_offer_back_after_the_unit_closed_stays_withdrawn() {
    Fake f; ct::Runner r(f);
    anker_to_resplit(f, r);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Detach || r.state() == ct::State::Done; }, 60000), true);
    f.caps = anker_caps();
    f.tick(r, 60000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 2u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(anker_pending_rows(r), 0u);
    CHECK_EQ(r.evidence().rebalanced, 1u);
    CHECK_EQ(row_passed(r, 12000) || row_passed(r, 15000), false);
}
// (d) Another wire revision is still "offers changed": the unit ends at once with CapsChanged, no wait, nothing withdrawn.
static void test_resplit_with_another_spec_revision_is_still_caps_changed() {
    Fake f; ct::Runner r(f);
    const uint32_t at = anker_to_resplit(f, r);
    f.caps.spec_rev = 1;
    uint32_t closed_at = 0;
    for (unsigned n = 0; n < 120000 && r.state() != ct::State::Done; n += 100) {
        f.tick(r, 100);
        if (!closed_at && (r.state() == ct::State::Detach || r.state() == ct::State::Done)) closed_at = f.in.now;
    }
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 5u);   // 15 V, 12 V, 9 V, 5 V and the Xiaomi chain row: everything still pending
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(r.evidence().rebalanced, 0u);
    CHECK_EQ(f.replans.empty(), true);
    CHECK_EQ(closed_at != 0 && closed_at - at < ct::kWithdrawnWaitMs, true);
}
// (A current-only drop on a fixed PDO does NOT count as "places no row": per the 2026-11-09 decision the fixed row whose
// voltage is still offered keeps its row and runs at the new, lower current word - see the fixed-offer test below.)

// ---- review of k2/reannounce-replan (2026-11-09), red first: the re-plan semantics of the mid-run re-announce ----

// A source with one PPS APDO besides the fixed PDOs: 5 V 3 A, 9 V 3 A, APDO lo-hi V at ma50 * 50 mA.
static pd::SourceCaps pps_src_caps(unsigned apdo_ma50 = 100, unsigned apdo_hi_dv = 110, unsigned apdo_lo_dv = 33) {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 3; c.raw_header = 0x7181;
    c.pdos[0] = pd::decode_pdo((100u << 10) | 300);   // 5 V 3 A
    c.pdos[1] = pd::decode_pdo((180u << 10) | 300);   // 9 V 3 A
    c.pdos[2] = pd::decode_pdo(0xc0000000u | (apdo_hi_dv << 17) | (apdo_lo_dv << 8) | apdo_ma50);
    return c;
}
// 5/9/15/20 V, 15 V at v15_ma (10 mA units): a fixed list whose one current can drop.
static pd::SourceCaps four_pdo_caps(unsigned v15_ma) {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 4; c.raw_header = 0x7181;
    const unsigned volts[] = {5000, 9000, 15000, 20000}, mas[] = {300, 300, v15_ma, 300};
    for (unsigned n = 0; n < 4; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | mas[n]);
    return c;
}
// Item 1: only rows of the running unit may be withdrawn or counted as placeable. The APDO disappears during the
// Pd unit and comes back before the PdLow unit runs: the PdLow row stays Pending the whole time (never withdrawn
// for good - revival used to look at the running unit only) and runs when its unit comes.
static void test_a_pps_change_during_the_pd_unit_does_not_withdraw_the_pdlow_rows() {
    {   // the APDO comes back: the PdLow row was never withdrawn and runs
        Fake f; f.caps = pps_src_caps();
        ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd, ct::Unit::PdLow});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 9000; }), true);
        pd::SourceCaps gone = pps_src_caps(); gone.num_pdos = 2;   // the APDO is withdrawn mid-run
        f.caps = gone;
        f.tick(r, 100);
        for (const auto& s : r.steps())
            if (ct::unit_of(s) == ct::Unit::PdLow) CHECK_EQ(s.verdict, ct::Verdict::Pending);   // not withdrawn here
        f.caps = pps_src_caps();   // and back before the PdLow unit
        f.tick(r, 400000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        CHECK_EQ(only_pass_or_skip(r), true);
        unsigned low_pass = 0;
        for (const auto& s : r.steps())
            if (ct::unit_of(s) == ct::Unit::PdLow && s.verdict == ct::Verdict::Pass) ++low_pass;
        CHECK_EQ(low_pass, 1u);   // the 3.3 V row ran and passed
    }
    {   // the APDO stays gone: right after the re-announce the PdLow row is still Pending (red today: Skip/Withdrawn)
        Fake f; f.caps = pps_src_caps();
        ct::Runner r(f);
        const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd, ct::Unit::PdLow});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 9000; }), true);
        pd::SourceCaps gone = pps_src_caps(); gone.num_pdos = 2;
        f.caps = gone;
        const int pc = f.plan_changes;
        f.tick(r, 100);
        for (const auto& s : r.steps())
            if (ct::unit_of(s) == ct::Unit::PdLow) { CHECK_EQ(s.verdict, ct::Verdict::Pending); CHECK_EQ(int(s.reason), int(ct::Reason::None)); }
        CHECK_EQ(f.plan_changes, pc + 1);   // exactly the running unit's own PPS rows were withdrawn; the PdLow rows added no count
    }
}
// Item 2: rebalanced / revision_ / plan_changed() only when a row was withdrawn, came back or moved slot. A
// re-announce that only raises a current (the Xiaomi post-auth 5 -> 6 A) changes nothing for the plan: the count
// stays exactly where it was.
static void test_a_reannounce_that_only_raises_a_current_counts_nothing() {
    Fake f; f.caps = pps_src_caps(100);   // APDO 3.3-11 V 5 A
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 9000; }), true);
    const int pc = f.plan_changes;
    f.caps = pps_src_caps(120);   // the same APDO at 6 A: same slot, same range, more current
    f.tick(r, 100);
    CHECK_EQ(f.plan_changes, pc);            // == : no row moved, withdrew or came back
    CHECK_EQ(r.evidence().rebalanced, 0u);
    CHECK_EQ(f.replans.empty(), true);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    unsigned pps_pass = 0;
    for (const auto& s : r.steps())
        if (s.algorithm == A::Pps && s.verdict == ct::Verdict::Pass && pd::decode_pdo(s.pdo).max_ma == 6000u) {
            ++pps_pass;   // the rows run at the new, higher word
            CHECK_EQ(s.ma, std::min<unsigned>(6000, f.in.cable_ma));
        }
    CHECK_EQ(pps_pass >= 3u, true);
}
// Item 3: a programmable row is still offered when the type matches, its target voltage is inside the new range
// and 1 A still fits the new limit. A PPS current drop 5 A -> 3 A withdraws nothing: every row's current follows the new
// word. A range that no longer covers a target withdraws that row alone.
static void test_a_pps_change_keeps_the_rows_whose_target_still_fits() {
    {   // APDO 3.3-11 V 5 A -> 3.3-11 V 3 A
        Fake f; f.caps = pps_src_caps(100);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 9000; }), true);
        f.caps = pps_src_caps(60);   // 3 A
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        unsigned pps_pass = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Pps) continue;
            CHECK_EQ(s.reason == ct::Reason::Withdrawn, false);
            if (s.verdict == ct::Verdict::Pass && pd::decode_pdo(s.pdo).max_ma == 3000u) { ++pps_pass; CHECK_EQ(s.ma, 3000); }
        }
        CHECK_EQ(pps_pass >= 3u, true);
    }
    {   // APDO 3.3-11 V -> 7-11 V: the 5.2 V row's target is outside the new range, the higher ones run
        Fake f; f.caps = pps_src_caps(100, 110, 33);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 9000; }), true);
        f.caps = pps_src_caps(100, 110, 70);   // 7-11 V
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        unsigned low_out = 0, pps_pass = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Pps) continue;
            if (s.mv < 7000 && s.reason == ct::Reason::Withdrawn) ++low_out;
            if (s.verdict == ct::Verdict::Pass) ++pps_pass;
        }
        CHECK_EQ(low_out >= 1u, true);   // the target below the new range is withdrawn
        CHECK_EQ(pps_pass >= 2u, true);
    }
}
// Item 4 (user decision 2026-11-09): a fixed offer whose current drops (15 V 3 A -> 15 V 1.5 A) keeps its row: it
// runs at the new, lower current word and the card notes the reduced current. Only a voltage that is no longer
// offered is Withdrawn. A word-only change is not a re-plan: the count stays 0.
static void test_a_fixed_offer_whose_current_drops_keeps_its_row_at_the_lower_word() {
    Fake f; f.caps = four_pdo_caps(300);   // 15 V 3 A
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests >= 2; }), true);   // the 5 V row done, the 9 V row in flight
    f.caps = four_pdo_caps(150);   // 15 V 1.5 A: only the current drops
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(r.evidence().rebalanced, 0u);   // a word-only change is not a re-plan
    CHECK_EQ(f.replans.empty(), true);   // no re-plan was logged for it either
    for (const auto& s : r.steps())
        if (s.mv == 15000 && !s.hunt) {
            CHECK_EQ(s.verdict, ct::Verdict::Pass);
            CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 1500u);   // the reduced current is on the row / the card
        }
    unsigned at15 = 0;
    for (const auto& ch : f.choices) if (ch.pos == 3 && ch.mv == 15000) ++at15;
    CHECK_EQ(at15, 1u);
}
// Item 5: a revived row actually runs and passes (the withdrawn PDO comes back and its rows are pending again).
static void test_a_revived_row_actually_runs_and_passes() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
    f.caps = splitter_without_9v(); f.tick(r, 100);   // 9 V withdrawn (it is still pending: the rows run top-down)
    CHECK_EQ(f.replans.size(), 1u);
    f.caps = splitter_caps(); f.tick(r, 100);   // 9 V back: the row is pending again
    CHECK_EQ(f.replans.size(), 2u);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    for (const auto& s : r.steps())
        if (s.mv == 9000 && !s.hunt) CHECK_EQ(s.verdict, ct::Verdict::Pass);   // the revived row ran and passed
    CHECK_EQ(r.evidence().rebalanced, 2u);
}
// Item 5: a "between rows" re-announce - the list changes while the runner is in Releasing (after a row finished,
// before the next one) or in the Baseline - re-plans the pending rows, with the counts exactly right.
static void test_a_reannounce_between_rows_replans_with_the_counts_exact() {
    {   // a tick in Releasing: the 20 V row (the first, top-down) is done, its release is in progress
        Fake f; f.caps = splitter_caps();
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Releasing && f.pd_requests >= 1; }), true);
        const int pc = f.plan_changes;
        pd::SourceCaps no15 = splitter_caps();   // 15 V withdrawn (a row still to run), 20 V moves to slot 3
        no15.num_pdos = 3; no15.pdos[2] = no15.pdos[3]; no15.pdos[3] = {};
        f.caps = no15;
        f.tick(r, 100);
        CHECK_EQ(f.replans.size(), 1u);
        CHECK_EQ(f.plan_changes, pc + 1);   // == : exactly one re-plan
        CHECK_EQ(r.evidence().rebalanced, 1u);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        unsigned v20 = 0, v15 = 0;
        for (const auto& s : r.steps()) {
            if (s.mv == 20000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); ++v20; }   // it ran before the list changed
            if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); ++v15; }
        }
        CHECK_EQ(v20, 1u); CHECK_EQ(v15, 1u);
    }
    {   // a tick in the first Baseline (no PD row has started): the plan is rebuilt from the new list, no re-plan count
        Fake f; f.caps = splitter_caps();
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Baseline && f.attaches_pd >= 1 && f.pd_requests == 0; }), true);
        const int pc = f.plan_changes;
        f.caps = splitter_reannounced();
        f.tick(r, 100);
        CHECK_EQ(f.replans.empty(), true);
        CHECK_EQ(r.evidence().rebalanced, 0u);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
        CHECK_EQ(only_pass_or_skip(r), true);
        unsigned v20 = 0;
        for (const auto& s : r.steps()) if (s.mv == 20000) ++v20;
        CHECK_EQ(v20, 0u);   // replanned from the new list: no 20 V rows in the plan at all
    }
}
// Nit: a row whose offer only moved slot is re-queued, not Withdrawn - the row in flight included (an APDO
// inserted ahead of its fixed PDO moves it from slot 3 to slot 4: the running row finishes at the new slot).
static void test_a_slot_only_move_of_the_row_in_flight_requeues_it() {
    Fake f; f.caps = splitter_caps();   // 5/9/15/20 V at slots 1..4
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 5; c.raw_header = 0x7181;
    c.pdos[0] = pd::decode_pdo((100u << 10) | 150);   // 5 V 1.5 A
    c.pdos[1] = pd::decode_pdo((180u << 10) | 150);   // 9 V 1.5 A
    c.pdos[2] = pd::decode_pdo(0xc0000000u | (210u << 17) | (33u << 8) | 66);   // a PPS APDO inserted at slot 3
    c.pdos[3] = pd::decode_pdo((300u << 10) | 150);   // 15 V 1.5 A, now slot 4
    c.pdos[4] = pd::decode_pdo((400u << 10) | 250);   // 20 V 2.5 A, slot 5
    f.caps = c;
    f.in.pd.pos = 4;   // the sink answered the re-announce by re-requesting the held 15 V at its new slot
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    for (const auto& s : r.steps())
        if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(s.pos, 4u); }   // re-queued at the new slot
    CHECK_EQ(r.evidence().rebalanced, 1u);   // the slot move is the one re-plan
    unsigned at15 = 0;
    for (const auto& ch : f.choices) if (ch.mv == 15000) ++at15;
    CHECK_EQ(at15, 1u);   // the row in flight was not ended and re-asked
}

// ---- Restart rules for a mid-run re-announce (user decision 2026-11-09), red first ----

// Rule 1 (settle first): two lists 300 ms apart -> ONE Request for the next row, sent only after the SECOND list has
// been unchanged for kListSettleMs; each list arriving inside the window restarts it.
static void test_two_lists_300ms_apart_send_one_request_after_the_second_settles() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.pd_requests >= 1 && r.steps()[r.index()].verdict == ct::Verdict::Pass; }), true);   // the 20 V row passed
    f.caps = splitter_without_9v();   // list 1: 9 V withdrawn (a row still to run), 15 V moves to slot 2
    f.tick(r, 300);
    const uint32_t t1 = f.in.now;
    pd::SourceCaps again = splitter_without_9v();
    again.pdos[1] = pd::decode_pdo((300u << 10) | 250);   // list 2, 300 ms after list 1: a word-only change on 15 V
    f.caps = again;
    f.tick(r, 30000);
    unsigned at15 = 0; uint32_t t15 = 0;
    for (unsigned n = 0; n < f.choices.size(); ++n)
        if (f.choices[n].mv == 15000) { ++at15; t15 = f.req_times[n]; }
    CHECK_EQ(at15, 1u);                                  // one Request for the 15 V row (the next one), not two
    CHECK_EQ(t15 >= t1 + ct::kListSettleMs, true);       // ... and only after the second list settled
    f.tick(r, 200000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(f.replans.size(), 1u);   // only list 1 (9 V withdrawn) was a re-plan; the word-only list 2 was not logged
    unsigned v20 = 0, v9 = 0;
    for (const auto& s : r.steps()) {
        if (s.mv == 20000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); ++v20; }
        if (s.mv == 9000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); ++v9; }
    }
    CHECK_EQ(v20, 1u); CHECK_EQ(v9, 1u);
}
// Item 7 + rule 2: a re-split during row 0 (the 20 V row, top-down) delivered as a COMPLETE EPR_Source_Capabilities (outside the
// K2's own EPR entry/exit - Epr is not selected, epr_stage_ == 0) is a re-announce like any other and goes through the per-row
// re-plan: row 0 restarts at the new current word and passes with tries = 0 (a restart is not a try), the still
// offered rows follow at their new words, only the dropped 15 V is Withdrawn, nothing ends CapsChanged.
static void test_a_complete_epr_reannounce_during_row_0_restarts_the_row() {
    Fake f; f.caps = four_pdo_caps(300);   // 5/9/15/20 V 3 A, SPR list, no EPR bit
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 20000; }), true);
    pd::SourceCaps e; e.valid = true; e.spec_rev = 2; e.active_cc = 1; e.raw_header = 0x7181;
    e.epr = true; e.epr_partial = false; e.num_pdos = 8;   // a complete 8-PDO EPR_Source_Capabilities
    e.pdos[0] = pd::decode_pdo((100u << 10) | 150);   // 5 V 1.5 A
    e.pdos[1] = pd::decode_pdo((180u << 10) | 150);   // 9 V 1.5 A
    e.pdos[2] = pd::decode_pdo((400u << 10) | 150);   // 20 V 1.5 A: the 15 V PDO is gone
    e.pdos[7] = pd::decode_pdo((560u << 10) | 400);   // EPR 28 V 4 A at position 8
    f.caps = e;
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    for (const auto& s : r.steps()) {
        if (s.mv == 20000 && !s.hunt) {
            CHECK_EQ(s.verdict, ct::Verdict::Pass);
            CHECK_EQ(s.tries, 0u);                             // the restart is not a try
            CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 1500u);     // row 0 runs at the new, lower current word
        }
        if (s.mv == 5000 || s.mv == 9000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 1500u); }
        if (s.mv == 15000) { CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Withdrawn); }
    }
    CHECK_EQ(r.evidence().rebalanced, 1u);
    CHECK_EQ(f.replans.size(), 1u);
}
// Item 6 (the A3 run): a re-split during the 20 V row (the first, top-down) keeps the 15/20/28 V rows at the new, lower current
// words and withdraws only the PPS rows; no row ends CapsChanged.
static void test_a_resplit_during_20v_keeps_15_20_28_at_the_new_words_and_withdraws_pps() {
    Fake f; f.in.cap_mv = 36000; f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true;
    pd::SourceCaps full; full.valid = true; full.spec_rev = 2; full.active_cc = 1; full.raw_header = 0x7181;
    full.epr = true; full.num_pdos = 8;   // 5/9/12/15 V 3 A, 20 V 5 A, PPS 3.3-11 V 5 A (slot 7), EPR 28 V 5 A (slot 8)
    const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) full.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | (n == 4 ? 500u : 300u));
    full.pdos[5] = pd::decode_pdo(0xc0000000u | (110u << 17) | (33u << 8) | 100);
    full.pdos[7] = pd::decode_pdo((560u << 10) | 500);
    f.caps = full;
    ct::Runner r(f);
    const auto o = with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Pps) | ct::bit(A::Epr), {ct::Unit::Pd});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 20000; }), true);
    pd::SourceCaps cut = full;   // the re-split: 15 V 1.5 A, 20 V 4.1 A, the PPS APDO gone, EPR 28 V 4 A
    cut.pdos[3] = pd::decode_pdo((300u << 10) | 150);
    cut.pdos[4] = pd::decode_pdo((400u << 10) | 410);
    cut.pdos[5] = {};
    cut.pdos[7] = pd::decode_pdo((560u << 10) | 400);
    f.caps = cut;
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    unsigned pps_w = 0;
    for (const auto& s : r.steps()) {
        if (s.mv == 15000 && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 1500u); }
        if (s.mv == 20000 && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 4100u); }
        if (s.algorithm == A::Epr && s.mv == 28000) { CHECK_EQ(s.verdict, ct::Verdict::Pass); CHECK_EQ(pd::decode_pdo(s.pdo).max_ma, 4000u); }
        if (s.algorithm == A::Pps && s.reason == ct::Reason::Withdrawn) ++pps_w;
    }
    CHECK_EQ(pps_w >= 1u, true);   // only the PPS rows were withdrawn
    CHECK_EQ(r.evidence().rebalanced >= 1u, true);
}
// Rule 4 (end-of-unit sweep): a list restored before the unit ends runs the rows that came back - the Withdrawn 9 V
// row is re-checked once against the list in hand (after a settle) and runs, not left as withdrawn.
static void test_a_list_restored_before_the_unit_ends_runs_the_withdrawn_rows() {
    Fake f; f.caps = splitter_caps();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, kSplitterPd, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 15000; }), true);
    f.caps = splitter_without_9v(); f.tick(r, 100);   // 9 V withdrawn
    CHECK_EQ(f.replans.size(), 1u);
    CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].mv == 5000; }), true);
    f.caps = splitter_caps();   // the splitter re-balanced back before the unit ended: 9 V offered again
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    unsigned v9_pass = 0;
    for (const auto& s : r.steps())
        if (s.mv == 9000 && !s.hunt) { CHECK_EQ(s.verdict, ct::Verdict::Pass); ++v9_pass; }
    CHECK_EQ(v9_pass, 1u);   // the restored 9 V row ran before the unit closed
    CHECK_EQ(r.evidence().rebalanced >= 2u, true);
}

// A "load attached" refusal names what latched the inline state (pd::Link::inline_cause()), so a refusal at 0 mA tells a held
// load from a sink's Request without a Black Box dump (the only two causes the link latches on since 2026-11-15).
static void test_an_inline_refusal_names_what_latched_it() {
    Fake f;
    ct::Runner r(f);
    g_stub.log_text.clear();
    r.note_preflight_refusal(ct::Reason::Inline, 5100, "load");
    CHECK_EQ(r.reason(), ct::Reason::Inline);
    CHECK_EQ(g_stub.log_text.find("[TEST] preflight refused: load attached, latched by load (5100 mV)") != std::string::npos, true);
    g_stub.log_text.clear();
    r.note_preflight_refusal(ct::Reason::Inline, 5100);   // no cause known: the plain line
    CHECK_EQ(g_stub.log_text.find("[TEST] preflight refused: load attached (5100 mV)") != std::string::npos, true);
}

// Legacy early end (Baseus 140W deep run): the unit acked the setpoints of its SCP raise rows and VBUS
// never left 5 V; each row cost the 12 s row timeout and the source's own restart after it. The engine's NoChange ends the first raise row,
// the unit's other raise rows are skipped with the same reason, and the 4.5 V / 5 V rows still run.
struct FlatScp { uint32_t total_ms = 0; int requests = 0; std::vector<int> mvs; std::vector<ct::Step> steps; };
static FlatScp run_flat_scp(bool early) {
    Fake f; ct::Runner r(f);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps; f.no_change_proto = fc::Proto::Scp; f.no_change_early = early;
    f.link_guard = true; f.restart_after_flat = true; f.restart_chatter_ms = 6000;   // the unit re-announces PD for about 6 s after its restart
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    return {f.in.now - t0, f.fc_requests, f.fc_mvs, {r.steps().begin(), r.steps().end()}};
}
static void test_scp_ack_without_voltage_ends_early_and_skips_the_raises() {
    const FlatScp now_ = run_flat_scp(true);
    size_t n = 0;
    for (const auto& s : now_.steps) {
        if (s.algorithm != A::Scp) continue;
        switch (n++) {
        case 0: CHECK_EQ(s.verdict, ct::Verdict::Pass); break;                                  // the 5 V detect row stays
        case 1: CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::Request);
                CHECK_EQ(s.detail, uint8_t(fc::Fail::NoChange)); break;
        case 2: CHECK_EQ(s.mv, 12000); CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.reason, ct::Reason::Request);
                CHECK_EQ(s.detail, uint8_t(fc::Fail::NoChange)); break;
        case 3: CHECK_EQ(s.mv, 4500); CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.detail, uint8_t(fc::Fail::NoChange)); break;
        case 4: CHECK_EQ(s.mv, 5000); CHECK_EQ(s.verdict, ct::Verdict::Pass); break;            // the 5 V row still runs
        }
    }
    CHECK_EQ(n, 5u);
    CHECK_EQ(now_.mvs == std::vector<int>({5000, 10000, 4500, 5000}), true);   // the 12 V level is never asked
    // The same unit under the old engine (no early end): every raise row waits out the row timeout and the restart after it.
    const FlatScp then_ = run_flat_scp(false);
    CHECK_EQ(then_.requests, 5);
    std::printf("legacy early end: unit %u ms -> %u ms (requests %d -> %d)\n", then_.total_ms, now_.total_ms, then_.requests, now_.requests);
    CHECK_EQ(then_.total_ms > now_.total_ms + 30000, true);
}
// Baseus FH22 USB-A (2026-12-08): 10 V and 4.5 V acked, VBUS flat, and the set readback never showed the target (the
// 16-bit set is stored, not applied; 0xCA is held at the 5 V floor). Not proven a charger fault: those rows are skipped "set not taken",
// the 12 V row (the same 16-bit set) is skipped with them, 4.5 V (the 8-bit set) still runs, and nothing reads as a fail.
static void test_scp_set_not_taken_is_a_skip_not_a_fail() {
  for (const bool restarts : {false, true}) {   // true: the USB-C port's own output restart after each write session (as the NoChange test)
    Fake f; ct::Runner r(f);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps; f.no_change_proto = fc::Proto::Scp; f.no_change_fail = fc::Fail::SetIgnored; f.link_guard = true;
    if (restarts) { f.restart_after_flat = true; f.restart_chatter_ms = 6000; }
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    size_t n = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Scp) continue;
        CHECK_EQ(s.verdict != ct::Verdict::Fail, true);
        switch (n++) {
        case 1: CHECK_EQ(s.mv, 10000); CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.detail, uint8_t(fc::Fail::SetIgnored)); break;
        case 2: CHECK_EQ(s.mv, 12000); CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.detail, uint8_t(fc::Fail::SetIgnored)); break;
        case 3: CHECK_EQ(s.mv, 4500); CHECK_EQ(s.verdict, ct::Verdict::Skip); CHECK_EQ(s.detail, uint8_t(fc::Fail::SetIgnored)); break;
        case 4: CHECK_EQ(s.mv, 5000); CHECK_EQ(s.verdict, ct::Verdict::Pass); break;
        }
    }
    CHECK_EQ(n, 5u);
    CHECK_EQ(f.fc_mvs == std::vector<int>({5000, 10000, 4500, 5000}), true);
  }
}
// ROADMAP "SCP deep sweep" (user 2026-12-08): a Deep run sweeps the SCP adapter's range like a PPS APDO, one row (kDetailSweep, the
// range in Step::pdo: hi << 16 | lo), after the fixed rows and before the closing 5 V row. Range: 4.5 V (or the adapter's listed min
// if lower; a self-powered K2 stops at 4.5 V) to the listed max, capped by the monitor ceiling and the cable; up only; no load,
// min(listed max, 3 A) per point. Every point is a retarget in the unit's one session; a point the adapter holds at its floor
// ("set not taken") is no fail: it is counted, the sweep goes on.
static std::vector<ct::Step> scp_sweep_rows(const ct::Runner& r) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps()) if (ct::is_scp_sweep(s)) out.push_back(s);
    return out;
}
// The QC3 and UFCS deep sweeps (part C): one row each, Deep only, in the unit's own session (every point a retarget, no load); no record
// cells and no sweep table row (Q6 / Q7: no Results view yet), the row keeps the verdict.
static std::vector<ct::Step> rows_where(const ct::Runner& r, bool (*pred)(const ct::Step&)) {
    std::vector<ct::Step> out;
    for (const auto& s : r.steps()) if (pred(s)) out.push_back(s);
    return out;
}
static std::vector<int> sweep_points(const Fake& f, fc::Proto p, int lo, int top) {   // the retargets of one protocol's sweep, lo .. top
    std::vector<int> all, pts;
    for (size_t i = 0; i < f.fc_mvs.size(); ++i) if (f.protocols[i] == p && f.retarget_log[i]) all.push_back(f.fc_mvs[i]);
    for (size_t i = 0; i + 1 < all.size() && pts.empty(); ++i)   // the sweep starts at lo and steps up next (100 / 200 mV)
        if (all[i] == lo && (all[i + 1] == lo + 100 || all[i + 1] == lo + 200))
            for (size_t j = i; j < all.size() && (pts.empty() || pts.back() != top); ++j) pts.push_back(all[j]);
    return pts;
}
// The card keeps a finished run's rows as they are (report_card_steps): the sweep rows' range words too.
static void card_steps_keep(const ct::Runner& r) {
    std::array<uint8_t, 600> blob{};
    const size_t n = k2::report_card::steps::encode(r.steps(), blob);
    CHECK_EQ(n > 0, true);
    std::array<ct::Step, ct::kMaxSteps> back{};
    CHECK_EQ(k2::report_card::steps::decode(std::span<const uint8_t>(blob.data(), n), back), r.steps().size());
    for (size_t i = 0; i < r.steps().size(); ++i) {
        CHECK_EQ(back[i].pdo, r.steps()[i].pdo);
        CHECK_EQ(ct::is_sweep(back[i]), ct::is_sweep(r.steps()[i]));
    }
}
static void test_qc3_sweep_is_a_deep_check() {
    for (const auto lv : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        Fake f; f.caps = {}; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), lv), f.in, true), ct::Reason::None);
        const auto sw = rows_where(r, ct::is_qc3_sweep);
        CHECK_EQ(sw.size(), lv == ct::Level::Deep && ct::kQc3Sweep ? 1u : 0u);
        if (sw.empty()) continue;
        CHECK_EQ(sw[0].pdo, (ct::kQc3SweepTopMv << 16) | ct::kQc3SweepLoMv);
        const auto rows = rows_of(r, A::Qc3);   // 5, 9, 12, 9, sweep, 5
        CHECK_EQ(rows.size(), 6u);
        if (rows.size() == 6) CHECK_EQ(rows[5].mv, 5000);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
        const auto done = rows_where(r, ct::is_qc3_sweep);
        CHECK_EQ(done[0].verdict, ct::Verdict::Pass);
        const auto pts = sweep_points(f, fc::Proto::Qc3, int(ct::kQc3SweepLoMv), int(ct::kQc3SweepTopMv));
        CHECK_EQ(pts.size(), size_t((ct::kQc3SweepTopMv - ct::kQc3SweepLoMv) / 200 + 1));   // 3.6 .. 12 V, every 200 mV
        for (size_t i = 1; i < pts.size(); ++i) CHECK_EQ(pts[i] - pts[i - 1], 200);
        CHECK_EQ(r.sweep_view().rows.size(), 0u);   // no table row, no cells
        CHECK_EQ(r.sweep_view().points.size(), 0u);
        card_steps_keep(r);
    }
    {   // a self-powered K2 starts at 5 V (the low edge is where latch-off sources cut)
        Fake f; f.caps = {}; f.in.self_powered = true; ct::Runner r(f);
        r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true);
        const auto sw = rows_where(r, ct::is_qc3_sweep);
        if (!sw.empty()) CHECK_EQ(sw[0].pdo & 0xFFFFu, 5000u);
    }
}
// A QC3 sweep point closes at the poll the engine reports its level when the 100 ms before it, all after the last pulse and the last move,
// read steady. A level that swings, a fresh pulse and a level reported too soon after the ask keep the 100 ms after the report.
static void test_qc3_sweep_point_takes_the_engines_quiet_as_its_settle() {
    if (!ct::kQc3Sweep) return;
    struct Case { int swing; bool still; uint32_t nego_ms; uint32_t lo, hi; };
    for (const auto& k : {Case{0, true, 200, 0, 0}, Case{8, true, 200, 400, 520}, Case{0, false, 200, 100, 110}, Case{0, true, 50, 100, 110}}) {
        Fake f; f.caps = {}; f.step_ms = 10; ct::Runner r(f);
        r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true);
        CHECK_EQ(run_until(f, r, [&] { return r.index() < r.steps().size() && ct::is_qc3_sweep(r.steps()[r.index()]) &&
                                               r.steps()[r.index()].verdict == ct::Verdict::Running; }, 200000), true);
        for (int pt = 0; pt < 4; ++pt) {
            const size_t asked = f.fc_mvs.size();
            const int level = f.fc_mvs.back() + 20;
            f.in.fc_state = fc::State::Negotiating; f.in.fc_still = false;
            const uint32_t t0 = f.in.now;
            uint32_t up = 0;
            for (int n = 0; n < 200 && f.fc_mvs.size() == asked; ++n) {
                const uint32_t at = f.in.now - t0;
                f.in.vbus_mv = at < k.nego_ms / 2 && k.nego_ms > 100 ? level - 100 : level + (n & 1 ? k.swing : 0);
                if (at >= k.nego_ms) { f.in.fc_state = fc::State::Active; f.in.fc_still = k.still; if (!up) up = f.in.now; }
                f.tick(r, f.step_ms);
            }
            CHECK_EQ(f.fc_mvs.size(), asked + 1);
            const uint32_t took = f.in.now - up;   // the tick that closed it counts one step
            CHECK_EQ(took >= k.lo && took <= k.hi + 10, true);
            CHECK_EQ(std::abs(int(r.sweep_live().last_err) - 20) <= 5, true);   // the mean of the level alone, no sample of the ramp
        }
    }
}
// The requests a sweep row makes while it runs, in order (PD: the Request's mV; legacy: the request_fc mV). A tick in which the
// row changes is left out, so a row's first or closing request never counts as a sweep move.
static std::vector<int> sweep_requests(Fake& f, ct::Runner& r, bool pd) {
    std::vector<int> out;
    size_t seen = pd ? f.choices.size() : f.fc_mvs.size(), row = SIZE_MAX;
    for (unsigned t = 0; t < 900000 && r.state() != ct::State::Done; t += f.step_ms) {
        const size_t at = r.index();
        if (at != row && !out.empty() && out.back() != -1) out.push_back(-1);   // a new row: no move across rows
        row = at;
        const bool sw = at < r.steps().size() && ct::is_sweep(r.steps()[at]);
        f.tick(r, f.step_ms);
        const size_t n = pd ? f.choices.size() : f.fc_mvs.size();
        for (; seen < n; ++seen) if (sw && r.index() == at) out.push_back(pd ? int(f.choices[seen].mv) : f.fc_mvs[seen]);
    }
    return out;
}
static unsigned downward_moves(const std::vector<int>& v) {
    unsigned n = 0;
    for (size_t i = 1; i < v.size(); ++i) n += v[i] >= 0 && v[i - 1] >= 0 && v[i] < v[i - 1];
    return n;
}
static void test_deep_sweeps_go_up_only() {
    {   // SCP
        Fake f; f.caps = {}; const auto caps = scp_caps_of(5000, 12000, 300, 3000); f.serve_caps = &caps; f.scp_floor_mv = 5000;
        ct::Runner r(f);
        auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep); o.sweep_depth = ctsweep::Depth::Step200;
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const auto v = sweep_requests(f, r, false);
        CHECK_EQ(v.size() > 20, true);
        CHECK_EQ(downward_moves(v), 0u);
    }
    {   // QC3
        Fake f; f.caps = {}; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true), ct::Reason::None);
        const auto v = sweep_requests(f, r, false);
        if (ct::kQc3Sweep) { CHECK_EQ(v.size() > 20, true); CHECK_EQ(downward_moves(v), 0u); }
    }
    {   // UFCS
        Fake f; f.caps = {};
        const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 4000), ufcs_mode(2, 5000, 20000, 1000, 3000)}); f.serve_caps = &caps;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}), ct::Level::Deep), f.in, true), ct::Reason::None);
        const auto v = sweep_requests(f, r, false);
        if (ct::kUfcsSweep) { CHECK_EQ(v.size() > 20, true); CHECK_EQ(downward_moves(v), 0u); }
    }
}
// The QC3 sweep's top is the highest QC2 level that passed in the same run (user 2026-12-15); without QC2 it is kQc3SweepTopMv.
// A QC2 Class B 20 V pass counts too (user 2026-12-15, Q3 = b): the QC3 sweep runs 3.6-20 V.
static void test_qc3_sweep_tops_at_the_qc2_class_b_pass() {
    Fake f; f.caps = {};
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    bool b20 = false;
    for (const auto& s : r.steps()) b20 |= s.algorithm == A::Qc2ClassB && s.mv == 20000 && s.verdict == ct::Verdict::Pass;
    CHECK_EQ(b20, true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].pdo, (20000u << 16) | ct::kQc3SweepLoMv);
    const auto pts = sweep_points(f, fc::Proto::Qc3, int(ct::kQc3SweepLoMv), 20000);
    CHECK_EQ(pts.empty(), false);
    if (!pts.empty()) CHECK_EQ(pts.back(), 20000);
    std::printf("[qc3-top] class B: %zu points, top %d\n", pts.size(), pts.empty() ? 0 : pts.back());
    card_steps_keep(r);
}
// QC2 ran and passed nothing above 5 V (user 2026-12-15, Q4): the QC3 sweep skips as "no QC2 level", nothing swept.
static void test_qc3_sweep_skips_without_a_qc2_level() {
    Fake f; f.caps = {}; f.qc2_refuse_above = 5000;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Skip);
    CHECK_EQ(sw[0].reason, ct::Reason::NoQc2Level);
    CHECK_STR(ct::name(ct::Reason::NoQc2Level), "no QC2 level");
    CHECK_EQ(sweep_points(f, fc::Proto::Qc3, int(ct::kQc3SweepLoMv), int(ct::kQc3SweepTopMv)).size(), 0u);
    for (const auto& s : r.steps()) if (s.algorithm == A::Qc3 && !ct::is_qc3_sweep(s)) CHECK_EQ(s.verdict, ct::Verdict::Pass);   // the QC3 levels still run
    card_steps_keep(r);
}
// QC2 not in the run: the planned 12 V top stays.
static void test_qc3_sweep_keeps_12v_without_qc2() {
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].pdo, (ct::kQc3SweepTopMv << 16) | ct::kQc3SweepLoMv);
}
static void test_qc3_sweep_tops_at_the_qc2_pass() {
    Fake f; f.caps = {}; f.qc2_refuse_above = 9000;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc2) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    unsigned qc2_top = 0;
    for (const auto& s : r.steps()) if (s.algorithm == A::Qc2 && s.verdict == ct::Verdict::Pass) qc2_top = std::max<unsigned>(qc2_top, s.mv);
    CHECK_EQ(qc2_top, 9000u);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].pdo, (9000u << 16) | ct::kQc3SweepLoMv);
    const auto pts = sweep_points(f, fc::Proto::Qc3, int(ct::kQc3SweepLoMv), 9000);
    CHECK_EQ(pts.empty(), false);
    if (!pts.empty()) CHECK_EQ(pts.back(), 9000);
    for (const int mv : pts) CHECK_COND(mv <= 9000);
    card_steps_keep(r);   // the card's steps blob keeps the narrowed range (3.6-9 V)
}
// A QC3 charger with a 5 V floor (user 2026-12-15; OnePlus 120W held 5.025 V under every down pulse): the sweep moves up to the floor,
// runs 5.0-12 V and passes with the floor caution; the card keeps the moved range. No floor: the 3.6 V sweep is unchanged (above).
static void test_qc3_sweep_starts_at_the_chargers_floor() {
    Fake f; f.caps = {}; f.qc3_floor_mv = 5025;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].reason, ct::Reason::QcFloor);
    CHECK_EQ(sw[0].mv, 5000);
    CHECK_EQ(sw[0].pdo, (ct::kQc3SweepTopMv << 16) | 5000u);
    const auto pts = sweep_points(f, fc::Proto::Qc3, 5000, int(ct::kQc3SweepTopMv));
    CHECK_EQ(pts.size(), size_t((ct::kQc3SweepTopMv - 5000) / 200 + 1));   // 5.0 .. 12 V, every 200 mV
    char t[28] = {};
    CHECK_EQ(ct::caution_text(sw[0], t) > 0, true);
    CHECK_STR(t, "floor 5.0V, min 3.6V");
    CHECK_STR(ct::name(ct::Reason::QcFloor), "floor above QC3 min");
    CHECK_EQ(k2::result_layout::caution(sw[0]), true);
    {   // a sweep row that ended on an engine fail keeps its marker in detail: its words are the request's, never "?"
        ct::Step failed = sw[0];
        failed.verdict = ct::Verdict::Fail; failed.reason = ct::Reason::Request;
        CHECK_STR(ct::reason_words(failed), "request failed");
    }
    for (const auto& s : r.steps()) if (s.algorithm == A::Qc3 && !ct::is_qc3_sweep(s)) CHECK_EQ(s.verdict, ct::Verdict::Pass);   // 5 V row inside its band
    card_steps_keep(r);
}
// Baseus Blade H1 bank (2026-12-16): the QC3 sweep walked 3.6 V up and the output stopped at 13.56 V; the engine ended on "voltage not
// reached" at the next point. The row reports the sweep's peak (the setpoint and the level), not the range's 3.6 V and the last sample.
static void test_qc3_sweep_that_stops_short_reports_its_peak() {
    Fake f; f.caps = {}; f.qc3_stop_mv = 9000;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].mv, 9000);
    CHECK_EQ(sw[0].measured_mv, 9000);
    const auto pts = sweep_points(f, fc::Proto::Qc3, 3600, 9200);
    CHECK_EQ(pts.size(), size_t((9200 - 3600) / 200 + 1));   // 3.6 .. 9.0 V taken, 9.2 V the one that stopped it
}
// A QC3 deep sweep that stops below its top is a caution like the floor, when the discrete 9 / 12 V rows passed:
// the row passes with the level reached in the note (Reason::Capped on a Pass). Baseus bank: 13.8 V asked, 13.56 V read,
// QC2 Class B gave the 20 V top.
static void test_qc3_sweep_that_stops_short_is_a_caution() {
    Fake f; f.caps = {}; f.qc3_stop_mv = 13600;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Qc2) | ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3), {ct::Unit::Qc2, ct::Unit::Qc3}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    if (rows_where(r, ct::is_qc3_sweep).empty()) return;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_qc3_sweep);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].reason, ct::Reason::Capped);
    CHECK_EQ(sw[0].mv, 13600);
    CHECK_EQ(sw[0].measured_mv, 13600);
    CHECK_EQ(sw[0].pdo, (20000u << 16) | ct::kQc3SweepLoMv);
    char t[28] = {};
    CHECK_EQ(ct::caution_text(sw[0], t) > 0, true);
    CHECK_STR(t, "top 13.6V, max 20V");
    CHECK_EQ(k2::result_layout::caution(sw[0]), true);
    CHECK_STR(k2::result_layout::verdict_word(sw[0]), "CAUTION");
    {   // the same reason on a fail is the PD "capped", not this caution
        ct::Step failed = sw[0];
        failed.verdict = ct::Verdict::Fail;
        CHECK_EQ(ct::caution_text(failed, t), 0u);
    }
    for (const auto& s : r.steps()) if (s.algorithm == A::Qc3 && !ct::is_qc3_sweep(s)) CHECK_EQ(s.verdict, ct::Verdict::Pass);
    card_steps_keep(r);
    // a Class A top (no QC2 in the run): the note names 12 V
    Fake g; g.caps = {}; g.qc3_stop_mv = 8000;
    ct::Runner q(g);
    CHECK_EQ(q.start(g.caps, ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep), g.in, true), ct::Reason::None);
    CHECK_EQ(run_until(g, q, [&] { return q.state() == ct::State::Done; }, 900000), true);
    const auto a = rows_where(q, ct::is_qc3_sweep);
    CHECK_EQ(a[0].reason, ct::Reason::Capped);
    CHECK_EQ(ct::caution_text(a[0], t) > 0, true);
    CHECK_STR(t, "top 8.0V, max 12V");
    // The engine ended that session (NoBand): the closing 5 V row opens its own and passes.
    for (const Fake* x : {&f, &g}) {
        CHECK_EQ(x->dead_retargets, 0);
        CHECK_EQ(x->fc_mvs.back(), 5000);
        CHECK_EQ(bool(x->retarget_log.back()), false);
    }
    const auto& last = q.steps().back();
    CHECK_EQ(last.algorithm, A::Qc3);
    CHECK_EQ(last.mv, 5000);
    CHECK_EQ(last.verdict, ct::Verdict::Pass);
}
// ... and stays a fail when the output never moved, was lost, or cannot reach the Class A levels (the 9 / 12 V rows failed).
static void test_qc3_sweep_that_cannot_reach_class_a_stays_a_fail() {
    const auto o = ct::with_level(with_units(ct::bit(A::Qc3), {ct::Unit::Qc3}), ct::Level::Deep);
    for (const int mode : {0, 1, 2}) {
        Fake f; f.caps = {};
        if (mode == 0) f.qc3_stop_mv = 3600;                                            // one point taken: it never moved
        if (mode == 1) { f.qc3_stop_mv = 9000; f.qc3_stop_fail = fc::Fail::SourceLost; }   // lost
        if (mode == 2) f.fc_max_mv = 9000;                                              // no 12 V at all
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        if (rows_where(r, ct::is_qc3_sweep).empty()) return;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
        const auto sw = rows_where(r, ct::is_qc3_sweep);
        CHECK_EQ(sw[0].verdict != ct::Verdict::Pass, true);   // fail, or the lost source's skip: as before
        CHECK_EQ(k2::result_layout::caution(sw[0]), false);
    }
}
static void test_ufcs_sweep_follows_the_highest_mode() {
    Fake f; f.caps = {};
    const auto caps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 4000), ufcs_mode(2, 5000, 20000, 1000, 3000)}); f.serve_caps = &caps;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}), ct::Level::Deep), f.in, true), ct::Reason::None);
    const auto ph = rows_where(r, ct::is_ufcs_sweep);
    CHECK_EQ(ph.size(), ct::kUfcsSweep ? 1u : 0u);   // the placeholder until the modes are read
    if (ph.empty()) return;
    CHECK_EQ(ph[0].pdo, 0u);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = rows_where(r, ct::is_ufcs_sweep);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].pdo, (20000u << 16) | 5000u);
    card_steps_keep(r);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].ma, 1000);
    const auto pts = sweep_points(f, fc::Proto::Ufcs, 5000, 20000);
    std::printf("[ufcs-sweep] %zu points\n", pts.size());
    CHECK_COND(pts.size() > 50);   // 5 .. 20 V upward at the run's step (100 mV by default)
    for (size_t i = 1; i < pts.size(); ++i) CHECK_COND(pts[i] - pts[i - 1] == 100 || pts[i] == 20000);
    if (!pts.empty()) CHECK_EQ(pts.back(), 20000);
    CHECK_EQ(r.sweep_view().rows.size(), 0u);
}
static unsigned log_count(const char* needle);
// A UFCS charger that accepts a level and never sends its Power_Ready (Anker A120M, 2026-12-31, 1 of 639 runs) is asked once more.
struct ReadyRun {
    Fake f; ct::Runner r{f};
    std::vector<uint32_t> asked; std::vector<int> mv;   // every UFCS request
    fc::Caps caps = ufcs_caps_of({ufcs_mode(1, 5000, 11000, 1000, 3000)});
    ReadyRun(std::vector<fc::Fail> ends, ct::Level level = ct::Level::Medium) {
        g_stub.log_text.clear();
        f.step_ms = 10; f.serve_caps = &caps; f.ufcs_ends = std::move(ends);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::bit(A::Ufcs) | ct::bit(A::Qc2), {ct::Unit::Ufcs, ct::Unit::Qc2}), level), f.in, true), ct::Reason::None);
    }
    template <class P> bool until(P p, uint32_t ms = 300000) {
        for (uint32_t t = 0; t < ms; t += 10) {
            if (p()) return true;
            const int n = f.fc_requests;
            f.tick(r, 10);
            if (f.fc_requests > n && f.protocols.back() == fc::Proto::Ufcs) { asked.push_back(f.in.now); mv.push_back(f.fc_mvs.back()); }
        }
        return p();
    }
    bool done() { return until([&] { return r.state() == ct::State::Done || r.state() == ct::State::Stopped; }); }
    const ct::Step& row(size_t n = 0) const {
        for (const auto& s : r.steps()) if (s.group == ct::Group::Ufcs && !n--) return s;
        return r.steps()[0];
    }
    unsigned of(ct::Unit u, ct::Verdict v) const { return count_unit_verdict(r, u, v); }
};
static constexpr const char *kRetryLog = "[CT] UFCS retry row=", *kSecondLog = "passed on the second try\n";
static bool is_no_ready(const ct::Step& s) {
    return s.verdict == ct::Verdict::Fail && s.reason == ct::Reason::Request && s.detail == uint8_t(fc::Fail::NoReady) && !s.tries;
}
// Run 21 as recorded: the wait for Power_Ready ends 819 ms after the request, VBUS falls 30 ms behind the K2's release, is back 1.44 s later
// and the port announces its list 137 ms after that. The row is asked again as a fresh attach would be, and passes.
static void test_ufcs_no_ready_run_21_is_asked_again() {
    ReadyRun t({fc::Fail::NoReady}, ct::Level::Light);
    t.f.restart_dark_ms = 1440; t.f.restart_caps_ms = 137; t.f.restart_chatter_ms = 100;
    CHECK_EQ(t.until([&] { return t.f.in.fc_fail == fc::Fail::NoReady && t.f.fc_released && t.f.in.fc_state == fc::State::Idle; }), true);
    const uint32_t end = t.f.in.now;
    CHECK_EQ(end - t.asked[0] <= 830, true);
    t.f.restart_at = end + 30;
    CHECK_EQ(t.done(), true);
    CHECK_EQ(int(t.row().verdict), int(ct::Verdict::Pass));
    CHECK_EQ(t.mv == std::vector<int>({5000, 5000}), true);   // the same Request, once more
    CHECK_EQ(t.f.port_back_at > end, true);
    if (t.asked.size() == 2) {
        CHECK_EQ(t.asked[1] >= t.f.port_back_at + ct::kLegacySteadyMs + ct::kLegacyFirstWaitMs, true);
        CHECK_EQ(t.asked[1] - end <= 8000, true);
    }
    CHECK_EQ(log_count(kRetryLog), 1u); CHECK_EQ(log_count(kSecondLog), 1u);
    CHECK_EQ(t.of(ct::Unit::Qc2, ct::Verdict::Pass), 1u);
}
// VBUS stays: 5 V stands 500 ms first. A raised row asks its own level again, no more, and the rows behind it run as usual.
static void test_ufcs_no_ready_retry_passes() {
    for (const int at : {0, 1}) {
        ReadyRun t(at ? std::vector<fc::Fail>{fc::Fail::None, fc::Fail::NoReady} : std::vector<fc::Fail>{fc::Fail::NoReady}), plain({});
        CHECK_EQ(t.done(), true); CHECK_EQ(plain.done(), true);
        CHECK_EQ(t.of(ct::Unit::Ufcs, ct::Verdict::Pass), plain.of(ct::Unit::Ufcs, ct::Verdict::Pass));
        CHECK_EQ(t.of(ct::Unit::Ufcs, ct::Verdict::Fail), 0u);
        auto want = plain.mv;   // the plain run's levels, one of them twice
        want.insert(want.begin() + at, want[size_t(at)]);
        CHECK_EQ(t.mv == want, true);
        const uint32_t gap = t.asked.size() > size_t(at) + 1 ? t.asked[size_t(at) + 1] - t.asked[size_t(at)] : 0;
        CHECK_EQ(gap >= 819 + 500 && gap <= 819 + 3000, true);
        CHECK_EQ(log_count(kSecondLog), 1u);   // plain has none
        for (const auto& s : t.r.steps()) CHECK_EQ(int(s.tries), 0);
    }
}
// The retry fails the same way, or the charger does not answer it at all: the row says what it saw. A refusal in the retry is an answer.
static void test_ufcs_no_ready_twice_fails_the_row_once() {
    for (const fc::Fail second : {fc::Fail::NoReady, fc::Fail::NoHandshake, fc::Fail::NoResponse, fc::Fail::NoBand}) {
        ReadyRun t({fc::Fail::NoReady, second});
        CHECK_EQ(t.done(), true);
        CHECK_EQ(t.asked.size(), size_t(2));
        CHECK_EQ(is_no_ready(t.row()), second != fc::Fail::NoBand);
        CHECK_EQ(int(t.row().verdict), int(ct::Verdict::Fail));
        if (second != fc::Fail::NoBand) CHECK_STR(ct::reason_words(t.row()), "no ready answer");
        if (second == fc::Fail::NoBand) CHECK_EQ(int(t.row().detail), int(fc::Fail::NoBand));
        CHECK_EQ(t.of(ct::Unit::Ufcs, ct::Verdict::Pass) + t.of(ct::Unit::Ufcs, ct::Verdict::Pending), 0u);
        CHECK_EQ(t.of(ct::Unit::Ufcs, ct::Verdict::Fail), 1u);
        CHECK_EQ(log_count(kRetryLog), 1u); CHECK_EQ(log_count(kSecondLog), 0u);
        CHECK_EQ(t.of(ct::Unit::Qc2, ct::Verdict::Pass) > 0, true);   // the run goes on
    }
}
// Other ends have their one try.
static void test_other_ufcs_ends_get_no_ready_retry() {
    for (const fc::Fail end : {fc::Fail::NoBand, fc::Fail::NoHandshake, fc::Fail::NoResponse, fc::Fail::Overvoltage, fc::Fail::SourceLost}) {
        ReadyRun t({end, end});
        CHECK_EQ(t.done(), true);
        CHECK_EQ(t.asked.size(), size_t(1));
        CHECK_EQ(int(t.row().detail), int(end));
        CHECK_EQ(log_count(kRetryLog), 0u);
    }
}
// VBUS goes: before the retry and for good, the run ends as lost and the row keeps what it saw. In the retry, the cut rules ask the row again.
static void test_ufcs_no_ready_and_vbus_drops() {
    {
        ReadyRun t({fc::Fail::NoReady});
        t.f.restart_dark_ms = 1000000;
        CHECK_EQ(t.until([&] { return t.f.in.fc_fail == fc::Fail::NoReady && t.f.in.fc_state == fc::State::Idle; }), true);
        t.f.restart_at = t.f.in.now + 30;
        const uint32_t t0 = t.f.in.now;
        CHECK_EQ(t.done(), true);
        CHECK_EQ(int(t.r.reason()), int(ct::Reason::Lost));
        CHECK_EQ(t.f.in.now - t0 <= ct::kRecoverMs + 1000, true);
        CHECK_EQ(t.asked.size(), size_t(1));
        CHECK_EQ(is_no_ready(t.row()), true);
    }
    for (const bool again : {false, true}) {   // the port cut in the retry, then a good session or no Power_Ready once more
        ReadyRun t({fc::Fail::NoReady, fc::Fail::NoReady, again ? fc::Fail::NoReady : fc::Fail::None});
        CHECK_EQ(t.until([&] { return t.asked.size() == 2; }), true);
        t.f.cut_start_at = t.f.in.now + 50;
        CHECK_EQ(t.done(), true);
        CHECK_EQ(t.f.cuts_seen, 1);
        CHECK_EQ(t.r.evidence().cut_retries, 1);
        CHECK_EQ(log_count(kRetryLog), 1u);
        CHECK_EQ(is_no_ready(t.row()), again);
        if (again) CHECK_EQ(t.asked.size(), size_t(3)); else CHECK_EQ(int(t.row().verdict), int(ct::Verdict::Pass));
    }
}
// The user's stop while the retry waits: nothing more is asked, the row keeps what it saw.
static void test_ufcs_no_ready_and_a_stop() {
    ReadyRun t({fc::Fail::NoReady});
    CHECK_EQ(t.until([&] { return t.f.in.fc_fail == fc::Fail::NoReady && t.f.in.fc_state == fc::State::Idle; }), true);
    t.r.cancel(t.f.in);
    CHECK_EQ(t.done(), true);
    CHECK_EQ(t.asked.size(), size_t(1));
    CHECK_EQ(is_no_ready(t.row()), true);
}
// On the output the K2 runs on there is no second try: the reset may cut it, and the row would be asked again at every boot.
static void test_ufcs_no_ready_on_a_self_powered_k2() {
    Fake f; ct::Runner r(f); f.in.self_powered = true; f.ufcs_ends = {fc::Fail::NoReady};
    CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Ufcs), {ct::Unit::Ufcs}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done || r.state() == ct::State::Stopped; }, 300000), true);
    CHECK_EQ(f.ufcs_n, 1);
    CHECK_EQ(is_no_ready(r.steps()[0]), true);
}
// A point of the deep sweep: the row is swept again from its first point, once.
static void test_ufcs_no_ready_in_the_sweep() {
    if (!ct::kUfcsSweep) return;
    ReadyRun plain({}, ct::Level::Deep);
    CHECK_EQ(plain.done(), true);
    const int at = int(plain.mv.size()) - 5;   // the fifth point from the top
    for (const bool twice : {false, true}) {
        ReadyRun t({}, ct::Level::Deep);
        t.f.ufcs_ends.assign(size_t(at) + 1, fc::Fail::None); t.f.ufcs_ends[size_t(at)] = fc::Fail::NoReady;
        if (twice) t.f.ufcs_ends.push_back(fc::Fail::NoReady);
        CHECK_EQ(t.done(), true);
        const auto sw = rows_where(t.r, ct::is_ufcs_sweep);
        CHECK_EQ(sw.size(), size_t(1));
        if (sw.size() == 1) CHECK_EQ(int(sw[0].verdict), int(twice ? ct::Verdict::Fail : ct::Verdict::Pass));
        CHECK_EQ(log_count(kRetryLog), 1u);
        CHECK_EQ(t.mv.size() <= plain.mv.size() * 2, true);
        CHECK_EQ(*std::max_element(t.mv.begin(), t.mv.end()) <= 11000, true);
    }
}
static void test_ufcs_no_ready() {
    test_ufcs_no_ready_run_21_is_asked_again(); test_ufcs_no_ready_retry_passes(); test_ufcs_no_ready_twice_fails_the_row_once();
    test_other_ufcs_ends_get_no_ready_retry(); test_ufcs_no_ready_and_vbus_drops(); test_ufcs_no_ready_and_a_stop();
    test_ufcs_no_ready_on_a_self_powered_k2(); test_ufcs_no_ready_in_the_sweep();
}
static void test_scp_sweep_is_a_deep_check() {
    for (const auto lv : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        const auto o = ct::with_level({.selected = ct::bit(A::Scp)}, lv);
        CHECK_EQ(o.scp_sweep, lv == ct::Level::Deep);
        Fake f; f.caps = {}; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const auto sw = scp_sweep_rows(r);
        CHECK_EQ(sw.size(), lv == ct::Level::Deep ? 1u : 0u);
        if (sw.empty()) continue;
        // nothing read yet: a placeholder (no range) between the 4.5 V row and the closing 5 V row
        CHECK_EQ(sw[0].pdo, 0u); CHECK_EQ(ct::is_sweep(sw[0]), true); CHECK_EQ(ct::is_pd_sweep(sw[0]), false);
        const auto rows = rows_of(r, A::Scp);
        CHECK_EQ(rows.size(), 5u);
        CHECK_EQ(rows[2].mv, 4500); CHECK_EQ(rows[4].mv, 5000);
        size_t k = 0, at = 99;
        for (const auto& s : r.steps()) if (s.algorithm == A::Scp) { if (ct::is_scp_sweep(s)) at = k; ++k; }
        CHECK_EQ(at, 3u);
    }
}
// FH22 USB-A (limits 5-12 V, 0.3-3 A; 4.5 V held at the 5 V floor): the sweep runs 4.5..12 V in one session; the points under 5 V are
// "set not taken" (counted, no cell, no fail), every point from 5 V up is recorded, and the unit releases once.
static void test_scp_sweep_follows_the_adapter_limits() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(5000, 12000, 300, 3000); f.serve_caps = &caps; f.scp_floor_mv = 5000;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].pdo, (12000u << 16) | 4500u);
    CHECK_EQ(sw[0].ma, 3000);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    const auto rows = rows_of(r, A::Scp);   // 5, 10, 12, 4.5, sweep, 5
    CHECK_EQ(rows.size(), 6u);
    if (rows.size() == 6) { CHECK_EQ(rows[3].mv, 4500); CHECK_EQ(rows[3].v, ct::Verdict::Skip); CHECK_EQ(rows[5].mv, 5000); CHECK_EQ(rows[5].v, ct::Verdict::Pass); }
    // the points: 4.5 V up to 12 V at 100 mV, every one a retarget, in setpoint order
    std::vector<int> pts;
    bool in_sweep = false; size_t rt_bad = 0;
    for (size_t i = 0; i < f.fc_mvs.size(); ++i) {
        if (i > 3 && f.fc_mvs[i] == 4500) in_sweep = true;
        if (!in_sweep) continue;
        if (pts.size() && f.fc_mvs[i] <= pts.back()) break;   // the closing 5 V row
        pts.push_back(f.fc_mvs[i]);
        rt_bad += !f.retarget_log[i];
    }
    CHECK_EQ(pts.size(), 76u);
    CHECK_EQ(pts.empty() ? 0 : pts.front(), 4500); CHECK_EQ(pts.empty() ? 0 : pts.back(), 12000);
    CHECK_EQ(rt_bad, 0u);
    CHECK_EQ(f.fc_releases, 1);
    for (int ma : f.fc_mas) CHECK_EQ(ma <= 3000, true);
    const auto* rw = r.sweep_view().find(uint8_t(A::Scp), sw[0].pos, ct::sweep_low(sw[0]));
    CHECK_EQ(rw != nullptr, true);
    if (!rw) return;
    CHECK_EQ(rw->lo_mv, 4500); CHECK_EQ(rw->hi_mv, 12000);
    CHECK_EQ(sw[0].reason, ct::Reason::None);   // Q2 b: the first point taken is the listed 5.0 V min, the K2 asked from 4.5 V
    CHECK_EQ(rw->sum.points, 71u);     // 5.0 .. 12.0 V
    CHECK_EQ(rw->sum.untaken, 5u);     // 4.5 .. 4.9 V held at the floor
    // At 200 mV the grid steps over the listed 5.0 V (4.9, 5.1): nothing from it up was refused, so 5.1 V is no floor (FH22, 2026-12-29).
    Fake f2; f2.caps = {}; f2.serve_caps = &caps; f2.scp_floor_mv = 5000;
    ct::Runner r2(f2);
    auto o2 = o; o2.sweep_depth = ctsweep::Depth::Step200;
    CHECK_EQ(r2.start(f2.caps, o2, f2.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f2, r2, [&] { return r2.state() == ct::State::Done; }, 900000), true);
    const auto sw2 = scp_sweep_rows(r2);
    CHECK_EQ(sw2.size(), 1u);
    if (sw2.empty()) return;
    CHECK_EQ(sw2[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw2[0].reason, ct::Reason::None);
    CHECK_EQ(sw2[0].pdo, (12000u << 16) | 4500u);
    CHECK_EQ(rw->sum.peak_mv, 12000);
    CHECK_EQ(rw->sum.fold_mv, 0);
}
// Huawei 100W USB-C, no load (2026-12-17): the set readback follows, the output stops at 3.99 V. The engine ends the points whose
// band misses the floor "set not taken" (held); the points whose band reaches it measure the floor above their set. The sweep
// passes with those points untaken, no fold, no caution, and goes on to the top.
static void test_scp_sweep_over_an_output_floor_passes_with_untaken_points() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(3400, 12000, 1000, 6000); f.serve_caps = &caps;
    f.scp_floor_mv = 3993; f.scp_floor_band = true;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    // Q2 b (user 2026-12-17): the first point taken (3.7 V, read 3.99 V) is above the listed 3.4 V: the range starts at its level
    CHECK_EQ(sw[0].pdo, (12000u << 16) | 4000u);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].reason, ct::Reason::ScpFloor);
    char t[28] = {};
    CHECK_EQ(ct::caution_text(sw[0], t) > 0, true);
    CHECK_STR(t, "floor 4.0V, min 3.4V");   // wording c (user 2026-12-17): the listed min rides the row's mv
    CHECK_EQ(sw[0].mv, 3400);
    CHECK_EQ(k2::result_layout::caution(sw[0]), true);
    const auto* rw = r.sweep_view().find(uint8_t(A::Scp), sw[0].pos, ct::sweep_low(sw[0]));
    CHECK_EQ(rw != nullptr, true);
    if (!rw) return;
    CHECK_EQ(rw->sum.untaken, 3u);    // 3.4 / 3.5 / 3.6 V: 110 % of each is under 3.99 V
    CHECK_EQ(rw->lo_mv, 4000);
    CHECK_EQ(rw->sum.points, 81u);    // 4.0 .. 12.0 V on the grid (3.7 .. 3.9 V under the floor: the caution, not the extrema)
    CHECK_EQ(rw->sum.worst_mv >= 4000, true);
    CHECK_EQ(rw->sum.track_err_mv < 100, true);
    card_steps_keep(r);
    std::array<uint8_t, 600> blob{};
    std::array<ct::Step, ct::kMaxSteps> back{};
    const size_t n = k2::report_card::steps::decode(std::span<const uint8_t>(blob.data(), k2::report_card::steps::encode(r.steps(), blob)), back);
    for (size_t i = 0; i < n; ++i)
        if (ct::is_scp_sweep(back[i])) { CHECK_EQ(back[i].reason, ct::Reason::ScpFloor); CHECK_EQ(back[i].pdo & 0xFFFFu, 4000u); CHECK_EQ(back[i].mv, 3400); }
}
// Q2 b: a floor at 5.2 V under a listed 3.4 V: the range moves past the 5 V split (the row's key with it) and the summary is found.
static void test_scp_sweep_floor_above_the_5v_split() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(3400, 12000, 1000, 6000); f.serve_caps = &caps;
    f.scp_floor_mv = 5200; f.scp_floor_band = true;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].pdo, (12000u << 16) | 5200u);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].reason, ct::Reason::ScpFloor);
    CHECK_EQ(ct::sweep_low(sw[0]), false);
    const auto* rw = r.sweep_view().find(uint8_t(A::Scp), sw[0].pos, ct::sweep_low(sw[0]));
    CHECK_EQ(rw != nullptr, true);
    if (!rw) return;
    CHECK_EQ(rw->lo_mv, 5200);
    CHECK_EQ(rw->sum.peak_mv, 12000);
    CHECK_EQ(rw->sum.worst_mv >= 5200, true);
    CHECK_EQ(rw->sum.peak_mv, 12000);
    CHECK_EQ(rw->sum.fold_mv, 0);
}
// Q2 b: a point the adapter did not take after the first one taken (7.3 V) is no floor: the range and the plain pass stay.
static void test_scp_sweep_untaken_point_mid_range_is_no_floor() {
    Fake f; f.caps = {}; const auto caps = scp_caps_of(3400, 12000, 1000, 6000); f.serve_caps = &caps;
    f.scp_hole_mv = 7300;
    ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].pdo, (12000u << 16) | 3400u);
    CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
    CHECK_EQ(sw[0].reason, ct::Reason::None);
    const auto* rw = r.sweep_view().find(uint8_t(A::Scp), sw[0].pos, ct::sweep_low(sw[0]));
    CHECK_EQ(rw != nullptr && rw->sum.untaken == 1u, true);
}
// The range: the listed min when it is under 4.5 V (a K2 on external power), 4.5 V on a self-powered K2; the top capped by the monitor.
static void test_scp_sweep_range_follows_floor_cap_and_power() {
    struct Case { bool self; int cap; uint32_t pdo; };
    for (const Case c : {Case{false, 0, (20000u << 16) | 3300u}, Case{true, 0, (20000u << 16) | 4500u}, Case{false, 15000, (15000u << 16) | 3300u}}) {
        Fake f; f.caps = {}; const auto caps = scp_caps_of(3300, 20000, 1000, 6000); f.serve_caps = &caps;
        f.in.self_powered = c.self;
        if (c.cap) f.in.cap_mv = c.cap;
        ct::Runner r(f);
        const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
        const auto sw = scp_sweep_rows(r);
        CHECK_EQ(sw.size(), 1u);
        if (sw.empty()) continue;
        CHECK_EQ(sw[0].pdo, c.pdo);
        CHECK_EQ(sw[0].ma, 3000);   // min(listed 6 A, 3 A)
        CHECK_EQ(sw[0].verdict, ct::Verdict::Pass);
        CHECK_EQ(sw[0].reason, ct::Reason::None);   // the first point taken at the range's own lo: no floor caution
        for (int mv : f.fc_mvs) CHECK_EQ(mv <= int(c.pdo >> 16), true);
    }
}
// A raise the adapter never takes (10 V "set not taken" rules out everything above the 8-bit set's 5.55 V): the sweep stops at 5.5 V
// instead of waiting out every higher point.
static void test_scp_sweep_is_trimmed_by_a_ruled_out_raise() {
    Fake f; ct::Runner r(f);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps; f.no_change_proto = fc::Proto::Scp; f.no_change_fail = fc::Fail::SetIgnored; f.model_held = true;
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].pdo >> 16, 5500u);
    for (size_t i = 3; i < f.fc_mvs.size(); ++i) CHECK_EQ(f.fc_mvs[i] <= 5500, true);
    for (const auto& s : r.steps()) CHECK_EQ(s.verdict != ct::Verdict::Fail, true);
}
// Limits never read: the placeholder is skipped "not advertised", nothing is swept blind.
static void test_scp_sweep_placeholder_never_sweeps_blind() {
    Fake f; f.caps = {}; ct::Runner r(f);
    const auto o = ct::with_level(with_units(ct::bit(A::Scp), {ct::Unit::Scp}), ct::Level::Deep);
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    const auto sw = scp_sweep_rows(r);
    CHECK_EQ(sw.size(), 1u);
    if (sw.empty()) return;
    CHECK_EQ(sw[0].verdict, ct::Verdict::Skip); CHECK_EQ(sw[0].reason, ct::Reason::NoOffer);
    CHECK_EQ(f.fc_mvs == std::vector<int>({5000, 10000, 4500, 5000}), true);
}
// A row that left 5 V's neighbourhood alone and a charger that does not restart: the next row follows the release without the
// restart wait (nothing to wait for), so a no-change row costs its own window and no more.
static void test_scp_no_change_without_restart_does_not_wait() {
    Fake f; ct::Runner r(f);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps; f.no_change_proto = fc::Proto::Scp; f.link_guard = true;
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.fc_times.size(), size_t(4));
    if (f.fc_times.size() == 4) {
        CHECK_EQ(f.fc_times[2] - f.fc_times[1] <= fc::kScpNoChangeMs + 2000, true);   // 10 V row: its window, the release, the next request
        CHECK_EQ(f.fc_times[3] - f.fc_times[2] <= fc::kScpNoChangeMs + 2000, true);
    }
}

// pattern output-reset-after-unanswered-scp (UGREEN X865, 2026-11-15; user decision 2026-11-15: the row
// waits): 27 ms after a Legacy row's reset to 5 V the source cut its output (0.1 V for ~1 s) and announced Source_Capabilities to the
// PD-silent sink ~300 ms after VBUS was back. The next row went out ~100 ms after the return and the fc engine's link guard refused it
// "PD or load active" (or, a tick later, the Runner skipped the unit as PD active). The row waits through the restart: VBUS back, then
// kLegacyQuietMs of PD quiet counted from the later of the last frame and the return, at most kRestartSettleMs; then it runs normally.
// The SCP rows of a unit ride one session (chain knob, default on): no release between them, every row after the first a retarget,
// and the verdicts are the ones of a session per row.
struct ScpRun { std::vector<ct::Step> steps; std::vector<int> mvs; std::vector<bool> rt; int releases = 0; int keeps = 0; uint32_t total_ms = 0; };
static ScpRun run_scp_unit(unsigned chain, bool flat) {
    Fake f; ct::Runner r(f);   // the Fake's constructor resets the knobs
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), chain), true);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps;
    if (flat) { f.no_change_proto = fc::Proto::Scp; f.model_held = true; }
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    ct::legacy_tune_reset();
    return {{r.steps().begin(), r.steps().end()}, f.fc_mvs, f.retarget_log, f.fc_releases, f.keeps_on, f.in.now - t0};
}
// A cancel while the chained session runs (a row after a no-change end rides its kept lines) releases the lines at once.
static void test_cancel_while_the_scp_session_is_kept_releases_it() {
    Fake f; ct::Runner r(f);
    const fc::Caps caps = scp_caps_of(3300, 12000, 1000, 2500);
    f.caps = {}; f.serve_caps = &caps; f.no_change_proto = fc::Proto::Scp; f.model_held = true;
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.retargets >= 2; }, 600000), true);
    const int rel = f.fc_releases;
    r.cancel(f.in);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped || r.state() == ct::State::Done; }, 60000), true);
    CHECK_EQ(f.in.fc_held, false);
    CHECK_EQ(f.fc_releases > rel, true);
}
static void same_verdicts(const ScpRun& a, const ScpRun& b) {
    CHECK_EQ(a.steps.size(), b.steps.size());
    for (size_t i = 0; i < a.steps.size() && i < b.steps.size(); ++i) {
        CHECK_EQ(a.steps[i].verdict, b.steps[i].verdict);
        CHECK_EQ(a.steps[i].reason, b.steps[i].reason);
        CHECK_EQ(a.steps[i].detail, b.steps[i].detail);
        CHECK_EQ(a.steps[i].mv, b.steps[i].mv);
    }
}
static void test_scp_rows_share_one_session() {
    const ScpRun one = run_scp_unit(1, false), many = run_scp_unit(0, false);
    CHECK_EQ(one.mvs == many.mvs, true);
    CHECK_EQ(one.releases, 1);                               // the unit's end
    CHECK_EQ(many.releases > 1, true);                       // a session per row
    CHECK_EQ(one.rt.size() >= 4, true);
    for (size_t i = 1; i < one.rt.size(); ++i) CHECK_EQ(one.rt[i], true);   // every row after the detect row retargets
    CHECK_EQ(one.rt.empty() ? true : bool(one.rt[0]), false);
    CHECK_EQ(one.keeps > 0, true);
    CHECK_EQ(many.keeps, 0);                                 // chain 0 never asks the engine to keep a session
    same_verdicts(one, many);
    CHECK_EQ(one.total_ms < many.total_ms, true);
    std::printf("SCP unit: session per row %u ms, one session %u ms (releases %d -> %d)\n", many.total_ms, one.total_ms, many.releases, one.releases);
}
// A raise the charger acks without moving: the engine keeps the lines (held), the rows after it ride the same session, and
// the verdicts, reasons and details are those of the release-per-row run.
static void test_scp_no_change_held_session_takes_the_next_rows() {
    const ScpRun one = run_scp_unit(1, true), many = run_scp_unit(0, true);
    std::printf("SCP no-change unit: session per row %u ms (releases %d), one session %u ms (releases %d)\n", many.total_ms, many.releases, one.total_ms, one.releases);
    same_verdicts(one, many);
    CHECK_EQ(one.mvs == many.mvs, true);
    CHECK_EQ(one.mvs == std::vector<int>({5000, 10000, 4500, 5000}), true);
    CHECK_EQ(one.releases, 1);
    CHECK_EQ(many.releases > 1, true);
    CHECK_EQ(one.total_ms < many.total_ms, true);
}
// The knob's default is on and a unit without SCP is untouched by it.
static void test_chain_knob_default_and_other_units() {
    CHECK_EQ(ct::legacy_tune(ct::LegacyKnob::Chain), 2u);
    Fake f; f.caps = {}; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, {.selected = ct::bit(A::Fcp)}, f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(f.keeps_on, 0);
}
// The SCP rows below are each a session of their own (chain 0): the release between them is what these tests exercise.
static void unchained() { CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::Chain), 0), true); }
static void test_legacy_row_waits_through_a_source_restart() {
    for (const uint32_t chatter : {0u, 6100u}) {   // r2: no announcement after the cut; r1a: an announcement as long as the attach's
        Fake f; ct::Runner r(f); unchained();
        wait_quiet();
        f.link_guard = true; f.restart_on_release = 1; f.restart_chatter_ms = chatter;
        const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
        CHECK_EQ(f.restart_back_at != 0, true);
        CHECK_EQ(f.guard_refusals, 0);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip, ct::Reason::PdActive, false), 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Fail), 0u);
        CHECK_EQ(f.fc_times.size() >= 2, true);
        if (f.fc_times.size() < 2) continue;
        // r2: no frame within kRestartCapsMs of the return; r1a: kLegacyQuietMs after the last frame (the Fake's last one is a tick
        // before chatter_until)
        const uint32_t ready = chatter ? f.restart_back_at + f.restart_caps_ms + chatter - 100 + ct::kLegacyQuietMs
                                       : f.restart_back_at + ct::kRestartCapsMs;
        CHECK_EQ(f.fc_times[1] >= ready, true);          // the row after the restart waited
        CHECK_EQ(f.fc_times[1] < ready + 1000, true);    // and not much longer
    }
}
// The same restart from a source that never stops announcing (a live PD source, not a restart burst): the wait is bounded by
// kRestartSettleMs, then the unit is PD-active as before and nothing was sent to the guard meanwhile. A load still ends the run at once.
static void test_legacy_restart_wait_is_bounded_and_a_load_still_refuses() {
    {
        Fake f; ct::Runner r(f); unchained();
        wait_quiet();
        f.link_guard = true; f.restart_on_release = 1; f.restart_chatter_ms = 10000000;
        const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 400000), true);
        CHECK_EQ(f.guard_refusals, 0);
        CHECK_EQ(f.fc_times.size(), size_t(1));
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip, ct::Reason::PdActive, false) > 0, true);
    }
    {
        Fake f; ct::Runner r(f); unchained();
        wait_quiet();
        f.link_guard = true; f.restart_on_release = 1; f.restart_chatter_ms = 6100;
        const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.restart_back_at != 0; }, 200000), true);
        f.tick(r, 500);
        f.in.inline_load = true;   // a sink plugged in while the row waits
        f.tick(r, 300);
        CHECK_EQ(r.reason(), ct::Reason::Inline);   // stopping: the rest is skipped, the run ends once the port is back to 5 V unloaded
        f.in.inline_load = false;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped; }, 20000), true);
        CHECK_EQ(f.fc_times.size(), size_t(1));
    }
}

// pattern reannounce-after-own-release (Anker IQ4): the source reads every D+/D- release as a re-plug and announces
// its list to the PD-silent sink again, VBUS at 5 V all along. That announcement is the source's answer to our own release, not PD
// traffic of its own: the unit waits in place until it stops (the link guard lets the next request through after 2 s of quiet) instead of
// detaching, attaching and waiting out the attach's announcement again; the SCP rows no longer read it as "PD active".
static void reannounce_setup(Fake& f, uint32_t after, uint32_t len, uint32_t attach_len) {
    f.link_guard = true; f.reannounce_after_ms = after; f.reannounce_ms = len; f.attach_flood_ms = attach_len;
}
static void test_legacy_units_chain_through_the_sources_reannounce_after_a_release() {
    Fake f; ct::Runner r(f);
    reannounce_setup(f, 100, 3000, 3000);
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc), {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.attaches_legacy, 1);   // one PD-silent attach for the three units
    CHECK_EQ(f.guard_refusals, 0);
    CHECK_EQ(f.reannounces >= 2, true);
    for (const ct::Unit u : {ct::Unit::Fcp, ct::Unit::Scp, ct::Unit::Afc}) {
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Skip), 0u);
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Fail), 0u);
    }
    std::printf("reannounce chain: %u ms, attaches %d, reannounces %d\n", f.in.now - t0, f.attaches_legacy, f.reannounces);
}
// The SCP unit's rows, each its own session with a release between them: none of them is skipped "PD active" by the source's answer.
static void test_scp_rows_are_not_pd_active_after_our_own_release() {
    Fake f; ct::Runner r(f); unchained();
    wait_quiet();
    reannounce_setup(f, 100, 3000, 0);
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip, ct::Reason::PdActive, false), 0u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Fail), 0u);
    CHECK_EQ(f.guard_refusals, 0);
    CHECK_EQ(f.fc_requests, 4);      // 5 V, 10 V, 4.5 V, 5 V: every row asked
    CHECK_EQ(f.detaches, 2);         // the run's own start and end; no boundary in between
    CHECK_EQ(f.fc_times.size(), size_t(4));
    for (size_t n = 1; n < f.fc_times.size(); ++n)   // each row waited for the announcement to stop: 100 + 3000 ms, then 2 s of quiet at least
        CHECK_EQ(f.fc_times[n] - f.fc_times[n - 1] >= 3100, true);
}
// A source that stays quiet after the first release is watched for it once per attach (kOwnReleaseCapsMs), not at every row.
static void test_a_quiet_source_is_watched_once_per_attach() {
    Fake f; ct::Runner r(f); unchained();
    f.link_guard = true;
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.fc_times.size(), size_t(4));
    if (f.fc_times.size() != 4) return;
    std::printf("quiet source: SCP row gaps %u %u %u ms\n", f.fc_times[1] - f.fc_times[0], f.fc_times[2] - f.fc_times[1], f.fc_times[3] - f.fc_times[2]);
    CHECK_EQ(f.fc_times[1] - f.fc_times[0] > f.fc_times[2] - f.fc_times[1] + 100, true);   // the first release was watched (its 5 V row holds 400 ms less than the raised one)
    CHECK_EQ(f.fc_times[3] - f.fc_times[2], f.fc_times[2] - f.fc_times[1]);                // the source stayed quiet: not again
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Pass), 4u);
}
// Real PD traffic is no echo of our release: a source that announces before the release (the unit's own PD-active proof) still skips the unit.
static void test_pd_traffic_before_the_release_still_skips_the_unit() {
    Fake f; ct::Runner r(f); unchained();
    wait_quiet();
    reannounce_setup(f, 100, 3000, 0);
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.fc_requests == 1; }, 200000), true);
    f.chatter_from = f.in.now; f.chatter_until = f.in.now + 1000000;   // frames from the source while the row runs
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip, ct::Reason::PdActive, false) > 0, true);
    CHECK_EQ(f.guard_refusals, 0);
}
// quiet_ms 0 starts the rows inside the source's announcement: the Runner's own Legacy start overrides the guard's "PD contract" (the UI
// passes silent_caps), so no row is refused or skipped "PD active" by the source's own unanswered caps.
static void test_quiet_zero_reaches_the_charger_through_the_attach_announcement() {
    Fake f; ct::Runner r(f);
    CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), 0), true);
    reannounce_setup(f, 100, 3000, 3000);
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Scp), {ct::Unit::Fcp, ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.guard_refusals, 0);
    for (const ct::Unit u : {ct::Unit::Fcp, ct::Unit::Scp}) {
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Skip, ct::Reason::PdActive, false), 0u);
        CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Fail), 0u);
    }
    std::printf("quiet_ms 0: %u ms, refusals %d\n", f.in.now - t0, f.guard_refusals);
}
// An announcement that never stops is bounded by kRestartSettleMs: then the unit is PD active as before, the guard was never asked.
static void test_endless_reannounce_after_a_release_is_bounded() {
    Fake f; ct::Runner r(f); unchained();
    wait_quiet();
    reannounce_setup(f, 100, 10000000, 0);
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.guard_refusals, 0);
    CHECK_EQ(f.fc_times.size(), size_t(1));
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip, ct::Reason::PdActive, false) > 0, true);
    CHECK_EQ(f.in.now - t0 < 60000, true);
}
// An answer as long as the attach's own announcement (7.4 s on the IQ4) is waited out in place, not cut off at kRestartSettleMs.
static void test_a_reannounce_as_long_as_the_attach_flood_is_waited_out() {
    Fake f; ct::Runner r(f);
    reannounce_setup(f, 300, 7400, 7400);
    const auto o = with_units(ct::bit(A::Fcp) | ct::bit(A::Scp), {ct::Unit::Fcp, ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 900000), true);
    CHECK_EQ(f.attaches_legacy, 1);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Pass), 4u);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Skip), 0u);
}
// A sink plugged in while the unit waits for the announcement to stop ends the run at once, as in the restart wait.
static void test_load_during_the_reannounce_wait_stops_the_run() {
    Fake f; ct::Runner r(f);
    wait_quiet();
    unchained();
    reannounce_setup(f, 100, 6000, 0);
    const auto o = with_units(ct::bit(A::Scp), {ct::Unit::Scp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return f.reannounces == 1; }, 200000), true);
    f.tick(r, 500);
    f.in.inline_load = true;
    f.tick(r, 300);
    CHECK_EQ(r.reason(), ct::Reason::Inline);
    f.in.inline_load = false;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped; }, 20000), true);
    CHECK_EQ(f.fc_times.size(), size_t(1));
}
// pattern legacy-start-races-announcement (Baseus 140W): quiet_ms 0 starts the first handshake inside the source's
// announcement, which now and then spoils it (guard refusal, dropped handshake). The unit's first step is asked once more after real
// PD quiet before it gets a verdict; one log line says so. Only a guard refusal (Inline) is retried: a handshake that got nothing back is
// the charger's answer (14 of 14 retries failed again on the soak, coordinator decision 2026-12-08).
static unsigned log_count(const char* needle) {
    unsigned n = 0;
    for (size_t at = 0; (at = g_stub.log_text.find(needle, at)) != std::string::npos; at += std::strlen(needle)) ++n;
    return n;
}
static void race_fast() { CHECK_EQ(ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), 0), true); unchained(); }
static void test_a_first_step_spoiled_by_the_announcement_is_asked_again_after_quiet() {
    for (const fc::Fail kind : {fc::Fail::Inline}) {
        Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
        f.link_guard = true; f.attach_flood_ms = 3000; f.race_kind = kind;
        const auto o = with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(f.race_hits, 1);
        CHECK_EQ(log_count("[CT] legacy retry "), 1u);
        CHECK_EQ(log_count(kind == fc::Fail::Inline ? "[CT] legacy retry FCP after PD or load active\n" : "[CT] legacy retry FCP after no handshake\n"), 1u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Fail), 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Skip), 0u);
        CHECK_EQ(f.guard_refusals, 0);
        CHECK_EQ(f.fc_times.empty(), false);
        if (!f.fc_times.empty()) CHECK_EQ(f.fc_times[0] >= f.chatter_until - 100 + ct::kLegacyQuietMs, true);   // the retry waited for the quiet
    }
}
// A QC2 first step that gets no handshake inside the announcement is the charger's "no reply": a skip at once, no retry, the unit's
// other rows skipped with it.
static void test_a_silent_qc2_first_step_in_the_announcement_is_not_retried() {
    Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
    f.attach_flood_ms = 3000; f.race_kind = fc::Fail::NoHandshake;
    const auto o = with_units(ct::bit(A::Qc2), {ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(f.race_hits, 1);
    CHECK_EQ(log_count("[CT] legacy retry "), 0u);
    CHECK_EQ(f.fc_requests, 1);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Qc2, ct::Verdict::Pass), 0u);
    CHECK_EQ(r.steps()[0].verdict == ct::Verdict::Skip && r.steps()[0].detail == uint8_t(fc::Fail::NoHandshake), true);
}
static void test_a_real_no_answer_is_not_retried() {
    Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
    f.attach_flood_ms = 1000; f.no_handshake_proto = fc::Proto::Fcp;
    const auto o = with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(log_count("[CT] legacy retry "), 0u);
    const unsigned failed = count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Fail);
    CHECK_EQ(failed > 0, true);
    CHECK_EQ(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Pass), 0u);
    CHECK_EQ(f.fc_requests, int(failed));   // every row once
    CHECK_EQ(r.steps()[0].verdict == ct::Verdict::Fail && r.steps()[0].reason == ct::Reason::Request, true);
}
// The conservative start (a full PD quiet before the handshake) is not the race: a no-answer is one try, as before.
static void test_a_quiet_start_is_not_retried() {
    Fake f; ct::Runner r(f); wait_quiet(); unchained(); g_stub.log_text.clear();
    f.attach_flood_ms = 1000; f.no_handshake_proto = fc::Proto::Fcp;
    const auto o = with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(log_count("[CT] legacy retry "), 0u);
    CHECK_EQ(f.fc_requests, int(count_unit_verdict(r, ct::Unit::Fcp, ct::Verdict::Fail)));
}
// A sink plugged in at the refusal ends the run while the retry waits (the Releasing checks): nothing is asked a second time.
static void test_a_load_at_the_refusal_ends_the_run_before_the_retry() {
    Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
    f.link_guard = true; f.attach_flood_ms = 3000; f.race_kind = fc::Fail::Inline; f.race_load = true;
    const auto o = with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.reason() == ct::Reason::Inline; }, 60000), true);
    f.in.inline_load = false;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Stopped; }, 60000), true);
    CHECK_EQ(f.fc_requests, 1);
}
// A source that keeps talking is waited for at most kRestartSettleMs; the retry then goes out and is refused again: the row fails, once.
static void test_the_retry_wait_is_bounded() {
    Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
    f.stays_pd = true; f.race_kind = fc::Fail::Inline;
    const auto o = with_units(ct::bit(A::Fcp), {ct::Unit::Fcp});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    const uint32_t t0 = f.in.now;
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
    CHECK_EQ(log_count("[CT] legacy retry "), 1u);
    CHECK_EQ(r.steps()[0].verdict == ct::Verdict::Fail && r.steps()[0].detail == uint8_t(fc::Fail::Inline), true);
    CHECK_EQ(f.race_hits >= 2, true);
    CHECK_EQ(f.in.now - t0 < 120000, true);
}
// A port that restarts under a row and announces its list only seconds after VBUS is back (Baseus 140W, 2026-12-30: 3.0 s): the row's
// retry is running by then and the announcement spoils it. It is asked once more after the quiet. Without a frame in the retry the
// failure is the charger's answer and stays.
static void test_a_cut_retry_spoiled_by_a_late_announcement_is_asked_again() {
    for (const bool announce : {true, false}) {
        Fake f; ct::Runner r(f); race_fast(); g_stub.log_text.clear();
        f.cut_on_requests = {1}; f.cut_delay_ms = 0;   // before the output rises
        const auto o = with_units(ct::bit(A::Afc), {ct::Unit::Afc});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests == 1; }, 200000), true);
        f.in.fc_state = fc::State::Negotiating; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return f.fc_requests == 2; }, 200000), true);
        CHECK_EQ(f.cuts_seen, 1);
        const uint32_t asked = f.in.now;
        if (announce) { f.chatter_from = asked; f.chatter_until = asked + 300; }
        f.in.fc_state = fc::State::Negotiating; f.in.vbus_mv = 5000;
        f.tick(r, 200);
        f.in.fc_state = fc::State::Failed; f.in.fc_fail = fc::Fail::NoBand; f.in.vbus_mv = 5000;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 200000), true);
        CHECK_EQ(log_count("[CT] legacy retry AFC after voltage not reached\n"), announce ? 1u : 0u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Afc, ct::Verdict::Fail), announce ? 0u : 1u);
        if (announce) {
            CHECK_EQ(r.steps()[0].verdict, ct::Verdict::Pass);
            CHECK_EQ(f.fc_times.size() >= 3 && f.fc_times[2] >= asked + ct::kLegacyQuietMs, true);
        }
    }
}
// The IQ4's next step: the source's answer to the release, then its own output cut after the same or the next row (the restart pattern
// above). The waits do not stack (each is bounded by kRestartSettleMs on its own and the later one restarts nothing), no row is read
// as PD active, the guard is never asked early, and the units after it (SCP rows, AFC) still run.
static void test_reannounce_then_output_restart_on_the_same_unit() {
    for (const int rel : {1, 2}) for (const uint32_t delay : {30u, 1500u}) {   // the cut before the announcement is heard, and after it
        Fake f; ct::Runner r(f);
        wait_quiet();
        reannounce_setup(f, 100, 3000, 0);
        f.restart_on_release = rel; f.restart_delay_ms = delay; f.restart_chatter_ms = 3000;
        const auto o = with_units(ct::bit(A::Scp) | ct::bit(A::Afc), {ct::Unit::Scp, ct::Unit::Afc});
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 600000), true);
        // The 2nd release is the run's last: no watch keeps the run up for a restart 1.5 s later (it would land after the detach).
        CHECK_EQ(f.restart_back_at != 0 || (rel == 2 && delay > ct::kLegacyGapMs), true);
        CHECK_EQ(f.guard_refusals, 0);
        CHECK_EQ(f.fc_requests, 6);   // 4 SCP rows + 2 AFC rows
        for (const ct::Unit u : {ct::Unit::Scp, ct::Unit::Afc}) {
            CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Skip, ct::Reason::PdActive, false), 0u);
            CHECK_EQ(count_unit_verdict(r, u, ct::Verdict::Fail), 0u);
        }
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Scp, ct::Verdict::Pass), 4u);
        CHECK_EQ(count_unit_verdict(r, ct::Unit::Afc, ct::Verdict::Pass) > 0, true);
        CHECK_EQ(f.in.now - t0 < 2 * ct::kRestartSettleMs + 60000, true);
        std::printf("reannounce + restart on release %d (cut after %u ms): %u ms\n", rel, delay, f.in.now - t0);
    }
}
// Charger-test level (user decision 2026-11-15). A source with every kind of offer: 5/9/15/20 V 3 A, PPS 3.3-21 V 5 A,
// PPS 3.3-11 V 5 A, SPR AVS 9-20 V; `epr` sets PDO 1's EPR bit.
static pd::SourceCaps level_caps(bool epr = false) {
    pd::SourceCaps c = four_pdo_caps(300); c.num_pdos = 7;
    c.pdos[4] = pd::decode_pdo(0xc0000000u | (210u << 17) | (33u << 8) | 100);
    c.pdos[5] = pd::decode_pdo(0xc0000000u | (110u << 17) | (33u << 8) | 100);
    c.pdos[6] = pd::decode_pdo(0xE004B145);
    if (epr) c.pdos[0] = pd::decode_pdo(c.pdos[0].raw | (1u << 23));
    return c;
}
// User decision 2026-11-18: the step walk is a Deep check, planned next to the sweeps (pps_sweep for a PPS APDO, avs_sweep for an
// AVS one, which steps 100 mV); a Medium or Light run plans none.
static unsigned walk_rows(const Fake& f, ct::Options o, A a) {
    ct::Runner r(const_cast<Fake&>(f));
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.algorithm == a && s.detail == ct::kDetailStepWalk;
    return n;
}
static void test_no_pd_sweep_or_step_walk_at_any_level() {
    Fake f; f.caps = level_caps();   // two PPS APDOs (pos 5, 6) and one SPR AVS APDO (pos 7)
    // The PPS / AVS sweeps and the step walk are PD Spec's (user 2026-12-19): no level plans them, Deep neither.
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        const auto o = ct::with_level({}, l);
        for (const A a : {A::Pps, A::SprAvs}) CHECK_EQ(walk_rows(f, o, a), 0u);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        for (const auto& s : r.steps())
            if (s.group == ct::Group::Pd) { CHECK_EQ(ct::is_sweep(s), false); CHECK_EQ(int(s.detail) == int(ct::kDetailStepWalk), false); }
    }
}
static void test_level_maps_to_the_run_switches() {
    CHECK_EQ(int(ct::Options{}.level), int(ct::Level::Medium));
    CHECK_EQ(int(ct::Level::Medium), 0);   // 0 on every wire: data from before the level reads Medium
    ct::Options any; any.scp_sweep = true; any.svooc_cap = svooc_ceiling::Mode::On;
    const auto l = ct::with_level(any, ct::Level::Light), m = ct::with_level(any, ct::Level::Medium), d = ct::with_level({}, ct::Level::Deep);
    CHECK_EQ(l.scp_sweep, false); CHECK_EQ(int(l.svooc_cap), int(svooc_ceiling::Mode::Off));
    CHECK_EQ(m.scp_sweep, false); CHECK_EQ(int(m.svooc_cap), int(svooc_ceiling::Mode::On));   // the OPPO test from Medium
    CHECK_EQ(d.scp_sweep, true); CHECK_EQ(int(d.svooc_cap), int(svooc_ceiling::Mode::On));     // the SCP sweep: Deep only
    ct::Options a; a.svooc_cap = svooc_ceiling::Mode::UsbA;   // the retired usb-a mode survives Deep (wire value kept)
    CHECK_EQ(int(ct::with_level(a, ct::Level::Deep).svooc_cap), int(svooc_ceiling::Mode::UsbA));
    CHECK_EQ(int(l.level), int(ct::Level::Light)); CHECK_EQ(int(d.level), int(ct::Level::Deep));
    CHECK_EQ(int(ct::next_level(ct::Level::Light)), int(ct::Level::Medium));
    CHECK_EQ(int(ct::next_level(ct::Level::Medium)), int(ct::Level::Deep));
    CHECK_EQ(int(ct::next_level(ct::Level::Deep)), int(ct::Level::Light));
    CHECK_STR(ct::name(ct::Level::Light), "Light"); CHECK_STR(ct::name(ct::Level::Medium), "Medium"); CHECK_STR(ct::name(ct::Level::Deep), "Deep");
    CHECK_STR(ct::name(ct::Reason::Advertised), "advertised");
}
// The plan per level on one source: Light < Medium < Deep in rows that run and in time; Light lists every PDO / APDO once as
// Advertised, the 5 V one too (no PD Request row, no hunts, no step walk, no full-current rows, no PdLow unit).
static void test_level_plans_per_level() {
    Fake f; f.caps = level_caps();
    const auto pv = [&](ct::Level l) { return ct::Runner::preview(f.caps, ct::with_level({}, l), f.in); };
    const auto pl = pv(ct::Level::Light), pm = pv(ct::Level::Medium), pdp = pv(ct::Level::Deep);
    CHECK_EQ(pl.refusal, ct::Reason::None);
    CHECK_EQ(pl.runnable < pm.runnable, true); CHECK_EQ(pm.runnable < pdp.runnable, true);
    CHECK_EQ(pl.estimate_ms < pm.estimate_ms, true); CHECK_EQ(pm.estimate_ms < pdp.estimate_ms, true);
    CHECK_EQ(pl.max_mv, 5000);   // nothing above 5 V is asked
    std::printf("[levels] 5/9/15/20 V + PPS 21 V + PPS 11 V + AVS 20 V, every unit: Light %u run / %u rows ~%u s, Medium %u / %u ~%u s, "
                "Deep %u / %u ~%u s\n", unsigned(pl.runnable), unsigned(pl.total), unsigned(pl.estimate_ms / 1000), unsigned(pm.runnable),
                unsigned(pm.total), unsigned(pm.estimate_ms / 1000), unsigned(pdp.runnable), unsigned(pdp.total), unsigned(pdp.estimate_ms / 1000));
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd, ct::Unit::PdLow}), ct::Level::Light), f.in, true),
             ct::Reason::None);
    unsigned pending = 0, advertised[8] = {};
    for (const auto& s : r.steps()) {
        CHECK_EQ(int(ct::unit_of(s)), int(ct::Unit::Pd));   // Light plans no PdLow rows
        if (ct::is_mi_chain(s)) continue;                    // the Xiaomi chain row: Light keeps it (it sends nothing)
        if (s.verdict == ct::Verdict::Pending) ++pending;
        if (s.reason == ct::Reason::Advertised && s.pos < 8) ++advertised[s.pos];
        CHECK_EQ(s.hunt, false);
        CHECK_EQ(ct::is_step_walk(s) || ct::is_sweep(s), false);
    }
    CHECK_EQ(pending, 0u);   // no PD row is asked: not even the 5 V one
    for (unsigned pos = 1; pos <= 7; ++pos) CHECK_EQ(advertised[pos], 1u);
    // the advertised row names its whole offer: the fixed level, or the APDO's top
    for (const auto& s : r.steps()) if (s.reason == ct::Reason::Advertised && s.pos >= 1 && s.pos <= 7)
        CHECK_EQ(s.mv, f.caps.pdos[s.pos - 1].max_mv);
}
// A Light run of the PD unit alone asks the source nothing: the list in hand is the answer. No Request, no EPR ask when PDO 1 has
// no EPR bit (the unit's attach is the Xiaomi chain row's, which sends nothing); the AVS APDO is one listed row; the card's PD group still reads as a pass (it lists what is offered).
static void test_light_pd_only_run_asks_nothing() {
    Fake f; f.caps = level_caps(); f.in.pd.state = pd::SinkState::Ready; f.in.pd.mv = 5000;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd}), ct::Level::Light), f.in, true), ct::Reason::None);
    f.tick(r, 60000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    CHECK_EQ(f.choices.size(), size_t(0)); CHECK_EQ(f.pd_requests, 0); CHECK_EQ(f.entry_times.size(), size_t(0));
    CHECK_EQ(f.info_asks, 0);
    unsigned listed = 0; bool avs = false;
    for (const auto& s : r.steps()) {
        if (s.group != ct::Group::Pd || ct::is_mi_chain(s)) continue;
        CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip));
        if (s.reason == ct::Reason::Advertised) ++listed;
        avs |= s.algorithm == A::SprAvs && s.reason == ct::Reason::Advertised;
    }
    CHECK_EQ(listed >= 7, true);
    CHECK_EQ(avs, true);
    // the Review's preview still counts the caps listing as the run: START is not "nothing to run"
    const auto pv = ct::Runner::preview(f.caps, ct::with_level(with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd}), ct::Level::Light), f.in);
    CHECK_EQ(pv.runnable, 1); CHECK_EQ(pv.max_mv, 0);
}
// EPR caps are asked only of a source whose PDO 1 carries the EPR bit; one without it gets no ask and no EPR rows.
static void test_light_asks_epr_caps_only_when_pdo1_is_epr_capable() {
    for (const bool capable : {false, true}) {
        Fake f = capable ? epr_capable_fake() : Fake();
        f.info_mode = 1;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level({.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs) | ct::bit(A::SprAvs)}, ct::Level::Light), f.in, true),
                 ct::Reason::None);
        f.tick(r, 90000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        CHECK_EQ(f.info_asks, capable ? 1 : 0);
        CHECK_EQ(f.choices.size(), size_t(0)); CHECK_EQ(f.entry_times.size(), size_t(0)); CHECK_EQ(f.pd_requests, 0);
        unsigned epr_rows = 0;
        for (const auto& s : r.steps()) epr_rows += (s.algorithm == A::Epr || s.algorithm == A::EprAvs) && s.reason == ct::Reason::Advertised;
        CHECK_EQ(epr_rows >= 3, capable);
    }
}
// The whole Light run, every unit, against a source that also lists a UFCS mode set and grows its list mid-run: the Fake's
// recorded requests show nothing above or below 5 V, no EPR entry, no hunt. EPR-capable twice: with an EPR cable and without.
static void test_light_run_requests_nothing_but_5v() {
    for (const bool epr_cable : {false, true}) {
        Fake f; f.caps = level_caps(true); f.caps.num_pdos = 6; f.caps.pdos[6] = {};
        f.grown = level_caps(true); f.grow_after_ms = 400;   // the AVS APDO arrives with a later list
        if (epr_cable) { f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true; }
        f.epr_caps = level_caps(true); f.epr_caps.epr = true; f.epr_caps.num_pdos = 8;
        f.epr_caps.pdos[7] = pd::decode_pdo(((28000u / 50) << 10) | 500);
        const auto ucaps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 5000), ufcs_mode(2, 5000, 20000, 1000, 3000)});
        const auto scaps = scp_caps_of(3300, 20000, 1000, 6000);
        f.serve_caps = &ucaps;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level({}, ct::Level::Light), f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done || r.state() == ct::State::Stopped; }, 900000), true);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        for (const auto& s : r.steps()) CHECK_EQ(s.group == ct::Group::Pd && s.verdict == ct::Verdict::Pass, false);   // no PD row ran
        CHECK_EQ(f.choices.size(), size_t(0)); CHECK_EQ(f.pd_requests, 0);   // the 5 V PDO is not asked either
        for (const int mv : f.fc_mvs) CHECK_EQ(mv, 5000);
        CHECK_EQ(f.entry_times.size(), size_t(0));
        unsigned ufcs_adv = 0;
        for (const auto& s : r.steps()) {
            CHECK_EQ(s.verdict == ct::Verdict::Pass && s.mv != 5000, false);
            if (s.group == ct::Group::Ufcs && s.reason == ct::Reason::Advertised) ++ufcs_adv;
        }
        CHECK_EQ(ufcs_adv > 0, true);   // the modes the adapter read back are recorded, not asked
        (void)scaps;
    }
}
// Light answers "we have EPR": the EPR levels the source lists in its informational EPR list (asked once, no EPR entry) are one
// Advertised row each, never the cable-limit skip a Medium run gives them when the cable cannot carry EPR, never a Request.
static void test_light_lists_the_epr_levels_as_advertised() {
    for (const bool epr_cable : {false, true}) {
        Fake f = epr_capable_fake();
        f.info_mode = 1;
        if (epr_cable) { f.in.cable_mv = 50000; f.in.cable_ma = 5000; f.in.cable_observed = true; }
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level({.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs)}, ct::Level::Light), f.in, true), ct::Reason::None);
        f.tick(r, 90000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        unsigned levels = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
            ++levels;
            CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip));
            CHECK_EQ(int(s.reason), int(ct::Reason::Advertised));
        }
        CHECK_EQ(levels >= 3, true);   // 28 V, 36 V, 48 V and the EPR AVS range of the fake's list
        CHECK_EQ(f.info_asks, 1);
        for (const auto& c : f.choices) { CHECK_EQ(c.pos, 1); CHECK_EQ(c.mv, 5000); CHECK_EQ(c.hunt, false); }
        CHECK_EQ(f.entry_times.size(), size_t(0));
    }
}
// The default cable identity (EPR 50 V / 5 A spoof, owner decision 2026-11-17): the K2 presents the cable, nobody read one. A source
// whose PDO 1 has the EPR bit gets its EPR fixed levels and EPR AVS tested up to the monitor ceiling, SPR AVS runs, and nothing is
// skipped as a physical cable limit. Inputs as apply_cable() / confirmed_start produce them: the built-in's own cable VDO limits.
static Fake epr_spoof_fake() {
    Fake f = epr_capable_fake();
    const auto facts = ctcable::facts(emrec::builtin_cable(ctcable::kBuiltinKind));
    CHECK_EQ(facts.max_mv, 50000); CHECK_EQ(facts.max_ma, 5000);
    f.in.spoof_on = true; f.in.spoof_mv = facts.max_mv; f.in.spoof_ma = facts.max_ma;
    f.in.cable_observed = false; f.in.cable_mv = 20000; f.in.cable_ma = 3000;   // nobody read a cable
    f.in.cap_mv = 36000;
    f.caps.num_pdos = 2; f.caps.pdos[1] = pd::decode_pdo(0xE0000000 | (50u << 10) | 200);   // SPR AVS
    f.info_list.pdos[1] = f.caps.pdos[1];
    f.epr_caps = f.info_list;
    return f;
}
static void test_epr_spoof_identity_tests_epr_and_avs() {
    Fake f = epr_spoof_fake();
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level({.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs) | ct::bit(A::SprAvs)}, ct::Level::Deep), f.in, true),
             ct::Reason::None);
    f.tick(r, 600000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    unsigned mv28 = 0, mv36 = 0, mv48 = 0, epr_avs_pass = 0, spr_avs_pass = 0;
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.reason == ct::Reason::CableLimit, false);   // the spoof identity's limits allow it: never "physical cable limit"
        if (s.algorithm == A::Epr && s.mv == 28000) { mv28 += s.verdict == ct::Verdict::Pass; }
        if (s.algorithm == A::Epr && s.mv == 36000) { mv36 += s.verdict == ct::Verdict::Pass; }
        if (s.algorithm == A::Epr && s.mv == 48000) { CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip)); CHECK_EQ(int(s.reason), int(ct::Reason::OverCap)); ++mv48; }
        if (s.algorithm == A::EprAvs && s.verdict == ct::Verdict::Pass) { ++epr_avs_pass; CHECK_EQ(s.mv <= 36000, true); }
        if (s.algorithm == A::SprAvs && s.verdict == ct::Verdict::Pass) ++spr_avs_pass;
    }
    CHECK_EQ(mv28, 1); CHECK_EQ(mv36, 1); CHECK_EQ(mv48, 1);
    CHECK_EQ(epr_avs_pass >= 1, true);
    CHECK_EQ(spr_avs_pass >= 1, true);
    for (const auto& c : f.choices) CHECK_EQ(c.mv <= 36000, true);
    CHECK_EQ(f.in.pd.epr_mode, false);
}
// Cable identity Off, cable unread, an EPR-capable SPR list (Baseus 140 W on its own cable, 2026-11-17): the EPR rows must be asked
// (entry attempted), never skipped as "not offered" - not in the first PD attach, and not after a source Hard Reset that threw the K2
// out of EPR mode right after the entry (the source re-announces its SPR list).
static Fake epr_unread_fake() {
    Fake f = epr_spoof_fake();
    f.in.spoof_on = false; f.in.spoof_mv = 0; f.in.spoof_ma = 0;
    return f;
}
static void test_epr_capable_list_never_gives_epr_rows_not_offered() {
    for (int cuts = 0; cuts <= 4; ++cuts) {
        Fake f = epr_unread_fake();
        if (cuts <= 2) f.entry_resets_row = cuts; else if (cuts == 3) f.pd_drop_at = 2;   // 3: the source drops out on the first PD row after the entry
        else f.epr_row_hr = 1;   // 4: the first PD row Request after the entry is answered by a Hard Reset that drops EPR mode (owncable run)
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed) | ct::bit(A::Epr) | ct::bit(A::EprAvs) | ct::bit(A::SprAvs)}, ct::Level::Deep), f.in, true),
                 ct::Reason::None);
        f.tick(r, 600000);
        CHECK_EQ(int(r.state()), int(ct::State::Done));
        unsigned epr_rows = 0, epr_pass = 0;
        for (const auto& s : r.steps()) {
            if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
            ++epr_rows; epr_pass += s.verdict == ct::Verdict::Pass;
            if (s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::OverCap) continue;
            CHECK_EQ(s.reason == ct::Reason::NoOffer, false);
        }
        CHECK_EQ(epr_rows >= 3, true);
        CHECK_EQ(epr_pass >= 2, true);
        CHECK_EQ(f.entry_times.size() >= 1, true);
        // the journal never carries a "not offered" EPR row either (it is written when the rows are final)
        for (const auto& s : f.records)
            if ((s.algorithm == A::Epr || s.algorithm == A::EprAvs) && s.verdict == ct::Verdict::Skip) CHECK_EQ(s.reason == ct::Reason::NoOffer, false);
    }
}
// Light only lists, spoof or not: no EPR entry, no Request above the 5 V row.
static void test_epr_spoof_identity_at_light_makes_no_requests() {
    Fake f = epr_spoof_fake();
    f.info_mode = 1;
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, ct::with_level({.selected = ct::bit(A::Epr) | ct::bit(A::EprAvs) | ct::bit(A::SprAvs)}, ct::Level::Light), f.in, true),
             ct::Reason::None);
    f.tick(r, 90000);
    CHECK_EQ(int(r.state()), int(ct::State::Done));
    unsigned levels = 0;
    for (const auto& s : r.steps()) {
        CHECK_EQ(s.reason == ct::Reason::CableLimit, false);
        if (s.algorithm != A::Epr && s.algorithm != A::EprAvs) continue;
        ++levels;
        CHECK_EQ(int(s.verdict), int(ct::Verdict::Skip)); CHECK_EQ(int(s.reason), int(ct::Reason::Advertised));
    }
    CHECK_EQ(levels >= 3, true);
    CHECK_EQ(f.entry_times.size(), size_t(0));
    CHECK_EQ(f.fc_requests, 0);
    for (const auto& c : f.choices) { CHECK_EQ(c.pos, 1); CHECK_EQ(c.mv, 5000); CHECK_EQ(c.hunt, false); }
}
// ---- Interludes (identity probe, SVOOC ceiling) ----------------------------------------------------------------------------------
// What the Running page rests its grid window on while no plan row is in flight. The plan's index already sits on the next unit in
// the probe, so the window stays on the last row done there.
static void test_the_identity_probe_window_is_an_interlude() {
    Fake f; f.in.pd.state = pd::SinkState::Ready; f.probe_mode = 2; ct::Runner r(f);   // 2 = the charger ignores the probe: the window runs to its cap
    const auto o = with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd, ct::Unit::Qc2});
    CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.probing(); }, 60000), true);
    CHECK_EQ(int(r.interlude()), int(ct::Interlude::Probe));
    const ct::Step& last = r.steps()[r.index() - 1];
    CHECK_EQ(int(last.group), int(ct::Group::Pd));   // the unit just done, not the next one's first row
    CHECK_EQ(int(r.window_step().group), int(last.group)); CHECK_EQ(int(r.window_step().mv), int(last.mv));
    CHECK_EQ(run_until(f, r, [&] { return !r.probing(); }, 60000), true);
    CHECK_EQ(int(r.interlude()), int(ct::Interlude::None));
}
static void test_the_svooc_ceiling_stage_is_an_interlude() {
    Fake f; f.caps = {}; f.ceil_judged_ms = 3000;
    ct::Runner r(f);
    ceiling_run(f, r, sc::Mode::On);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Ceiling; }, 120000), true);
    CHECK_EQ(int(r.interlude()), int(ct::Interlude::Ceiling));
    const ct::Step& done = r.steps()[std::min(r.index(), r.steps().size() - 1)];   // the index did not move: the family row just detected
    CHECK_EQ(int(r.window_step().group), int(done.group)); CHECK_EQ(done.verdict == ct::Verdict::Pass, true);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 120000), true);
    CHECK_EQ(int(r.interlude()), int(ct::Interlude::None));
}
// A Light run resumed after a power loss is replanned Light (the level rides in the journal meta) and still asks only 5 V.
// The schema-2 page says which level the run in hand ran at: run_selected bits 28..29 (the draft's own level is in the draft
// mask), so a results export names the run's level even after the next run's level was changed.
static void test_the_page_names_the_run_level() {
    for (const auto lv : {ct::Level::Medium, ct::Level::Light, ct::Level::Deep}) {
        Fake f; f.caps = level_caps(); ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, ct::with_level(with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd}), lv), f.in, true), ct::Reason::None);
        std::array<uint8_t, remote::kMaxRspPayload> b{};
        CHECK_EQ(remote::encode_charger_test(b, remote::charger_test_snapshot(r), 0, false, 2) >= remote::kChargerTestHeader2, true);
        const uint32_t run_sel = uint32_t(b[15]) | uint32_t(b[16]) << 8 | uint32_t(b[17]) << 16 | uint32_t(b[18]) << 24;
        CHECK_EQ((run_sel >> 28) & 3u, unsigned(lv));
        CHECK_EQ(run_sel & 0x0FFFFFFFu, r.evidence().selected & 0x0FFFFFFFu);
    }
}
static void test_a_resumed_light_run_stays_light() {
    const auto o = ct::with_level(with_units(ct::kDefaultAlgorithms, {ct::Unit::Pd, ct::Unit::Qc2, ct::Unit::Ufcs}), ct::Level::Light);
    const auto ucaps = ufcs_caps_of({ufcs_mode(1, 3400, 11000, 1000, 5000)});
    Fake rf; rf.caps = level_caps(); rf.serve_caps = &ucaps; ct::Runner ref(rf);
    CHECK_EQ(ref.start(rf.caps, o, rf.in, true), ct::Reason::None);
    rf.tick(ref, 400000);
    CHECK_EQ(int(ref.state()), int(ct::State::Done));
    const size_t total = rf.events;
    size_t resumed_runs = 0;
    // Power lost at every event; every other cut also loses the meta record (the replay then has the header and rows only, as
    // after a cut between the header and the meta): the resumed run must stay Light either way.
    for (size_t k = 0; k < total; ++k) {
        const bool with_meta = k % 2 == 0;
        k2test::RamDisk fl(96); JStore js(fl); cj::Journal& j = js.j;
        Fake f; f.caps = level_caps(); f.serve_caps = &ucaps; ct::Runner r(f);
        f.jr = &j; f.rn = &r; f.cut_event = k;
        if (r.start(f.caps, o, f.in, true) != ct::Reason::None) { CHECK_EQ(0, 1); continue; }
        if (f.dead) continue;
        j.begin(r.run_id(), o, r.evidence(), r.steps());
        if (with_meta) j.meta({.units = o.units, .level = o.level});
        for (int n = 0; n < 4000 && !f.dead && r.state() != ct::State::Done; ++n) f.tick(r, 100);
        f.k2_rebooted();
        ct::Runner r2(f); f.rn = &r2;
        cj::Replay rep; j.replay(rep);
        if (!rep.found || !rep.unfinished) continue;
        if (with_meta) CHECK_EQ(int(rep.options.level), int(ct::Level::Light));
        r2.restore(rep.options, rep.evidence, rep.run_id, {rep.steps.data(), rep.count}, rep.phase, rep.phase_index, rep.resumed,
                   rep.attempt_index, rep.attempts);
        CHECK_EQ(int(r2.level()), int(ct::Level::Light));   // from the meta, or read back from the Light rows without it
        if (r2.resume(f.in, true) != ct::Reason::None) continue;
        for (int n = 0; n < 8000 && r2.state() != ct::State::Done && r2.state() != ct::State::Stopped; ++n) f.tick(r2, 100);
        CHECK_EQ(int(r2.state()), int(ct::State::Done));
        for (const auto& c : f.choices) CHECK_EQ(c.mv, 5000);
        for (const int mv : f.fc_mvs) CHECK_EQ(mv, 5000);
        ++resumed_runs;
    }
    CHECK_EQ(resumed_runs > 4, true);
}
// A spoofed cable identity (Ra mode, nothing physical read): the identity is the cable the source saw, so the PPS full-current row
// asks up to what the identity's cable VDO says (capped at 5 A, never above the APDO), not the 3 A default of an unread cable
// (Xiaomi 20K bank, EPR 50V 5A spoof, PPS 5-11 V 5 A after the 0x2717 chain: row "11V" asked 3000 mA, run 2026-11-17-full-epr).
static bool asked_full(const Fake& f, unsigned mv, unsigned ma) {
    for (const auto& c : f.choices) if (c.pos == 2 && c.mv == mv && c.ma == ma && !c.hunt) return true;
    return false;
}
static void test_pps_full_current_row_follows_a_spoofed_5a_identity() {
    {   // spoof on, 5 A identity, APDO 5 A: 5 A
        Fake f; f.caps = pps_caps(11000, 5000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        const auto rows = full_rows(r);
        CHECK_EQ(rows.size(), 1);
        if (rows.size() == 1) { CHECK_EQ(rows[0].mv, 11000); CHECK_EQ(rows[0].ma, 5000); }
        f.tick(r, 200000);
        CHECK_EQ(asked_full(f, 11000, 5000), true);
        for (const auto& s : full_rows(r)) CHECK_EQ(s.ma, 5000);   // the row (its label) and the Request agree
    }
    {   // spoof on, 5 A identity, APDO 3 A: never above the offer
        Fake f; f.caps = pps_caps(11000, 3000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        const auto rows = full_rows(r);
        CHECK_EQ(rows.size(), 1);
        if (rows.size() == 1) CHECK_EQ(rows[0].ma, 3000);
    }
    {   // spoof off, unread cable: the 3 A default
        Fake f; f.caps = pps_caps(11000, 5000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false; f.in.spoof_on = false;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.tick(r, 200000);
        CHECK_EQ(asked_full(f, 11000, 3000), true);
        for (const auto& c : f.choices) CHECK_EQ(c.hunt || c.ma <= 3000, true);
    }
    {   // spoof on but a 3 A cable was read: the read cable wins
        Fake f; f.caps = pps_caps(11000, 5000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = true;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        const auto rows = full_rows(r);
        CHECK_EQ(rows.size(), 1);
        if (rows.size() == 1) CHECK_EQ(rows[0].ma, 3000);
    }
}
// The APDO's current rises after the plan was made (the Xiaomi 0x2717 chain re-announces PPS 5-11 V 3 A as 5 A): the full-current
// row asks the current of the list in hand, not the one it was planned from. Both paths: the list arrives while the PD rows run
// (follow_list's per-row pass) and before any PD row ran (the PD rows are planned again).
static void test_pps_full_current_row_follows_a_reannounced_current() {
    {   // mid-unit: a 1 A row of the APDO is running when the list changes
        Fake f; f.caps = pps_caps(11000, 3000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].algorithm == A::Pps; }), true);
        f.caps = pps_caps(11000, 5000);
        f.tick(r, 200000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(asked_full(f, 11000, 5000), true);
        CHECK_EQ(asked_full(f, 11000, 3000), false);
        const auto rows = full_rows(r);
        CHECK_EQ(rows.size(), 1);
        if (rows.size() == 1) { CHECK_EQ(rows[0].ma, 5000); CHECK_EQ(rows[0].verdict, ct::Verdict::Pass); }
    }
    {   // before the first PD row: the replan reads the new list
        Fake f; f.caps = pps_caps(11000, 3000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        f.caps = pps_caps(11000, 5000);
        f.tick(r, 200000);
        CHECK_EQ(asked_full(f, 11000, 5000), true);
        CHECK_EQ(asked_full(f, 11000, 3000), false);
    }
    {   // no spoof, unread cable: the re-announce changes nothing, the row stays at 3 A
        Fake f; f.caps = pps_caps(11000, 3000); ct::Runner r(f);
        f.in.cable_mv = 20000; f.in.cable_ma = 3000; f.in.cable_observed = false;
        CHECK_EQ(r.start(f.caps, kPd, f.in, true), ct::Reason::None);
        CHECK_EQ(run_until(f, r, [&] { return a_pd_row_is_running(r) && r.steps()[r.index()].algorithm == A::Pps; }), true);
        f.caps = pps_caps(11000, 5000);
        f.tick(r, 200000);
        CHECK_EQ(asked_full(f, 11000, 3000), true);
        for (const auto& c : f.choices) CHECK_EQ(c.hunt || c.ma <= 3000, true);
    }
}

// ---- cable-gated list (OnePlus 120W, hardware 2026-12-12) -------------------------------------------------------------------------
// The source reads the presented cable but sends its first list of every attach without the cable-gated PDOs (6 PDOs at 3 A); only
// a later Get_Source_Cap brings them (7 PDOs: 20 V 3.25 A, PPS 3.3-21 V 5 A). Each unit's attach starts on the first list again.
static pd::SourceCaps gated_first() {
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1; c.num_pdos = 6; c.raw_header = 0x6181;
    const unsigned volts[] = {5000, 9000, 12000, 15000, 20000};
    for (unsigned n = 0; n < 5; ++n) c.pdos[n] = pd::decode_pdo(((volts[n] / 50) << 10) | 300);
    c.pdos[5] = pd::decode_pdo(0xc0000000u | (110u << 17) | (33u << 8) | 60);   // PPS 3.3-11 V 3 A
    return c;
}
static pd::SourceCaps gated_full() {
    pd::SourceCaps c = gated_first(); c.num_pdos = 7; c.raw_header = 0x7181;
    c.pdos[4] = pd::decode_pdo(((20000u / 50) << 10) | 325);                      // 20 V 3.25 A
    c.pdos[6] = pd::decode_pdo(0xc0000000u | (210u << 17) | (33u << 8) | 100);  // PPS 3.3-21 V 5 A
    return c;
}
static Fake& gated_fake(Fake& f, int ask_mode, bool read) {
    f.first_list = gated_first(); f.gated_list = gated_full(); f.caps = gated_first(); f.ask_mode = ask_mode;
    f.in.cable_read = read; f.in.pd.state = pd::SinkState::Ready;
    return f;
}
static unsigned rows_at(const ct::Runner& r, uint8_t pos, ct::Unit u) {
    unsigned n = 0;
    for (const auto& s : r.steps()) n += s.group == ct::Group::Pd && s.pos == pos && ct::unit_of(s) == u;
    return n;
}
static unsigned asks_note(const ct::Runner& r) { return r.evidence().caps_ask_miss; }
// The OnePlus 120W's own lists (top plug, OnePlus identity): the first list of the attach has
// 6 PDOs; the answer to Get_Source_Cap inserts PPS 5-5.9 V 5.1 A at slot 6 and moves PPS 5-21 V 3.25 A to slot 7.
static pd::SourceCaps oneplus_caps(bool gated) {
    const uint32_t first[] = {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x00064145, 0xC1A43241};
    const uint32_t full[] = {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x00064145, 0xC0763266, 0xC1A43241};
    pd::SourceCaps c; c.valid = true; c.spec_rev = 2; c.active_cc = 1;
    c.raw_header = gated ? 0x79A1 : 0x61A1; c.num_pdos = gated ? 7 : 6;
    for (unsigned n = 0; n < c.num_pdos; ++n) c.pdos[n] = pd::decode_pdo(gated ? full[n] : first[n]);
    return c;
}
static void test_cable_gated_list_on_the_oneplus_lists() {
    Fake f; f.first_list = oneplus_caps(false); f.gated_list = oneplus_caps(true); f.caps = f.first_list; f.ask_mode = 1;
    f.in.cable_read = true; f.in.pd.state = pd::SinkState::Ready;
    f.in.spoof_on = true; f.in.spoof_mv = 20000; f.in.spoof_ma = 5000; f.in.cable_observed = false;   // the presented OnePlus cable
    ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.caps_asks, 1);   // one PD unit: these APDOs start at 5 V, so there is no PdLow attach
    CHECK_EQ(r.evidence().num_pdos, 7);
    unsigned wide = 0, low51 = 0;
    for (const auto& s : r.steps()) {
        if (s.algorithm != A::Pps) continue;
        if (s.pos == 7) { ++wide; CHECK_EQ(pd::decode_pdo(s.pdo).max_mv, 21000u); }
        if (s.pos == 6) { ++low51; CHECK_EQ(pd::decode_pdo(s.pdo).max_mv, 5900u); }
    }
    std::printf("[caps-ask] OnePlus lists: %u rows on PPS 5-21V (slot 7), %u on PPS 5-5.9V 5.1A (slot 6)\n", wide, low51);
    CHECK_EQ(wide > 0, true); CHECK_EQ(low51 > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(unsigned(r.evidence().rebalanced), 0u);
    CHECK_EQ(asks_note(r), 0u);
}
// Open limit: the read is sampled when the contract settles. A source that reads the cable only after that gets no ask (the hardware
// read comes ~170 ms before the first list).
static void test_cable_gated_read_after_the_contract_is_not_asked() {
    Fake f; gated_fake(f, 1, false); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Baseline && f.detaches > 0; }, 30000), true);
    f.in.cable_read = true;   // too late: the attach is over
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.caps_asks, 0);
    CHECK_EQ(r.evidence().num_pdos, 6);
}
// Both PD units (Pd, PdLow) re-attach and each asks once: the plan has the gated APDO in both units, nothing is withdrawn.
// Behind a vendor chain seen to its end the ask leaves at once; one that went wrong, or that changed nothing on a source still under
// 5 A, is asked again after the full settle and the run stays with that.
static void test_the_ask_behind_a_finished_chain() {
    uint32_t first[2] = {};
    for (const bool done : {false, true}) {
        Fake f; gated_fake(f, 1, true); f.in.chain_done = done; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
        first[done] = first_request_ms(f, r);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.caps_asks, 2);                       // the question is never dropped
        CHECK_EQ(r.evidence().num_pdos, 7);             // and the rows follow its answer
        CHECK_EQ(rows_at(r, 7, ct::Unit::Pd) > 0, true);
        CHECK_EQ(asks_note(r), 0u);
    }
    CHECK_EQ(first[0] - first[1] >= 700u, true);
    {   // answered by a Hard Reset
        Fake f; gated_fake(f, 4, true); f.in.chain_done = true; ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.caps_asks, 2);
        CHECK_EQ(f.ask_times[1] - f.ask_times[0] >= pd::kCapsAskSettleMs, true);
        CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
        CHECK_EQ(only_pass_or_skip(r), true);
    }
    for (const unsigned ma : {3000u, 5000u}) {   // the same list again: only a 5 A identity makes it suspect, and once per run
        Fake f; gated_fake(f, 1, true); f.gated_list = f.first_list; f.in.chain_done = true;
        f.in.spoof_on = true; f.in.spoof_mv = 20000; f.in.spoof_ma = uint16_t(ma);
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.caps_asks, ma >= 5000 ? 3 : 2);
    }
}
// A chain that ended with the sink's own Get_Source_Cap, asked after the cable read and answered, has asked the question. Everything
// else is asked as before: no answered ask of the chain, an ask from before the cable read, a list under what the cable allows.
static void test_the_chains_own_answered_ask_is_the_attachs() {
    enum { Own, NoAnswer, AskedBeforeRead, Under };
    uint32_t first[4] = {};
    for (const int k : {Own, NoAnswer, AskedBeforeRead, Under}) {
        Fake f; gated_fake(f, 1, true); f.step_ms = 20;
        if (k != Under) f.caps = f.first_list = gated_full();
        f.in.spoof_on = true; f.in.spoof_mv = 20000; f.in.spoof_ma = 5000; f.in.cable_quiet = false;
        pd::XiaomiTrace xm; xm.authed_at = 1; f.in.xm = &xm;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
        for (unsigned n = 0; n < 300000 && r.state() != ct::State::Done; n += 20) {
            const uint32_t up = f.rd_on && f.back_done ? f.in.now - f.rd_on_at - f.back_ms : 0;   // the chain ends 0.6 s into the attach
            if (k != AskedBeforeRead && up >= 600 && up < 620) xm.authed_at = f.in.now;
            f.in.chain_answered = k != NoAnswer && up >= 600;
            f.in.chain_done = up >= 600 + pd::kChainSettleMs;
            f.tick(r, 20);
            if (!first[k] && !f.req_times.empty()) first[k] = f.req_times[0];
        }
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.caps_asks, k == Own ? 0 : 2);
        CHECK_EQ(r.evidence().num_pdos, 7);
        CHECK_EQ(rows_at(r, 7, ct::Unit::Pd) > 0, true);
        CHECK_EQ(asks_note(r), 0u);
        CHECK_EQ(only_pass_or_skip(r), true);
    }
    std::printf("[caps-ask] first request: the chain's own answer %u ms, asked again %u ms\n", unsigned(first[Own]), unsigned(first[NoAnswer]));
    CHECK_EQ(first[NoAnswer] - first[Own] >= pd::kChainSettleMs, true);
    CHECK_EQ(first[AskedBeforeRead], first[NoAnswer]);
}
// Behind the chain's own answer the EPR entry comes 0.3 s earlier, 1.3 s into the SPR list (Baseus 140W, 2026-12-30). That list came twice, before the
// chain and as the answer, so the K2's own EPR exit still brings back a known one: the next row goes out as fast as with the second ask. A list
// the chain changed was heard once, one that differs after the exit is new: both settle in full.
static void test_the_chains_answer_keeps_the_list_known_behind_an_epr_exit() {
    enum { Asked, Own, ChainChanged, ExitDiffers, Cases };
    uint32_t held[Cases] = {}, wait[Cases] = {};
    for (int k = 0; k < Cases; ++k) {
        Fake f = epr_run_fake(); f.step_ms = 20; f.release_ps_rdy = true; f.exit_rdy_ms = 80; f.info_mode = 1; f.info_list = f.epr_caps;
        f.in.cable_read = true; f.in.cable_quiet = false; f.ask_mode = 1; f.ask_answer_ms = 20; f.ask_req_ms = 60;
        f.in.spoof_on = true; f.in.spoof_mv = 50000; f.in.spoof_ma = 5000; f.in.cable_observed = false;
        f.caps.pdos[3] = pd::decode_pdo(((20000u / 50) << 10) | 500);   // the list has all a 5 A cable allows
        f.first_list = f.gated_list = f.epr_caps = f.info_list = f.caps;
        for (pd::SourceCaps* c : {&f.epr_caps, &f.info_list}) { c->epr = true; c->num_pdos = 8; c->pdos[7] = pd::decode_pdo((560u << 10) | 500); }
        const pd::SourceCaps last = f.first_list;
        if (k == ChainChanged) f.first_list.pdos[1] = pd::decode_pdo((180u << 10) | 200);
        pd::XiaomiTrace xm; xm.authed_at = 1; f.in.xm = &xm;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(ct::bit(A::Pd3Fixed) | ct::bit(A::Epr), {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        uint32_t list = 0, entry = 0, back = 0; bool was = false;
        for (unsigned n = 0; n < 300000 && r.state() != ct::State::Done; n += 20) {
            const uint32_t up = f.rd_on && f.back_done ? f.in.now - f.rd_on_at - f.back_ms : 0;
            if (up >= 560 && up < 580) { xm.authed_at = f.in.now; if (k == ChainChanged) { f.caps = last; f.caps.active_cc = 1; } }
            f.in.chain_answered = k != Asked && up >= 640;
            f.in.chain_done = up >= 640 + pd::kChainSettleMs;
            if (!list && up) list = f.in.now - up;
            if (!entry && f.in.pd.epr_mode) entry = f.in.now;
            if (was && !f.in.pd.epr_mode && f.exited && !back) {
                back = f.in.now;
                if (k == ExitDiffers) f.caps.pdos[1] = pd::decode_pdo((180u << 10) | 200);
            }
            was = f.in.pd.epr_mode;
            f.tick(r, 20);
            if (back && !wait[k] && !f.exit_times.empty()) wait[k] = f.exit_times[0] - back;
        }
        held[k] = entry - list;
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(f.caps_asks, k == Asked ? 1 : 0);
        CHECK_EQ(only_pass_or_skip(r), true);
        std::printf("[known list] case %d: SPR list %u ms before the entry, next request %u ms behind the exit\n", k, unsigned(held[k]), unsigned(wait[k]));
    }
    CHECK_EQ(held[Asked] >= ct::kListSettleMs && held[Own] < ct::kListSettleMs, true);   // the case at hand
    CHECK_EQ(wait[Own], wait[Asked]);
    CHECK_EQ(wait[Own] <= 80 + ct::kPdBackMs + 60, true);
    CHECK_EQ(wait[ChainChanged] >= ct::kListSettleMs, true);
    CHECK_EQ(wait[ExitDiffers] >= ct::kListSettleMs, true);
}
// The Deep cable check's 3 A read brings the same list again, as it must. A list at 3 A has all that cable allows and is not asked again; one
// under it is, as is one after a Hard Reset. The 5 A read and the attaches after it still ask right behind the chain. The same list under
// the 5 A read is the suspect case, and the whole run asks late from there.
static void test_the_3a_cable_read_does_not_slow_the_later_asks() {
    if constexpr (!ct::kCableCheck) return;
    const auto l3 = cc_list(3000, false), l5 = cc_list(5000, true);
    auto l2 = cc_list(2000, false);
    l2.pdos[0] = pd::decode_pdo((5000 / 50 << 10) | 200);
    enum { Follows, Capped, Reset3A, Under3A };   // the list follows the cable, stays at 3 A, a Hard Reset answers the 3 A read's ask, 2 A in that read
    uint32_t waited[4] = {};
    for (const int k : {Follows, Capped, Reset3A, Under3A}) {
        const auto& r3 = k == Under3A ? l2 : l3;
        Fake f; f.caps = f.first_list = l3; f.ask_mode = 1;
        f.read3_is_runs = true; f.in.chain_done = true; f.in.spoof_on = true; f.in.spoof_mv = 20000; f.in.spoof_ma = 5000;
        const pd::SourceCaps* last = k == Capped ? &l3 : &l5;
        f.cc_ret = {ct::CableSkip::Ran, ct::CableSkip::Ran, ct::CableSkip::Ran};
        f.cc_caps = {&l3, &r3, last};
        ct::Runner r(f);
        r.start(f.caps, ct::with_level({.selected = ct::bit(A::Pd3Fixed)}, ct::Level::Deep), f.in, true);
        std::vector<uint32_t> at[4];
        size_t seen = 0;
        CHECK_EQ(run_until(f, r, [&] {
            const size_t read = f.cable_log.size();   // 1 = no e-marker, 2 = the 3 A cable, 3 = the 5 A one
            f.in.cable_read = read >= 2;
            f.gated_list = f.first_list = read >= 3 ? *last : read == 2 ? r3 : l3;
            f.ask_mode = k == Reset3A && read == 2 && at[2].empty() ? 4 : 1;
            for (; seen < f.ask_times.size(); ++seen) at[std::min<size_t>(read, 3)].push_back(f.ask_times[seen]);
            return r.state() == ct::State::Done; }, 600000), true);
        CHECK_EQ(at[2].size(), k == Reset3A || k == Under3A ? 2u : 1u);
        if (at[2].size() == 2) CHECK_EQ(at[2][1] - at[2][0] >= pd::kCapsAskSettleMs, true);
        CHECK_EQ(at[3].size() >= 1, true);
        CHECK_EQ(at[3].size(), k == Capped ? 2u : 1u);
        if (!at[2].empty() && !at[3].empty()) waited[k] = at[3][0] - at[2].back();
    }
    CHECK_EQ(waited[Reset3A] - waited[Follows] >= 700u, true);   // that one went wrong for real: every later ask waits
    CHECK_EQ(waited[Under3A], waited[Follows]);
}
static void test_cable_gated_list_is_asked_at_every_pd_attach() {
    Fake f; gated_fake(f, 1, true); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.attaches_pd, 2);    // Pd and PdLow; the run ends detached, with no closing attach
    CHECK_EQ(f.caps_asks, 2);      // one per unit attach
    CHECK_EQ(r.evidence().num_pdos, 7);
    CHECK_EQ(rows_at(r, 7, ct::Unit::Pd) > 0, true);
    CHECK_EQ(rows_at(r, 7, ct::Unit::PdLow) > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::CapsChanged), 0u);
    CHECK_EQ(unsigned(r.evidence().rebalanced), 0u);
    CHECK_EQ(asks_note(r), 0u);
    CHECK_EQ(only_pass_or_skip(r), true);
    bool full = false;   // the 20 V row asks the gated 3.25 A
    for (const auto& s : r.steps()) full |= s.algorithm == A::Pd3Fixed && s.mv == 20000 && pd::decode_pdo(s.pdo).max_ma == 3250;
    CHECK_EQ(full, true);
}
// No cable read on the attach: nothing is asked and the run plans on the first list, as before.
static void test_cable_gated_list_not_asked_without_a_read() {
    Fake f; gated_fake(f, 1, false); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.caps_asks, 0);
    CHECK_EQ(r.evidence().num_pdos, 6);
    CHECK_EQ(rows_at(r, 7, ct::Unit::Pd), 0u);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
    CHECK_EQ(asks_note(r), 0u);
}
// The cost: the first row waits for the settle (800 ms) and the answer, once per PD attach.
static void test_cable_gated_ask_costs_about_a_second_per_attach() {
    Fake a; gated_fake(a, 1, false); ct::Runner ra(a);
    CHECK_EQ(ra.start(a.caps, with_units(kPd.selected, {ct::Unit::Pd}), a.in, true), ct::Reason::None);
    const uint32_t plain = first_request_ms(a, ra);
    Fake b; gated_fake(b, 1, true); ct::Runner rb(b);
    CHECK_EQ(rb.start(b.caps, with_units(kPd.selected, {ct::Unit::Pd}), b.in, true), ct::Reason::None);
    const uint32_t asked = first_request_ms(b, rb);
    std::printf("[caps-ask] first PD request %u ms plain, %u ms with the ask (+%u ms)\n", unsigned(plain), unsigned(asked), unsigned(asked - plain));
    CHECK_EQ(asked >= plain, true);
    // The settle and the answer (~1 s), then the restart rules' 1.5 s window for the list that differs from START's (Baseline overlaps 0.5 s).
    CHECK_EQ(asked - plain <= 2000, true);
    // The whole run (two PD attaches; the second one's list matches the run's, so no window there).
    uint32_t total[2] = {};
    for (int read = 0; read < 2; ++read) {
        Fake f; gated_fake(f, 1, read != 0); ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
        const uint32_t t0 = f.in.now;
        CHECK_EQ(run_until(f, r, [&] { return r.state() == ct::State::Done; }, 400000), true);
        total[read] = f.in.now - t0;
    }
    std::printf("[caps-ask] Pd + PdLow run %u ms plain (6 PDOs), %u ms asked (7 PDOs, more rows)\n", unsigned(total[0]), unsigned(total[1]));
}
// The attach's 500 ms at vSafe5V count from the contract's PS_RDY through the ask: the first Request goes out kAttachTailMs behind an answer
// with the same list. A dip, a Hard Reset or another list in the ask starts them over.
static void test_the_attach_settle_counts_through_the_ask() {
    enum Case { Same, Dip, HardReset, NewList };
    for (const Case c : {Same, Dip, HardReset, NewList}) {
        Fake f; gated_fake(f, 1, true); f.step_ms = 20;
        if (c != NewList) f.gated_list = f.first_list;
        ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
        for (unsigned n = 0; n < 20000 && !f.caps_asks; n += 20) f.tick(r, 20);
        CHECK_EQ(f.caps_asks, 1);
        if (c == Dip) { f.in.vbus_mv = 4600; f.tick(r, 20); f.in.vbus_mv = 5000; }
        if (c == HardReset) ++f.in.pd.source_hard_resets;
        for (unsigned n = 0; n < 5000 && r.state() == ct::State::Attach; n += 20) f.tick(r, 20);
        CHECK_EQ(r.state(), ct::State::Baseline);
        const uint32_t t0 = f.in.now;
        for (unsigned n = 0; n < 5000 && !f.pd_requests; n += 20) f.tick(r, 20);
        const uint32_t took = f.in.now - t0;
        if (c == Same) CHECK_EQ(took >= ct::kAttachTailMs && took <= ct::kAttachTailMs + 40, true); else CHECK_EQ(took >= 250, true);
    }
}
// An ask nobody answers, or that the line never lets out, is a note (counted on the evidence); the unit runs on the first list.
static void test_cable_gated_ask_unanswered_or_refused_is_a_note() {
    for (int mode : {2, 3}) {
        Fake f; gated_fake(f, mode, true); ct::Runner r(f);
        CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd, ct::Unit::PdLow}), f.in, true), ct::Reason::None);
        f.tick(r, 300000);
        CHECK_EQ(r.state(), ct::State::Done);
        CHECK_EQ(asks_note(r), 2u);   // one per attach
        CHECK_EQ(mode == 2 ? f.caps_asks == 2 : f.caps_asks > 2, true);   // Busy is retried for a second
        CHECK_EQ(r.evidence().num_pdos, 6);
        CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
        CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
    }
}
// A source that answers the ask with a Hard Reset: the attach waits for its contract again (no NoReattach), the run goes on.
static void test_cable_gated_ask_answered_by_a_hard_reset_recovers() {
    Fake f; gated_fake(f, 4, true); ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.caps_asks, 1);
    CHECK_EQ(count_reason_all(r, ct::Reason::NoReattach), 0u);
    CHECK_EQ(only_pass_or_skip(r), true);
}
// A self-powered K2's unit boundary is a hold (Soft_Reset): the ask follows it too.
static void test_cable_gated_list_is_asked_after_a_hold() {
    Fake f; gated_fake(f, 1, true); f.in.self_powered = true; ct::Runner r(f);
    CHECK_EQ(r.start(f.caps, with_units(kPd.selected, {ct::Unit::Pd}), f.in, true), ct::Reason::None);
    f.tick(r, 300000);
    CHECK_EQ(r.state(), ct::State::Done);
    CHECK_EQ(f.holds_pd >= 1, true);
    CHECK_EQ(f.caps_asks, 1);
    CHECK_EQ(rows_at(r, 7, ct::Unit::Pd) > 0, true);
    CHECK_EQ(count_reason_all(r, ct::Reason::Withdrawn), 0u);
}
static void test_pd_plan_order_matches_grid_display_pps_before_spr_avs() {
    for (const auto level : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        Fake f;
        f.caps = level_caps();
        ct::Runner r(f);
        ct::Options o = ct::with_level({}, level);
        o.units.add(ct::Unit::Pd);
        CHECK_EQ(r.start(f.caps, o, f.in, true), ct::Reason::None);
        int stage = 0;   // 0 = Pd3Fixed, 1 = Pps, 2 = SprAvs
        unsigned fixed_n = 0, pps_n = 0, avs_n = 0;
        for (const auto& s : r.steps()) {
            if (ct::unit_of(s) != ct::Unit::Pd || s.hunt) continue;
            if (s.algorithm == A::Pd3Fixed) {
                CHECK_EQ(stage, 0);
                ++fixed_n;
            } else if (s.algorithm == A::Pps) {
                CHECK_EQ(stage <= 1, true);
                stage = 1;
                ++pps_n;
            } else if (s.algorithm == A::SprAvs) {
                CHECK_EQ(stage >= 1, true);
                stage = 2;
                ++avs_n;
            }
        }
        CHECK_EQ(fixed_n > 0 && pps_n > 0 && avs_n > 0, true);
    }
}
int main() {
    test_a_poll_between_ticks_ends_a_hold_and_fails_nothing();
    test_a_proven_pd_row_ignores_the_polls_between_ticks();
    test_a_raised_row_is_proven_between_ticks_only_on_a_flat_reading();
    test_a_sweep_point_closes_between_ticks_on_the_ticks_samples();
    test_the_early_window_counts_fresh_flat_moved_samples(); test_the_sweep_early_knob_closes_flat_points_sooner_and_no_other(); test_the_early_window_runs_from_the_ask();
    test_the_reading_in_hand_must_lie_in_the_window_band();
    test_a_held_start_and_the_identity_question_wait_for_ticks();
    test_divider_signature_is_deep_only();
    test_switching_is_a_deep_check();
    test_switching_tail_is_not_repeated_after_a_reboot();
    test_qc3_sweep_is_a_deep_check();
    test_qc3_sweep_point_takes_the_engines_quiet_as_its_settle();
    test_qc3_sweep_tops_at_the_qc2_pass();
    test_cable_check_reads_three_identities(); test_the_last_cable_read_is_the_units_attach_under_the_same_identity();
    test_cable_check_flags_and_skips();
    test_cable_check_is_not_read_again_after_a_reboot();
    test_a_resumed_old_pd_sweep_or_walk_row_skips();
    test_qc3_sweep_tops_at_the_qc2_class_b_pass();
    test_qc3_sweep_skips_without_a_qc2_level();
    test_qc3_sweep_keeps_12v_without_qc2();
    test_qc3_sweep_starts_at_the_chargers_floor();
    test_qc3_sweep_that_stops_short_reports_its_peak();
    test_qc3_sweep_that_stops_short_is_a_caution();
    test_qc3_sweep_that_cannot_reach_class_a_stays_a_fail();
    test_deep_sweeps_go_up_only(); test_qc3_asks_20v_from_its_12v_row_behind_a_qc2_class_a_row();
    test_deep_legacy_sweeps_add_one_row_each();
    test_worst_deep_plan_fits_the_table();
    test_ufcs_sweep_follows_the_highest_mode();
    test_ufcs_no_ready();
    test_pd_plan_order_matches_grid_display_pps_before_spr_avs();
    test_cable_gated_list_is_asked_at_every_pd_attach(); test_the_ask_behind_a_finished_chain(); test_the_chains_own_answered_ask_is_the_attachs(); test_the_chains_answer_keeps_the_list_known_behind_an_epr_exit(); test_the_3a_cable_read_does_not_slow_the_later_asks(); test_cable_gated_list_not_asked_without_a_read();
    test_cable_gated_list_on_the_oneplus_lists(); test_cable_gated_read_after_the_contract_is_not_asked();
    test_cable_gated_ask_costs_about_a_second_per_attach(); test_cable_gated_ask_unanswered_or_refused_is_a_note();
    test_cable_gated_ask_answered_by_a_hard_reset_recovers(); test_cable_gated_list_is_asked_after_a_hold();
    test_an_above_5v_request_waits_for_the_journal_without_blocking();
    test_reannounce_before_the_first_row_replans(); test_reannounce_during_the_first_row_follows_the_new_slots();
    test_a_genuinely_different_list_replans_per_row_but_another_revision_is_caps_changed();
    test_midrun_reannounce_dropping_one_offer_replans_per_row();
    test_midrun_reannounce_withdrawing_the_row_in_flight_ends_it_and_releases();
    test_a_withdrawn_pdo_that_comes_back_revives_its_rows();
    test_a_reannounce_that_places_no_row_is_a_resplit_not_offers_changed();
    test_fixed_pd_rows_are_requested_from_the_top_voltage_down();
    test_resplit_dropping_the_pending_top_rows_waits_then_ends_withdrawn();
    test_resplit_with_the_offer_back_inside_the_wait_runs_the_rows();
    test_resplit_with_the_offer_back_after_the_unit_closed_stays_withdrawn();
    test_resplit_with_another_spec_revision_is_still_caps_changed();
    test_a_pps_change_during_the_pd_unit_does_not_withdraw_the_pdlow_rows();
    test_a_reannounce_that_only_raises_a_current_counts_nothing();
    test_a_pps_change_keeps_the_rows_whose_target_still_fits();
    test_a_fixed_offer_whose_current_drops_keeps_its_row_at_the_lower_word();
    test_a_revived_row_actually_runs_and_passes();
    test_a_reannounce_between_rows_replans_with_the_counts_exact();
    test_a_slot_only_move_of_the_row_in_flight_requeues_it();
    test_two_lists_300ms_apart_send_one_request_after_the_second_settles();
    test_a_complete_epr_reannounce_during_row_0_restarts_the_row();
    test_a_resplit_during_20v_keeps_15_20_28_at_the_new_words_and_withdraws_pps();
    test_a_list_restored_before_the_unit_ends_runs_the_withdrawn_rows();
    test_identity_follows_the_unit_mode(); test_identity_is_back_for_the_pd_unit_after_a_legacy_one();
    test_identity_matches_every_attach_of_the_default_order(); test_self_powered_run_never_touches_the_identity();
    test_self_powered_start_plans_from_the_held_caps(); test_self_powered_start_without_caps_but_pd_seen_says_pd_gave_up();
    test_missing_caps_without_the_self_power_evidence_stay_not_advertised();
    test_self_path_policy(); test_self_powered_pd_unit_soft_resets(); test_self_powered_legacy_units_hold_silently();
    test_self_powered_unit_boundaries(); test_self_powered_skips_the_low_programmable_rows();
    test_self_powered_soft_reset_without_caps_fails_the_unit(); test_self_powered_blocked_legacy_unit_never_detaches();
    test_self_powered_cancel_in_a_legacy_hold_restores_pd();
    test_baseline_epr_entry_cut_by_a_source_hard_reset_is_retried(); test_epr_entry_waits_after_a_rejected_row();
    test_resume_keeps_the_epr_proof_of_an_unread_cable(); test_resume_replans_the_late_pd_rows(); test_the_epr_rows_come_with_the_plans_first_write(); test_a_reboot_around_the_early_epr_rows(); test_resume_replans_the_late_pd_rows_with_epr();
    test_epr_row_cut_by_a_source_hard_reset_passes_on_retry();
    test_fc_release_is_issued_once_per_row(); test_fcp_rows_after_the_first_are_retargets_in_one_session(); test_scp_unit_joins_the_fcp_session(); test_5v_row_needs_the_handshake(); test_source_drop_recovers_on_a_non_pd_source(); test_a_lost_row_ends_the_session_so_the_next_row_handshakes_again(); test_session_blip_with_vbus_up_is_not_source_lost(); test_source_gone_stops_the_run(); test_pd_row_survives_one_source_hard_reset(); test_pd_row_gives_up_after_a_second_source_hard_reset();
    test_dark_source_that_returns_is_not_a_change();
    test_a_source_lost_in_the_hold_keeps_the_rows_current();
    test_a_lost_source_retries_the_row_at_its_full_current();
    test_one_dark_sample_in_the_release_is_no_lost_source(); test_apdo_current_grow_is_not_offers_changed(); test_dark_source_that_never_returns_is_source_lost(); test_pd_row_cut_twice_by_hard_resets_fails_and_the_run_goes_on(); test_ordinary_pd_row_answered_by_a_source_hard_reset_is_retried_once(); test_ordinary_pd_row_cut_by_a_second_source_hard_reset_fails_with_the_reason(); test_pps_low_step_landing_below_the_band_fails_only_that_row();
    test_low_programmable_rows_are_planned_last(); test_latch_off_at_the_low_step_ends_done_with_a_reason(); test_latch_off_that_returns_is_not_shut_off(); test_cut_that_recovers_on_its_own_is_recorded_as_such(); test_no_request_into_an_invalid_list_after_a_recovered_cut(); test_every_reason_has_a_name(); test_every_failure_kind_has_a_capture_reason();
    test_skip_while_held_releases_before_done(); test_release_retried_until_sink_lets_go();
    test_pd_row_vbus_glitch_still_releases_the_held_contract(); test_epr_row_vbus_glitch_still_releases_the_held_contract();
    test_stop_ends_an_unsafe_run();
    test_vivo_plan_runs_the_engine();
    test_pd_bundles();
    test_source_probe_costs_at_most_a_second(); test_source_probe_only_in_a_pd_contract_and_once(); test_source_probe_skipped_without_a_contract(); test_source_probe_not_ended_in_the_tick_it_starts();
    test_the_vendor_turn_follows_the_identity_probe(); test_the_vendor_turn_ends_with_the_run(); test_variable_and_battery_pdo_run_in_range(); test_qc_svid_latches_across_hard_reset();
    test_mi_chain_row_is_planned_once_last_of_the_pd_unit(); test_preview_counts_the_chain_row_with_the_svid();
    test_preview_counts_skips_as_results_does();
    test_planned_tests_scale_with_depth(); test_planned_tests_of_the_widest_list_fit_a_byte();
    test_pps_full_current_row_with_a_5a_cable(); test_pps_full_current_row_clamps_to_an_unread_cable();
    test_pps_over_5a_apdo_with_a_5a_cable_is_a_cable_limit_skip(); test_pps_over_5a_apdo_with_an_unread_cable_is_a_cable_limit_skip();
    test_pps_over_5a_apdo_with_a_spoofed_6a_cable_asks_the_advertised_current();
    test_lenovo_identity_asks_the_offered_6750_on_the_fixed_row();
    test_lenovo_identity_never_asks_above_the_offer_or_6750();
    test_lenovo_current_needs_its_identity_on_the_line();
    test_each_lenovo_identity_asks_its_own_current();
    test_a_refused_8500_says_so();
    test_xiaomi_builtin_enables_over5_pps_and_6a_modes();
    test_physical_lenovo_cable_asks_fixed_ma();
    test_lenovo_row_follows_a_lowered_offer();
    test_lenovo_6750_refused_is_asked_once_more_at_1a();
    test_pps_full_current_row_of_a_2a_apdo(); test_pps_full_current_row_follows_the_apdos_rows();
    test_a_1a_apdo_has_one_row_at_its_top(); test_pps_full_current_row_off_when_pps_is_not_selected();
    test_pps_full_current_rows_fit_the_plan_of_a_legal_list(); test_pps_full_current_rows_never_overflow_the_plan();
    test_unread_cable_limit_follows_the_source_offers();
    test_mi_without_the_svid_reads_no_svid(); test_mi_cuktech_6a_modes_are_tested(); test_mi_mode_above_the_cable_is_a_cable_limit_skip();
    test_mi_mode_over_a_one_wire_cable_runs_at_the_offered_level(); test_a_one_wire_cable_restarts_the_pd_attach_wait();
    test_a_one_wire_cable_ends_the_cable_check_read();
    test_mi_bank_pps_3a_to_5a(); test_mi_fh22_done_no_new_modes(); test_mi_chain_waits_then_reads_how_it_ended(); test_mi_light_run_lists_the_modes();
    test_preauth_list_after_a_hunt_reset_is_not_offers_changed(); test_a_cut_short_list_that_never_grows_is_still_offers_changed();
    test_a_cut_short_list_without_a_xiaomi_chain_is_still_offers_changed();
    test_an_unsolicited_list_change_during_a_normal_row_replans_per_row();
    test_plan_and_run(); test_an_auto_hold_counts_as_released(); test_quiet_is_exactly_the_row_in_flight(); test_paint_blocked_needs_flight_and_an_engine_window(); test_refusals(); test_hold_keeps_the_baseline_until_released(); test_the_held_baseline_counts_steady_5v_only(); test_safe5_baseline();test_cancel_and_failed_release(); test_a_failed_release_opens_the_cc_as_the_last_resort(); test_release_waits_for_the_sink_verification_and_its_hard_reset();
    test_faults(); test_loop_lock_refuses_and_aborts(); test_timeouts_and_skips(); test_one_second_holds(); test_the_last_qc_release_is_short(); test_qc2_settles_within_two_percent(); test_qc2_5v_accepts_vsafe5_reading(); test_legacy_5v_accepts_vsafe5_reading(); test_qc3_rows_use_an_asymmetric_band(); test_legacy_rows_use_a_five_percent_band(); test_legacy_5v_row_uses_the_vsafe5_window(); test_scp_4v5_row_judges_the_adapter_readback(); test_qc3plus_without_response_is_a_distinct_skip(); test_unsupported_protocol_skips_its_other_rows(); test_silent_source_fails_every_handshake_row(); test_silent_first_handshake_is_no_reply(); test_a_handshake_that_answered_then_fails_stays_a_fail(); test_open_lines_give_one_cause_after_one_attempt(); test_late_open_verdict_relabels_the_earlier_no_reply_rows(); test_short_or_unknown_lines_keep_the_no_reply_rows(); test_open_lines_on_a_pd_source_give_no_hint(); test_open_lines_but_an_answering_unit_give_no_hint(); test_answered_handshake_passes_the_5v_row(); test_svooc_row_follows_the_adapter_ramp(); test_svooc_detected_is_a_pass(); test_vooc_family_shares_one_session(); test_ceiling_off_runs_no_stage(); test_ceiling_runs_from_medium_and_the_ident_is_kept(); test_vooc_units_attach_like_every_legacy_unit(); test_a_first_vooc_unit_attaches_with_the_identity_off(); test_ceiling_judged_ladder_is_the_result(); test_ceiling_refusal_is_recorded_and_the_run_goes_on(); test_ceiling_no_adapter_and_early_abort(); test_ceiling_cap_stops_a_session_that_is_never_judged(); test_ceiling_cancel_stops_the_trigger(); test_ceiling_needs_a_detected_svooc_family(); test_ceiling_waits_for_the_lines_after_the_family_release(); test_ceiling_lines_never_free_is_a_recorded_refusal(); test_ceiling_usb_a_mode_is_the_plain_on(); test_ceiling_quiet_adapter_is_stopped_at(); test_ceiling_runner_guard_names_its_cause(); test_ceiling_vbus_lost_after_the_stage_is_recovered_by_an_rd_cycle(); test_ceiling_vbus_that_never_returns_ends_the_run(); test_ceiling_adapter_ramp_is_part_of_the_stage(); test_ceiling_vbus_stuck_high_after_the_stage_is_unsafe(); test_vivo_no_response_skips_the_other_vivo_rows(); test_vivo_that_answered_then_fails_stays_a_fail(); test_pps_min_step_accepts_unloaded_floor(); test_pps_up_step_uses_the_tight_band();
    test_missing_samples_and_wrap();
    test_fixed_band_judges_a_burst_mode_ripple_on_its_mean(); test_fixed_band_still_fails_a_steady_low_or_high_level(); test_fixed_band_keeps_the_per_sample_overvoltage_guards();
    test_pps_renewal();
    test_capped_pps_top_is_recorded_and_the_chain_goes_on(); test_an_uncapped_pps_run_has_no_capped_step(); test_a_pps_stuck_at_5v_is_a_timeout_not_capped();
    test_read_revision();
    test_selection(); test_selected_skip_without_operations(); test_wire_classes_and_feature_evidence();
    test_qc_class_b_is_in_the_default_selection(); test_class_b_on_a_class_a_charger_is_a_neutral_skip(); test_class_b_pass_on_a_class_b_charger_stays_a_pass(); test_class_b_row_on_a_charger_stuck_at_12v_ends_early(); test_qc2_20v_on_a_flat_12v_ends_sooner(); test_qc3_climb_ends_on_the_first_plateau_behind_a_qc2_class_a_row(); test_qc3_back_at_5v_closes_like_a_raised_row(); test_ufcs_and_scp_back_at_5v_close_like_a_raised_row(); test_qc3_class_b_stuck_time_counts_from_the_12v_band(); test_qc3_class_b_records_the_top_of_its_climb(); test_qc3_class_b_without_a_qc3_handshake_is_not_class_a(); test_qc3_class_b_after_qc3_fell_short_of_12v_is_not_class_a(); test_qc2_class_b_miss_on_a_qc3_class_b_charger_is_a_fail(); test_qc2_class_b_after_a_failed_qc2_handshake_is_not_class_a_only(); test_class_b_keeps_the_voltage_ceiling_in_front(); test_qc_class_b_rows_are_planned_per_algorithm(); test_qc_rows_after_the_first_are_retargets_in_one_session(); test_a_failed_qc2_retarget_leaves_the_class_b_row_to_run(); test_full_legacy_ranges_and_guards(); test_scp_rows_ignore_the_cable_current(); test_scp_row_aborts_when_a_load_draws_current(); test_scp_rows_follow_the_reported_capabilities(); test_scp_high_current_rows_on_a_huawei_list(); test_qc3plus_coarse_steps_read_a_caution(); test_scp_replan_is_announced_once(); test_ufcs_levels_follow_the_reported_modes(); test_ufcs_steps_carry_their_mode(); test_epr_physical_guard_and_spoof_separation(); test_epr_rows_respect_the_36v_ceiling(); test_epr_levels_follow_the_monitor_ceiling(); test_epr_entry_before_rows(); test_epr_info_names_the_levels_without_an_epr_cable(); test_run_version_counts_the_epr_info_list(); test_epr_info_refused_or_silent_changes_nothing(); test_epr_info_levels_survive_a_refused_entry(); test_epr_info_padding_word_is_no_offer(); test_epr_info_with_no_epr_pdos_is_named_withheld(); test_epr_info_is_not_asked_when_entry_works(); test_rows_survive_the_exit_to_the_spr_list(); test_a_known_list_after_our_epr_exit_needs_no_settle(); test_the_epr_list_heard_before_the_entry_needs_no_settle(); test_overcap_abort_is_the_monitor_ceiling_plus_5_percent();
    test_spr_pps_21v_on_standard_cable();
    test_standard_cable_measured_tolerance();
    test_observed_30v_cable();
    test_avs_current_and_bad_offers(); test_pd_plan_follows_a_list_that_grows_during_the_attach(); test_reannounced_identical_caps_are_not_a_change();
    test_measured_dwell_and_plan_capacity();
    test_usb_a_sag_tail_session_is_not_source_lost(); test_usb_a_sag_tail_waits_for_vbus_to_climb(); test_usb_a_sag_tail_with_dead_or_low_vbus_is_still_lost(); test_session_change_in_baseline_without_a_sag_is_still_lost(); test_usb_a_midrow_session_opens_the_adopt_window(); test_usb_a_sag_dip_under_1v_inside_the_window_waits();
    test_cut_in_the_row_then_a_clean_retry_passes(); test_a_retried_first_scp_row_replans_like_an_unretried_one(); test_a_retried_first_scp_row_keeps_the_rows_a_wide_list_offers(); test_a_retried_first_ufcs_row_replans_like_an_unretried_one(); test_ufcs_after_a_port_restart_waits_like_a_fresh_attach(); test_a_run_that_ends_detached_presents_no_rd(); test_a_run_that_ends_attached_keeps_its_attach(); test_a_legacy_unit_ends_on_a_5v_contract_before_the_rd_off(); test_a_legacy_exit_without_a_contract_detaches_at_the_bound(); test_a_deaf_source_ends_the_legacy_exit_early(); test_a_hard_reset_in_the_legacy_exit_wait_moves_the_bound(); test_a_hard_reset_without_a_contract_in_the_legacy_exit_reads_as_a_dark_charger(); test_a_dark_legacy_exit_keeps_the_earlier_handover_outcome(); test_a_legacy_exit_on_a_non_pd_source_is_unchanged(); test_a_cancel_around_the_legacy_exit(); test_a_silent_ufcs_retry_after_a_cut_names_the_cut(); test_a_retried_first_vooc_family_row_ends_like_an_unretried_one(); test_several_cuts_in_a_row_then_a_clean_retry_passes(); test_every_retry_cut_is_a_skip_not_a_fail(); test_the_retries_are_counted_per_row(); test_a_cut_that_reads_no_response_does_not_skip_the_family(); test_a_loss_that_does_not_come_back_in_the_window_is_a_fail();
    test_a_dip_shorter_than_the_minimum_is_no_cut(); test_a_protocol_failure_after_a_clean_comeback_is_not_a_cut(); test_the_7s_cut_sequence_over_the_5v_steps_of_the_cuktech_run(); test_a_fall_in_a_raised_row_is_no_cut_casualty(); test_a_silent_vooc_family_on_a_7s_cut_port_ends_no_answer(); test_a_source_hard_reset_in_a_silent_vooc_session_is_blocked_by_pd(); test_the_10_unit_run_over_every_cut_phase_ends_as_without_cuts();
    test_a_cut_in_the_first_baseline_waits_for_the_comeback(); test_a_baseline_dip_that_does_not_come_back_still_stops();
    test_custom_unit_list_runs_in_order(); test_pd_unit_attaches_with_a_contract(); test_a_failed_unit_does_not_stop_the_run();
    test_default_unit_order_is_vendor_modes_then_pd_then_legacy(); test_default_order_runs_vendor_modes_before_pd_before_legacy(); test_pd_between_vendor_and_legacy_units(); test_pd_replan_in_the_middle_keeps_the_rows_in_order(); test_consecutive_legacy_units_share_one_attach(); test_legacy_session_that_sees_pd_traffic_is_renewed(); test_silent_ufcs_source_reports_no_response_not_pd_active(); test_legacy_waits_between_units(); test_runner_waits_for_the_accp_exit(); test_the_last_ufcs_questions_only_shift_the_release(); test_ufcs_questions_wait_for_the_last_row(); test_a_run_that_ends_asks_a_ufcs_source_nothing(); test_a_source_lost_on_the_last_questions_costs_no_row(); test_accp_exit_knob(); test_legacy_tune_knobs(); test_a_legacy_row_closes_on_its_evidence(); test_a_pd_row_closes_on_its_evidence(); test_the_way_back_to_5v_between_pd_rows(); test_the_way_back_with_the_real_sink(); test_an_early_epr_entry_that_fails_leaves_no_trace(); test_the_way_back_behind_an_epr_exit(); test_an_epr_entry_behind_the_fixed_5v_row(); test_hold_knob_goes_to_300_and_pd_rows_keep_the_capture_floor(); test_unit_time_split_adds_up_to_the_run(); test_legacy_run_timing(); test_review_estimate_follows_the_legacy_timing(); test_review_estimate_is_near_the_measured_runs(); test_own_release_watch_only_when_the_attach_goes_on(); test_a_port_without_cc_is_not_watched_after_our_release(); test_scp_rows_share_one_session(); test_scp_no_change_held_session_takes_the_next_rows(); test_cancel_while_the_scp_session_is_kept_releases_it(); test_chain_knob_default_and_other_units(); test_early_bias_runs_in_the_settle_of_an_hvdcp_unit(); test_early_bias_runs_under_the_sources_repeats(); test_ufcs_first_is_tried_inside_the_first_wait(); test_early_bias_leaves_the_dcp_check_its_window(); test_early_bias_runs_in_the_baseline_behind_ufcs(); test_early_bias_runs_behind_a_port_restart(); test_qc3_rides_the_qc2_session(); test_qc3plus_rides_the_qc3_session();
    test_legacy_attach_that_never_falls_back_is_blocked_by_pd(); test_bbk_unit_on_a_pd_source_gives_up_quick(); test_bbk_rows_follow_the_vid(); test_vooc_family_blocked_once_skips_the_rest(); test_legacy_retry_that_falls_back_runs_the_unit(); test_legacy_attach_waits_out_hard_reset_cycles();
    test_silent_attach_source_that_revives_pd_does_not_go_unsafe(); test_silent_baseline_sag_that_never_returns_is_still_unsafe(); test_silent_sink_output_off_skips_legacy_units_and_runs_pd();
    test_later_unit_output_cut_in_its_baseline_is_a_lost_unit_not_unsafe(); test_later_unit_elevated_or_stuck_baseline_still_ends_unsafe();
    test_unsafe_clears_when_vbus_is_gone_for_the_debounce();
    test_failed_release_at_low_vbus_is_a_lost_source_not_unsafe();
    test_unsafe_clears_when_vbus_stays_under_vsafe5();
    test_pd_attach_without_vbus_or_caps_is_no_reattach(); test_legacy_attach_with_rp_but_no_vbus_cycles_rd_early(); test_start_on_a_port_without_cc_detaches_quickly(); test_a_port_without_cc_waits_for_no_dark(); test_an_exit_restart_keeps_the_short_legacy_hold(); test_the_first_pd_unit_keeps_starts_attach(); test_the_kept_attach_brings_its_list_time(); test_a_plain_detach_needs_100_ms_of_dark(); test_the_attach_settle_counts_through_the_ask(); test_first_detach_on_an_always_on_port_without_pd_is_short(); test_default_run_on_a_source_without_pd_never_fails_a_pd_row(); test_usb_a_without_pd_skips_the_pd_attach(); test_release_that_leaves_vbus_up_falls_back_to_an_rd_off(); test_release_that_leaves_vbus_under_5v_falls_back_to_an_rd_off(); test_pd_plan_comes_from_the_first_attach(); test_source_gone_in_a_unit_skips_the_remaining_units();
    test_pd_attach_5v_contract_held_at_wrong_voltage_fails_wrong_voltage();
    test_pd_attach_5v_contract_then_rp_cut_before_timeout_fails_wrong_voltage();
    test_pd_attach_without_any_caps_stays_no_reattach();
    test_pd_attach_rp_drop_restarts_the_wait_once();
    test_preflight_pdo1_contract_at_wrong_voltage_refuses_wrong_voltage();
    test_a_source_lost_mid_sweep_ends_without_blocking_the_loop();
    test_a_stop_on_a_source_that_goes_dark_ends_as_cancelled();
    test_cancel_during_a_unit_restores_the_pd_policy();
    test_a_stopped_row_is_skipped_not_failed();
    test_resume_reboot_in_request(); test_resume_after_planned_reattach_is_not_counted(); test_pd_replan_rewrites_the_journal(); test_resume_in_a_vendor_unit_goes_on_in_the_default_order(); test_resume_in_the_pd_unit_runs_the_legacy_units_after_it(); test_resume_refusals_and_abandon();
    test_reboot_budget_skips_the_unit_on_the_third_loss(); test_reboot_budget_covers_the_ufcs_unit(); test_legacy_preset_plans_no_pd_rows();
    test_always_on_source_never_stalls(); test_resume_count_is_bounded(); test_resume_cancel_key();
    test_resumed_baseline_adopts_a_session_change(); test_self_powered_vbus_loss_suspends_the_run(); test_hid_powered_vbus_loss_still_stops_the_run();
    test_power_loss_at_every_event_matches_an_uninterrupted_run();
    test_a_final_stop_closes_before_it_skips();
    test_running_grid_lists_the_algorithms_in_the_order_the_plan_runs_them(); test_running_grid_follows_the_users_unit_order();
    test_running_grid_places_the_xiaomi_row_where_the_plan_runs_it(); test_running_grid_matches_the_order_the_run_worked_through();
    test_running_grid_follows_a_plan_that_is_rebuilt_during_the_run();
    test_pps_accepted_then_dropped_at_no_load_is_needs_load(); test_pps_collapse_with_current_drawn_stays_lost();
    test_fixed_row_collapse_stays_lost(); test_pps_collapse_after_ps_rdy_stays_lost();
    test_low_edge_that_regulates_at_5v_is_a_floored_fail();

 test_pps_deep_sweep_is_opt_in();
 test_sweep_live_is_idle_without_a_sweep_row();

    test_the_identity_probe_window_is_an_interlude(); test_the_svooc_ceiling_stage_is_an_interlude();
    test_claim_sweep_record_lends_the_point_buffer();

    test_walk_steady_window();
    test_walk_steady_mean(); test_a_capped_row_does_not_wait_the_full_timeout(); test_keep_alive_windows_do_not_restart_the_capped_plateau(); test_a_ledge_shorter_than_the_capped_plateau_still_passes_through_keep_alive(); test_a_long_unanswered_keep_alive_restarts_the_plateau();

    test_ps_rdy_late_is_noted_and_never_judged(); test_ps_rdy_inferred_is_noted_and_never_judged();
    test_ps_rdy_out_of_band_is_noted_and_never_judged();

 test_caution_text_names_the_step_that_was_measured();
    test_an_inline_refusal_names_what_latched_it();
    test_legacy_row_waits_through_a_source_restart(); test_legacy_restart_wait_is_bounded_and_a_load_still_refuses();
    test_legacy_units_chain_through_the_sources_reannounce_after_a_release(); test_scp_rows_are_not_pd_active_after_our_own_release();
    test_a_quiet_source_is_watched_once_per_attach(); test_pd_traffic_before_the_release_still_skips_the_unit(); test_endless_reannounce_after_a_release_is_bounded(); test_quiet_zero_reaches_the_charger_through_the_attach_announcement(); test_load_during_the_reannounce_wait_stops_the_run(); test_reannounce_then_output_restart_on_the_same_unit(); test_a_reannounce_as_long_as_the_attach_flood_is_waited_out();
    test_a_first_step_spoiled_by_the_announcement_is_asked_again_after_quiet(); test_a_silent_qc2_first_step_in_the_announcement_is_not_retried(); test_a_real_no_answer_is_not_retried(); test_a_quiet_start_is_not_retried();
    test_a_load_at_the_refusal_ends_the_run_before_the_retry(); test_the_retry_wait_is_bounded();
    test_a_cut_retry_spoiled_by_a_late_announcement_is_asked_again();
    test_scp_ack_without_voltage_ends_early_and_skips_the_raises(); test_scp_no_change_without_restart_does_not_wait(); test_scp_set_not_taken_is_a_skip_not_a_fail();
    test_scp_sweep_is_a_deep_check(); test_scp_sweep_follows_the_adapter_limits(); test_scp_sweep_range_follows_floor_cap_and_power(); test_scp_sweep_untaken_point_mid_range_is_no_floor(); test_scp_sweep_floor_above_the_5v_split();
    test_scp_sweep_over_an_output_floor_passes_with_untaken_points();
    test_scp_sweep_is_trimmed_by_a_ruled_out_raise(); test_scp_sweep_placeholder_never_sweeps_blind();
    test_level_maps_to_the_run_switches(); test_level_plans_per_level(); test_no_pd_sweep_or_step_walk_at_any_level();
 test_light_run_requests_nothing_but_5v(); test_light_lists_the_epr_levels_as_advertised();
    test_light_pd_only_run_asks_nothing(); test_light_asks_epr_caps_only_when_pdo1_is_epr_capable();
    test_epr_spoof_identity_tests_epr_and_avs(); test_epr_capable_list_never_gives_epr_rows_not_offered(); test_epr_spoof_identity_at_light_makes_no_requests();
    test_a_resumed_light_run_stays_light();
    test_the_page_names_the_run_level();
    test_pps_full_current_row_follows_a_spoofed_5a_identity(); test_pps_full_current_row_follows_a_reannounced_current();
    test_every_pd_row_asks_the_offers_maximum(); test_a_rejected_maximum_is_asked_once_more_at_1a();
    test_a_maximum_and_1a_both_rejected_fail_the_row(); test_a_reset_at_the_maximum_is_retried_at_1a();
    test_a_row_at_the_maximum_follows_a_lowered_current();
    return test_report("test_charger_test");
}
