// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check engine (k2/pdspec/engine.hpp) against a simulated source: a millisecond model of a PD source (Accept / PS_RDY timing,
// VBUS slew, PPS keep-alive and EPR keep-alive timeouts, Hard Reset and detach paths) behind the engine's Env seam, with the real
// capture analysis (analyze.hpp) over the samples the model records. Covers a clean run (score 0), the failing behaviours each check is
// for, refused levels, every stop reason, the start refusals and a cancel at every stage (always ending with the silence off, the Rd
// on, the capture released and a 5 V contract or a dark line).
#include <array>
#include <cstdint>
#include <cstdio>
#include <functional>
#include <cstdlib>
#include <string>
#include <utility>
#include <vector>

#include "k2/chargertest/spec_rows.hpp"
#include "k2/chargertest/spec_tool.hpp"
#include "k2/pd/transcap_calc.hpp"
#include "k2/pdspec/engine.hpp"
#include "tier.hpp"
#include "test_util.h"

using namespace k2;
using namespace k2::pdspec;

namespace {

pd::Pdo fixed(std::uint16_t mv, bool epr_bit = false) {
    pd::Pdo d;
    d.type = pd::PdoType::Fixed;
    d.min_mv = d.max_mv = mv;
    d.max_ma = 3000;
    d.raw = (1u << 26) | (epr_bit ? 1u << 23 : 0u) | (std::uint32_t(mv / 50) << 10) | 300;
    d.max_mw = std::uint32_t(mv) * 3u;
    return d;
}
pd::Pdo avs(std::uint16_t lo, std::uint16_t hi) {
    pd::Pdo d;
    d.type = pd::PdoType::Avs;
    d.min_mv = lo;
    d.max_mv = hi;
    d.max_ma = 3000;
    d.raw = lo == 9000 && hi <= 20000 ? 0xE004B000u | (hi > 15000 ? 300u : 0u) : 0xD0000000u;   // SPR AVS (3 A in both bands), else EPR AVS
    return d;
}
pd::Pdo pps(std::uint16_t lo, std::uint16_t hi) {
    pd::Pdo d;
    d.type = pd::PdoType::Pps;
    d.min_mv = lo;
    d.max_mv = hi;
    d.max_ma = 3000;
    d.raw = 0xC0000000u;
    return d;
}

// The model. Times in ms; the sink's microsecond stamps are t * 1000 with bit 0 set, samples sit at t * 1000 + 500.
struct Sim final : Env {
    // ---- behaviour ----
    pd::SourceCaps c{};
    std::uint32_t cap = 36000;
    bool proof = false, self = false, inl = false, cap_busy = false;
    bool inferred_rdy = false;          // the PS_RDY was inferred (a down-step): no read time for it
    int lose_accept = 0;                // every n-th Accept is not read: no marker, and the sink clears accept_at at its PS_RDY (1 = all)
    int accepts = 0;
    bool accept_lost = false;
    bool no_accept_stamp = false;       // the Accept came in behind another frame of the same service pass: no RX edge for it (hardware 2026-11-17)
    bool no_psrdy_stamp = false;        // ... and the same for the PS_RDY (33 of 340 EPR AVS moves, hardware 2026-11-19)
    int late_read_ms = 0;               // a frame with no edge stamp is read this late (the main loop stalled: UGREEN 65W, 2026-12-10)
    LoopStall stall{};                  // Env::loop_stall: the main loop's longest stage of the run
    int stall_resets = 0;
    LoopStall loop_stall() override { return stall; }
    void loop_stall_reset() override { ++stall_resets; }
    int accept_ms = 5, start_ms = 30, pps_start_ms = 5, psrdy_after_ms = 10;
    int early_psrdy_ms = -1;            // >= 0: PS_RDY this long after the Accept, wherever VBUS is
    int pps_offset_mv = 0;              // a PPS output this far off its set point
    int pps_fold_from_mv = 0;           // > 0: a request at or above this folds to pps_fold_to_mv (a fixed setpoint, like the FH22 at 20 V)
    int pps_fold_to_mv = 0;
    int pps_jump_high_mv = 0;           // a programmable move of more than pps_jump_min_mv lands this far HIGH and holds there until the next request
    int pps_jump_min_mv = 500;
    int pps_small_offset_mv = 0;        // a smaller programmable move tracks this far off its request (the UGREEN lands 5-12 mV low)
    int pps_gain_permille = 0;          // a programmable output this many permille of its request off (a gain error)
    int pps_dac_mv = 0;                 // > 0: a programmable output only lands on multiples of this (a coarse DAC behind 20 mV requests)
    int pps_ceiling_mv = 0;
    int pps_cross_mv = 0;               // > 0: a programmable move down from at or over this to under it lands pps_cross_high_mv HIGH until
    int pps_cross_high_mv = 100;        // the next request (the UGREEN's 8.0 V / 14.0 V crossing)             // > 0: a programmable output never goes over this (a plateau under the advertised top)
    int pps_up_cross_mv = 0;            // > 0: a programmable move up from under this to at or over it lands on its request, then
    int pps_up_cross_late_ms = 35;      // this long after the Accept steps pps_up_cross_high_mv HIGH until the next request (the UGREEN
    int pps_up_cross_high_mv = 100;     // at 10.03 V, APDO 5 500 mV pass: 10.49 V, then 10.59 V from ~35 ms)
    int pps_overshoot_mv = 0;           // a programmable step up overshoots its level by this much for pps_overshoot_ms
    int pps_overshoot_ms = 0;
    // A dropout (SOUTHCHIP 311C:9712 67W, 2026-12-12): a programmable move DOWN from above dip_at_mv to it or under it holds the level,
    // then dip_after_ms after the PS_RDY VBUS falls dip_rate mV per ms for dip_ms and snaps back dip_over_mv HIGH for dip_over_ms.
    int dip_at_mv = 0, dip_after_ms = 56, dip_rate = 60, dip_ms = 15, dip_over_mv = 140, dip_over_ms = 5;
    bool dip_due = false;
    std::uint32_t dip_from = 0;
    // A level that will not hold still (UGREEN 65W, 2026-12-10): a programmable request in [tog_lo_mv, tog_hi_mv] (reached from above
    // when tog_from_above) toggles between its level and tog_mv above it, tog_high_ms high in every tog_period_ms of a free-running clock
    // tog_phase_ms ahead of the run's.
    int tog_lo_mv = 0, tog_hi_mv = 0, tog_mv = 100, tog_period_ms = 0, tog_high_ms = 0, tog_phase_ms = 0;
    bool tog_from_above = true;
    const int* tog_track = nullptr;     // instead of the period: the offset of each tog_slot_ms slot of the same clock, looped
    std::size_t tog_track_n = 0;
    int tog_slot_ms = 500;
    int noise_mv = 0;                   // > 0: every reading (VBUS and the capture) off by a triangular -noise_mv..+noise_mv, from noise_seed
    int snap_ms = 1;                    // the snapshot's VBUS is the monitor's last poll sample: one new reading every snap_ms (device: ~20)
    std::uint32_t noise_seed = 0;
    int pps_status_ms = 3;              // Get_PPS_Status -> PPS_Status
    int pps_status_mode = 0;            // 0 a clean answer, 1 Not_Supported, 2 silence, 3 OMF set, 4 voltage off by 10 %
    std::uint8_t no_psrdy_pos = 0;      // Accept, then no PS_RDY: the sink Hard Resets after tPSTransition
    int no_psrdy_skip = 0;              // ... after this many Accepts at that position with their PS_RDY
    int no_psrdy_n = 1000;              // ... and for this many Accepts
    int never_dark_ms = 0;              // > 0: that Accept's output goes off this long after it (pps-off-at-no-load, or a pulled plug)
    pd::SinkResult never_result = pd::SinkResult::Timeout;   // how the sink ended it: its own timeout, or a K2 abort
    std::uint8_t wait_pos = 0;          // Wait until the sink gives up (WaitExhausted)
    std::uint8_t stuck_pos = 0;         // no answer at all, and no give-up (a stuck sink)
    bool back_old = false;              // after a reset the sink asks for the level it had before
    int rise = 100, fall = 100;         // mV per ms
    int hr_fall = 100, bleed = 50, dark_ms = 700, reattach_ms = 300;
    std::uint8_t reject_pos = 0;
    bool never_recover = false;
    int pps_timeout_ms = 13000;         // 0 = never
    int epr_ka_timeout_ms = 900;
    int ov_at = -1, load_at = -1, src_hr_at = -1;
    // The probes' sources: a level stuck high when reached from above (UGREEN 65W, 16.04 V: +90 mV); an output that lands backlash_mv
    // above a request reached from above and as far below one from below; a programmable request in [reset_lo_mv, reset_hi_mv] answered
    // by a Hard Reset of the source, reset_n times; no programmable request above entry_max_mv from a fixed contract (Reject).
    int stuck_mv = 0, stuck_off_mv = 0, backlash_mv = 0;
    // A programmable request that goes down across a cross_at level (from it or above to under it) lands cross_off_mv high until the
    // next Request (UGREEN 65W, 8.0 and 14.0 V: +100 mV, whatever PDO the K2 came from).
    std::array<int, 2> cross_at{};
    int cross_off_mv = 0;
    // ... and one that goes up across an up_at level (from under it to it or above) lands up_off_mv high until the next Request
    // (UGREEN 65W APDO 6, 10.03 and 16.03 V: about +90 mV; up-map of 2026-12-11).
    std::array<int, 2> up_at{};
    int up_off_mv = 0;
    int reset_lo_mv = 0, reset_hi_mv = 0, reset_n = 0, entry_max_mv = 0;
    // A slow second stage (UGREEN 65W near 20 V, 2026-12-11: step windows spread 31-41 mV, then 2-6 mV over a 1 s hold):
    // a programmable move to a request in [creep_lo_mv, creep_hi_mv] lands creep_mv short of it, on the side it came from, and closes
    // the gap linearly over creep_ms.
    int creep_lo_mv = 0, creep_hi_mv = 0, creep_mv = 0, creep_ms = 0;
    std::int32_t creep_off = 0;
    // The same run's AVS (A25, 500 mV and 1 V passes): requests in a band read off mV high ({lo, hi, off}, AVS only); and a second
    // toggle band (tog2: the period and size of tog_*), here 14.0 V on PPS and AVS alike. quirks_pps: stuck / cross_at / up_at act on
    // PPS requests only.
    std::array<std::array<int, 3>, 2> avs_band{};
    int tog2_lo_mv = 0, tog2_hi_mv = 0;
    bool quirks_pps = false;
    bool reset_entry = false;   // the reset_n resets answer a programmable request from a fixed contract (an entry), not the band
    std::uint32_t reset_at = 0;
    // Pattern latch-off-low-pps (Lenovo C135): an accepted programmable request at or under cut_mv kills the output, cut_after_ms after
    // the Accept (0: with no PS_RDY), with no Hard Reset and the Accept's contract gone; back cut_dark_ms later, cut_n times. cut_pos: the
    // same for that fixed position. cut_hr: the source's own Hard Reset on its way back.
    int cut_mv = 0, cut_n = 100, cut_after_ms = 0, cut_dark_ms = 3000;
    std::uint8_t cut_pos = 0;
    bool cut_hr = false;
    std::uint32_t cut_at = 0, cut_hr_at = 0;
    int cuts = 0;
    void cut() {
        ++cuts;
        const int dark = dark_ms;
        start_reset();
        dark_ms = cut_dark_ms;
        dark_after = dark;
        if (cut_hr) cut_hr_at = t + 500;
    }
    int dark_after = 0;
    // ---- state ----
    std::uint32_t t = 0;
    Snapshot s{};
    std::int32_t v = 5000, vt = 5000;
    bool tog_on = false;
    const Engine* eng = nullptr;        // set: the toggle edges a probe saw are not counted (the passes' view)
    std::int32_t tog_last = 0;          // the toggle's offset at the last ms on a toggling level, and its edges seen there
    int tog_edges = 0;
    int rate = 100;
    std::uint32_t ramp_at = 0;
    std::uint32_t up_late_at = 0;       // pps_up_cross_mv: when the late step comes (0: none due)
    enum class Ev { None, Accept, Reject, Wait, PsRdy, Never, Stuck } ev = Ev::None;
    std::uint32_t ev_at = 0;
    pd::Choice want{};
    bool reached = true;
    std::uint32_t reached_at = 0;
    std::uint32_t last_req = 0, last_ka = 0;
    Silence sil = Silence::Off;
    bool rd_is_off = false, want_release = false, releasing = false;
    std::uint8_t old_pos = 0;
    enum class Rs { None, Falling, Dark, Rising, Caps, Gone } rs = Rs::None;
    std::uint32_t rs_t = 0, rs_until = 0;
    bool cap_on = false;
    std::uint32_t cap_end = 0, last_end = 0;   // the capture's end, and the last one's (a new one opens before its Request goes out)
    std::array<transcap::Sample, 64> ring{};
    std::size_t ring_n = 0;
    std::vector<transcap::Sample> cs;
    std::vector<transcap::Marker> cm;
    // ---- what the engine did ----
    int releases = 0, captures = 0, requests = 0, notes = 0, pps_asks = 0, pps_asks_in_ka = 0;
    std::uint32_t pps_status_at = 0, pps_ask_t = 0, over_until = 0;
    std::int32_t over_v = 0;
    std::int32_t max_req_mv = 0;
    bool finished = false;
    Stop stop = Stop::None;
    alignas(4) std::array<std::uint8_t, kPoolBytes> pool_{};
    std::span<std::uint8_t> record_pool() override { return pool_; }
    alignas(8) std::array<std::uint8_t, kProbeBytes> probes_{};
    bool no_probes = false;              // the lent probe buffer is held elsewhere
    std::span<std::uint8_t> probe_pool() override { return no_probes ? std::span<std::uint8_t>{} : std::span<std::uint8_t>(probes_); }
    std::vector<std::pair<Check, Meas>> apdo;   // Env::on_apdo: the programmable moves' measurements, as reported
    void on_apdo(Check c, const Meas& x) override { apdo.push_back({c, x}); }
    struct Hold { std::uint8_t pos; std::uint16_t mv; std::int32_t spread; std::uint32_t ms; };
    std::vector<Hold> holds;                    // Env::on_hold: the levels the engine watched longer
    void on_hold(std::uint8_t pos, std::uint16_t mv, std::int32_t spread, std::uint32_t ms) override { holds.push_back({pos, mv, spread, ms}); }
    struct Shape { std::uint8_t pos, cls; std::int32_t res_mv; std::uint16_t flat; std::int32_t jump_mv, gain_e4, offset_mv; };
    std::vector<Shape> shapes;                  // Env::on_shape: each pass's shape (classes 0-2)
    void on_shape(std::uint8_t pos, std::uint8_t cls, std::int32_t res, std::uint16_t flat, std::int32_t jump, std::int32_t gain, std::int32_t off) override {
        shapes.push_back({pos, cls, res, flat, jump, gain, off});
    }
    std::vector<Toggle> toggles;                // Env::on_toggle
    void on_toggle(const Toggle& x) override { toggles.push_back(x); }
    int unheld = 0;                             // Env::on_unheld: levels in doubt the holds did not reach
    void on_unheld(std::uint8_t, std::uint16_t n) override { unheld += n; }
    int hits = 0, hits_dropped = 0, ud_hits = 0;   // Env::on_hit: every toggle level and every up/down level over the limit
    void on_hit(bool updown, std::uint8_t, std::int32_t, std::int32_t, bool kept) override {
        ++(updown ? ud_hits : hits);
        if (!kept && !updown) ++hits_dropped;
    }
    struct Resume { std::uint8_t pos; std::uint16_t mv; std::uint8_t n; };
    std::vector<Resume> resumes;                // Env::on_resume
    void on_resume(std::uint8_t pos, std::uint16_t mv, std::uint8_t n) override { resumes.push_back({pos, mv, n}); }

    Sim() {
        s.attached = true;
        s.state = pd::SinkState::Ready;
        s.result = pd::SinkResult::Ok;
        s.pos = 1;
        s.mv = 5000;
        s.vbus_mv = 5000;
    }
    void list(std::initializer_list<pd::Pdo> l) {
        c = {};
        c.valid = true;
        for (const auto& d : l) c.pdos[c.num_pdos++] = d;
    }
    std::int32_t level(const pd::Choice& ch) const {
        const pd::Pdo& d = c.pdos[ch.pos - 1];
        return d.type == pd::PdoType::Fixed ? d.max_mv : ch.mv;
    }
    bool is_pps() const { return s.pos && c.pdos[s.pos - 1].type != pd::PdoType::Fixed; }
    void mark(transcap::Mark m, std::uint32_t late = 0) { if (cap_on) cm.push_back({(t + late) * 1000 + 1, std::uint8_t(m), 0, 0}); }
    // A message the sink sent, marked as the driver marks it (transcap.cpp on_pd_event): classify_pd on its header and first object.
    void mark_tx(std::uint16_t header, std::uint32_t obj0) {
        const transcap::PdMark m = transcap::classify_pd(false, header, obj0);
        if (cap_on && m.code != transcap::Mark::None) cm.push_back({t * 1000 + 1, std::uint8_t(m.code), m.step, m.arg});
    }
    transcap::View view() const { return {cs, cm}; }

    int noise(std::uint32_t at) const {
        if (!noise_mv) return 0;
        std::uint32_t h = (at ^ noise_seed) * 2654435761u;
        h ^= h >> 15; h *= 2246822519u; h ^= h >> 13;
        return int((h & 0xFFFF) % std::uint32_t(noise_mv + 1)) - int((h >> 16) % std::uint32_t(noise_mv + 1));
    }
    void start_reset() {
        tog_on = false;
        creep_off = 0;
        if (s.pos) old_pos = s.pos;
        s.attached = false;
        s.state = pd::SinkState::Idle;
        s.pos = 0;
        s.mv = 0;
        s.epr_mode = false;
        epr_entering = false;
        el = nullptr;                                   // a Hard Reset drops the EPR list (pd_engine reset_source)
        ev = Ev::None;
        vt = 0;
        ramp_at = t + 25;
        rate = hr_fall;
        reached = false;
        rs = Rs::Falling;
        rs_t = t;
    }
    void contract5() {
        s.state = pd::SinkState::Ready;
        s.result = pd::SinkResult::Ok;
        s.pos = 1;
        s.mv = 5000;
        s.accept_at = t;
        last_req = t;
    }

    void tick(std::uint32_t now) {
        t = now;
        if (int(t) == ov_at) { v = vt = 30000; }
        if (int(t) == load_at) s.ibus_ma = 500;
        if (int(t) == src_hr_at && s.attached) { ++s.source_hard_resets; start_reset(); }
        if (reset_at && t >= reset_at && s.attached) { reset_at = 0; ++s.source_hard_resets; start_reset(); }
        if (cut_at && t >= cut_at && s.attached) { cut_at = 0; cut(); }
        if (cut_hr_at && t >= cut_hr_at) { cut_hr_at = 0; ++s.source_hard_resets; }
        // The answers to a Request.
        if (ev == Ev::Wait && t >= ev_at) {
            s.waits_rx = std::uint16_t(s.waits_rx + 3);
            s.state = pd::SinkState::Ready;
            s.result = pd::SinkResult::WaitExhausted;
            ev = Ev::None;
        } else if (ev == Ev::Accept && t >= ev_at) {
            const std::uint32_t late = no_accept_stamp ? std::uint32_t(late_read_ms) : 0;   // read late: the ms stamp and marker too
            accept_lost = lose_accept && ++accepts % lose_accept == 0;
            s.accept_us = 0;
            if (!accept_lost) {
                s.accept_at = t + late;
                s.accept_us = no_accept_stamp ? 0 : (t * 1000) | 1;
                mark(transcap::Mark::Accept, late);
                s.state = pd::SinkState::Transition;
            }
            const bool p = c.pdos[want.pos - 1].type != pd::PdoType::Fixed;
            vt = level(want) + (p ? pps_offset_mv : 0);
            if (p && pps_dac_mv) vt = level(want) / pps_dac_mv * pps_dac_mv + pps_offset_mv;
            if (p) vt += level(want) * pps_gain_permille / 1000;
            if (p && pps_ceiling_mv && vt > pps_ceiling_mv) vt = pps_ceiling_mv;
            if (p && pps_fold_from_mv && level(want) >= pps_fold_from_mv) vt = pps_fold_to_mv;
            if (p) vt += std::abs(level(want) - int(s.mv)) > pps_jump_min_mv ? pps_jump_high_mv : pps_small_offset_mv;
            if (p && pps_cross_mv && int(s.mv) >= pps_cross_mv && level(want) < pps_cross_mv) vt += pps_cross_high_mv;
            up_late_at = p && pps_up_cross_mv && int(s.mv) < pps_up_cross_mv && level(want) >= pps_up_cross_mv ? t + std::uint32_t(pps_up_cross_late_ms) : 0;
            const bool avs_req = c.pdos[want.pos - 1].type == pd::PdoType::Avs;
            const bool q = p && !(quirks_pps && avs_req);
            if (q && stuck_mv && level(want) == stuck_mv && level(want) < int(s.mv)) vt += stuck_off_mv;
            if (p && backlash_mv && level(want) != int(s.mv)) vt += level(want) < int(s.mv) ? backlash_mv : -backlash_mv;
            for (const int b : cross_at)
                if (q && cross_off_mv && b && int(s.mv) >= b && level(want) < b) vt += cross_off_mv;
            for (const int b : up_at)
                if (q && up_off_mv && b && int(s.mv) < b && level(want) >= b) vt += up_off_mv;
            for (const auto& b : avs_band)
                if (avs_req && b[2] && level(want) >= b[0] && level(want) <= b[1]) vt += b[2];
            const bool in_tog = (level(want) >= tog_lo_mv && level(want) <= tog_hi_mv) || (tog2_hi_mv && level(want) >= tog2_lo_mv && level(want) <= tog2_hi_mv);
            tog_on = p && tog_period_ms > 0 && in_tog && (!tog_from_above || level(want) < int(s.mv));
            creep_off = p && creep_ms > 0 && level(want) >= creep_lo_mv && level(want) <= creep_hi_mv && level(want) != int(s.mv)
                            ? (level(want) > int(s.mv) ? -creep_mv : creep_mv) : 0;
            ramp_at = t + std::uint32_t(p ? pps_start_ms : start_ms);
            rate = vt >= v ? rise : fall;
            if (p && pps_overshoot_mv && vt > v) over_v = vt + pps_overshoot_mv;
            dip_due = p && dip_at_mv && int(s.mv) > dip_at_mv && level(want) <= dip_at_mv;
            dip_from = 0;
            reached = vt == v;
            reached_at = t;
            bool never = want.pos == no_psrdy_pos;
            if (never && no_psrdy_skip > 0) { --no_psrdy_skip; never = false; }
            if (never && no_psrdy_n-- <= 0) never = false;
            ev = never ? Ev::Never : Ev::PsRdy;
            ev_at = t;
            if (cuts < cut_n && ((cut_mv && p && level(want) <= cut_mv) || (cut_pos && want.pos == cut_pos))) {
                if (cut_after_ms) cut_at = t + std::uint32_t(cut_after_ms);
                else cut();
            }
        } else if (ev == Ev::Never && never_dark_ms && vt && t >= ev_at + std::uint32_t(never_dark_ms)) {
            vt = 0; ramp_at = t; rate = fall; reached = false;
        } else if (ev == Ev::Never && t >= ev_at + 550) {   // the sink's tPSTransition ran out: its own Hard Reset
            s.result = never_result;
            if (self) {   // a K2 on the charger's VBUS puts none on the wire: the attempt ends, the output stays
                s.state = pd::SinkState::Failed;
                ev = Ev::None;
            } else {
                ++s.hard_resets;
                start_reset();
            }
        } else if (ev == Ev::Reject && t >= ev_at) {
            ++s.rejects_rx;
            s.state = pd::SinkState::Ready;
            s.result = pd::SinkResult::Rejected;
            mark(transcap::Mark::Reject);
            ev = Ev::None;
        } else if (ev == Ev::PsRdy &&
                   ((early_psrdy_ms >= 0 && t >= ev_at + std::uint32_t(early_psrdy_ms)) ||
                    (early_psrdy_ms < 0 && reached && t >= reached_at + std::uint32_t(psrdy_after_ms)))) {
            const std::uint32_t late = no_psrdy_stamp ? std::uint32_t(late_read_ms) : 0;
            if (accept_lost) s.accept_at = 0;
            s.ps_rdy_at = inferred_rdy ? 0 : t + late;
            s.ps_rdy_us = inferred_rdy || no_psrdy_stamp ? 0 : (t * 1000) | 1;
            mark(transcap::Mark::PsRdy, late);
            s.state = pd::SinkState::Ready;
            s.result = pd::SinkResult::Ok;
            s.pos = want.pos;
            s.mv = std::uint16_t(level(want));
            if (want.pos >= 8) s.epr_mode = true;           // EPR stays on until a release, a reset or a detach
            epr_entering = false;
            if (releasing) { s.epr_mode = false; releasing = false; }
            last_req = last_ka = t;
            if (s.epr_mode) s.epr_ka_at = t;
            if (dip_due) { dip_due = false; dip_from = t + std::uint32_t(dip_after_ms); }
            ev = Ev::None;
        }
        epr_tick();
        live_swap();
        // VBUS (an overshoot sits on top of the level for its while once the ramp is there).
        if (over_until && t >= over_until) { over_until = 0; v = vt; }
        if (dip_from && t >= dip_from) {
            if (t < dip_from + std::uint32_t(dip_ms)) {
                v = vt - std::int32_t(t - dip_from + 1) * dip_rate;
            } else {
                dip_from = 0; v = vt + dip_over_mv; over_until = t + std::uint32_t(dip_over_ms);
            }
        }
        if (up_late_at && t >= up_late_at) { up_late_at = 0; vt += pps_up_cross_high_mv; ramp_at = t; rate = rise; }
        if (t >= ramp_at && v != vt && !over_until) {
            v = v < vt ? (vt - v > rate ? v + rate : vt) : (v - vt > rate ? v - rate : vt);
            if (v == vt) {
                reached = true;
                reached_at = t;
                if (over_v) { v = over_v; over_v = 0; over_until = t + std::uint32_t(pps_overshoot_ms); }
            }
        }
        if (caps_answer_at && t >= caps_answer_at) {   // the answer to a Get_Source_Cap: the cable-gated list
            caps_answer_at = 0;
            c.num_pdos = 0;
            for (const pd::Pdo& p : gated) c.pdos[c.num_pdos++] = p;
            ++s.caps_rx;
            s.state = pd::SinkState::Requesting;   // the sink asks the same 5 V again on the new list
            caps_ready_at = t + 130;
        }
        if (caps_ready_at && t >= caps_ready_at) { caps_ready_at = 0; s.state = pd::SinkState::Ready; s.pos = 1; s.mv = 5000; }
        // Get_PPS_Status.
        if (s.pps_ask == pd::PpsAsk::Pending && pps_status_mode == 2 && t >= pps_ask_t + 200) { s.pps_ask = pd::PpsAsk::Timeout; ++s.pps_seq; }
        if (s.pps_ask == pd::PpsAsk::Pending && pps_status_mode != 2 && t >= pps_status_at) {
            s.pps_rx_us = (t * 1000) | 1;
            ++s.pps_seq;
            if (pps_status_mode == 1) {
                s.pps_ask = pd::PpsAsk::NotSupported;
            } else {
                s.pps_ask = pd::PpsAsk::Got;
                s.pps_mv_raw = std::uint16_t((pps_status_mode == 4 ? v * 11 / 10 : v) / 20);
                s.pps_ma_raw = 0;
                s.pps_flags = std::uint8_t(1 << 1 | (pps_status_mode == 3 ? 8 : 0));
            }
        }
        // Keep-alives (the sink's) and the source's timers.
        if (s.attached && s.state == pd::SinkState::Ready) {
            if (is_pps() && sil != Silence::Pps && t - last_req >= 5000) { last_req = t; s.accept_at = t; }
            if (s.epr_mode && sil != Silence::Epr && t - last_ka >= 400) { last_ka = t; s.epr_ka_at = t; }
            if (is_pps() && pps_timeout_ms > 0 && t - last_req >= std::uint32_t(pps_timeout_ms)) {
                ++s.source_hard_resets;
                start_reset();
            } else if (s.epr_mode && t - last_ka >= std::uint32_t(epr_ka_timeout_ms)) {
                ++s.source_hard_resets;
                start_reset();
            }
        }
        // The reset / detach path.
        switch (rs) {
            case Rs::Falling:
                if (v == 0) { rs = never_recover ? Rs::Gone : Rs::Dark; rs_t = t; rs_until = t + std::uint32_t(dark_ms); }
                break;
            case Rs::Dark:
                if (t >= rs_until && !rd_is_off) {
                    vt = 5000; ramp_at = t; rate = 100; rs = Rs::Rising; rs_t = t;
                    if (dark_after) { dark_ms = dark_after; dark_after = 0; }
                }
                break;
            case Rs::Rising:
                if (t - rs_t >= 150) { ++s.caps_rx; s.attached = true; rs = Rs::Caps; rs_t = t; }
                break;
            case Rs::Caps:
                if (t - rs_t >= 20) {
                    contract5();
                    if (back_old && old_pos > 1 && c.pdos[old_pos - 1].type == pd::PdoType::Fixed) {
                        s.pos = old_pos;
                        s.mv = c.pdos[old_pos - 1].max_mv;
                        vt = s.mv;
                        ramp_at = t;
                        rate = rise;
                    }
                    rs = Rs::None;
                }
                break;
            case Rs::None:
            case Rs::Gone: break;
        }
        if (want_release && s.attached && s.state == pd::SinkState::Ready && ev == Ev::None) {
            want_release = false;
            if (s.pos != 1) { pd::Choice ch; ch.pos = 1; if (request(ch) == pd::Err::Ok) releasing = true; }
            else s.epr_mode = false;
        }
        std::int32_t out = v;
        if (creep_off && v == vt && t - reached_at < std::uint32_t(creep_ms))
            out += creep_off * (creep_ms - std::int32_t(t - reached_at)) / creep_ms;
        if (tog_on && v == vt) {
            const std::uint32_t at = t + std::uint32_t(tog_phase_ms);
            std::int32_t off = 0;
            if (tog_track) off = tog_track[(at / std::uint32_t(tog_slot_ms)) % tog_track_n];
            else if (at % std::uint32_t(tog_period_ms) < std::uint32_t(tog_high_ms)) off = tog_mv;
            // The level was held, then moved: it toggled. An edge in the step window's last 4 samples or in the few ms between the window's
            // end and the next Request is outside what the K2 can see (a 4-sample mean), so it is not counted.
            const bool blind = (cap_on && t * 1000 + 4000 > cap_end) || (last_end && t * 1000 < last_end + 10000);
            if (std::abs(off - tog_last) >= 50 && reached_at + 30 < t && !blind && !(eng && eng->probing())) {   // the passes' view only
                ++tog_edges;
                if (std::getenv("K2_EDGES")) std::printf("    edge %d -> %d at %u ms, level %d reached %u, accept %u, capture %d to %u, requests %d\n", int(tog_last), int(off), unsigned(t), int(vt), unsigned(reached_at), unsigned(s.accept_at), int(cap_on), unsigned(cap_end / 1000), requests);
            }
            tog_last = off;
            out += off;
        } else {
            tog_last = 0;
        }
        if (out > 0) out += noise(t);
        if (snap_ms <= 1 || t % std::uint32_t(snap_ms) == 0) s.vbus_mv = out;
        s.now_us = t * 1000;
        const transcap::Sample smp{t * 1000 + 500, std::uint16_t(std::max<std::int32_t>(out, 0)), 0, 0};
        ring[ring_n++ % ring.size()] = smp;
        if (cap_on && t * 1000 <= cap_end) cs.push_back(smp);
    }

    // ---- Env ----
    Snapshot snapshot() override {
        Snapshot r = s;
        r.self_powered = self;
        r.inline_link = inl;
        return r;
    }
    // The hardware's split (Baseus 140W, 2026-12-12): outside EPR mode the live list is the SPR one (split_epr) and the EPR objects are
    // only in the EPR list; a request at 8 and up enters EPR mode, where the live list is the EPR one. Each swap is a list heard.
    bool spr_live = false, epr_entering = false, live_epr = false;
    pd::SourceCaps spr{}, epr_full{};
    void split_epr() {
        epr_full = c;
        spr = {};
        spr.valid = true;
        for (std::size_t i = 0; i < 7 && i < c.num_pdos; ++i) if (c.pdos[i].raw || c.pdos[i].max_mv) spr.num_pdos = std::uint8_t(i + 1);
        for (std::size_t i = 0; i < spr.num_pdos; ++i) spr.pdos[i] = c.pdos[i];
        spr_live = true;
        el_answer = &epr_full;
    }
    void live_swap() {
        const bool e = spr_live && (s.epr_mode || epr_entering);
        if (e != live_epr) { live_epr = e; ++s.caps_rx; }
    }
    const pd::SourceCaps& caps() override { return spr_live && !live_epr ? spr : c; }
    std::uint32_t cap_mv() override { return cap; }
    bool epr_proof() override { return proof; }
    std::uint8_t epr_avs(pd::Pdo& out) override {   // the Deep run's EPR AVS APDO: the one in the list
        for (std::size_t i = 7; i < c.num_pdos; ++i)
            if (c.pdos[i].type == pd::PdoType::Avs) { out = c.pdos[i]; return std::uint8_t(i + 1); }
        return 0;
    }
    pd::Err request(const pd::Choice& ch) override {
        if (inl) return pd::Err::Inline;
        if (!s.attached || s.state != pd::SinkState::Ready || ev != Ev::None) return pd::Err::Busy;
        if (ch.pos == 0 && epr_entry != EprEntry::None) {   // the EPR entry alone (Choice 0): the source's answer 20 ms later
            ++epr_asks;
            s.state = pd::SinkState::EprEntering;
            epr_at = t + 20;
            return pd::Err::Ok;
        }
        if (ch.pos == 0 || ch.pos > c.num_pdos) return pd::Err::BadPos;
        if (std::uint32_t(level(ch)) > cap) return pd::Err::OverCap;
        ++requests;
        if (level(ch) > max_req_mv) max_req_mv = level(ch);
        if (limits && level(ch) > lim_req_mv) lim_req_mv = level(ch);
        s.state = pd::SinkState::Requesting;
        s.req_us = (t * 1000) | 1;
        s.accept_us = s.ps_rdy_us = 0;
        mark_tx(ch.pos >= 8 || s.epr_mode ? 0x2089 : 0x1082, std::uint32_t(ch.pos) << 28);   // EPR_Request (RDO + PDO) / Request
        want = ch;
        if (ch.pos >= 8) epr_entering = true;
        const bool prog_to = c.pdos[ch.pos - 1].type != pd::PdoType::Fixed;
        const bool from_fixed = s.pos && c.pdos[s.pos - 1].type == pd::PdoType::Fixed;
        if (prog_to && reset_n > 0 && (reset_entry ? from_fixed : level(ch) >= reset_lo_mv && level(ch) <= reset_hi_mv)) { --reset_n; reset_at = t + 20; }
        if (prog_to && entry_max_mv && level(ch) > entry_max_mv && s.pos && c.pdos[s.pos - 1].type == pd::PdoType::Fixed) ev = Ev::Reject;
        else if (ch.pos == reject_pos) ev = Ev::Reject;
        else if (ch.pos == wait_pos) ev = Ev::Wait;
        else if (ch.pos == stuck_pos) ev = Ev::Stuck;      // never answered, never given up
        else ev = Ev::Accept;
        ev_at = t + std::uint32_t(ev == Ev::Wait ? 300 : accept_ms);
        return pd::Err::Ok;
    }
    // The cable limit's re-attach: limit_list = what the source offers over the K2's 3 A identity (empty = no identity can be shown).
    enum class EprEntry { None, Refuse, Silent, HardReset, Grant, GrantStuck } epr_entry = EprEntry::None;
    std::vector<pd::Pdo> limit_list;
    bool limit_silent = false;   // the source never asks the identity
    int limits = 0, epr_asks = 0;
    std::int32_t lim_req_mv = 0;   // the highest level asked for from then on
    std::uint32_t epr_at = 0;
    bool limit_present() override {
        ++limits;
        CHECK_COND(rd_is_off);
        if (limit_list.empty()) return false;
        c.num_pdos = 0;
        for (const pd::Pdo& p : limit_list) c.pdos[c.num_pdos++] = p;
        return true;
    }
    bool limit_asked() override { return !limit_silent; }
    void epr_tick() {
        if (!epr_at || t < epr_at) return;
        epr_at = 0;
        if (s.state == pd::SinkState::EprWaitCaps) {   // the EPR list: the sink answers the pending release with 5 V and exits
            if (epr_entry == EprEntry::Grant && want_release) s.epr_mode = false;
            want_release = false;
            s.state = pd::SinkState::Ready;
            last_ka = t;
            return;
        }
        s.epr_fail = epr_entry == EprEntry::Refuse ? 1 : 0;
        if (epr_entry == EprEntry::HardReset) { ++s.source_hard_resets; start_reset(); return; }
        if (epr_entry == EprEntry::Grant || epr_entry == EprEntry::GrantStuck) { s.epr_mode = true; s.state = pd::SinkState::EprWaitCaps; epr_at = t + 60; return; }
        s.state = pd::SinkState::Idle;
        s.result = epr_entry == EprEntry::Refuse ? pd::SinkResult::EprFailed : pd::SinkResult::Timeout;
    }
    void release() override {
        ++releases;
        want_release = true;
    }
    bool hard_reset() override {
        if (!s.attached) return false;
        ++s.hard_resets;
        start_reset();
        return true;
    }
    void rd_off(bool off) override {
        rd_is_off = off;
        if (off) {
            s.attached = false;
            s.state = pd::SinkState::Idle;
            s.pos = 0;
            s.mv = 0;
            s.epr_mode = false;
            ev = Ev::None;
            vt = 0;
            ramp_at = t + 20;
            rate = bleed;
            reached = false;
            rs = Rs::Gone;
        } else if (!never_recover) {
            rs = Rs::Dark;
            rs_until = t + std::uint32_t(reattach_ms);
        }
    }
    void keepalive_silence(Silence k) override { sil = k; }
    // The source's Revision: rmdo (valid = heard), what a Get_Revision brings (rev_answer.valid = it answers), Busy refusals first.
    pd::Revision rmdo{}, rev_answer{};
    int rev_asks = 0, rev_busy = 0, rev_ask_reqs = -1;
    pd::Revision source_revision() override { return rmdo; }
    bool skedb = false;   // the live caps came after the K2's Sink_Capabilities_Extended
    bool caps_after_skedb() override { return skedb; }
    bool cable5 = false;                // a 5 A e-marker (or an armed spoof) was seen; false = none read or a 3 A one
    std::uint8_t pdp_w = 0, epr_pdp_w = 0;   // Source_Capabilities_Extended's SPR / EPR PDP (0 = not read)
    bool cable_5a() override { return cable5; }
    Cable cb{};                         // the cable the PD Spec presented (id 0 = no choice)
    Cable cable() override { return cb; }
    const pd::SourceCaps* el = nullptr;   // the EPR list heard whole (the informational EPR_Get_Source_Cap answer)
    const pd::SourceCaps* epr_list() override { return el; }
    const pd::SourceCaps* el_answer = nullptr;   // what an EPR_Get_Source_Cap brings (null = no answer)
    pd::Err ask_epr_list() override { if (!el_answer) return pd::Err::BadChoice; el = el_answer; return pd::Err::Ok; }
    std::uint8_t ext_pdp_w(bool epr) override { return epr ? epr_pdp_w : pdp_w; }
    pd::Err ask_revision() override {
        if (rev_busy > 0) { --rev_busy; return pd::Err::Busy; }
        ++rev_asks;
        rev_ask_reqs = requests;
        rmdo = rev_answer;
        return pd::Err::Ok;
    }
    // Source_Capabilities_Extended: sce_can = Get_Source_Cap_Extended can be asked (off = the Env's default refusal), Busy refusals first,
    // the first sce_lose asks get no answer, then the PDP sce_answer_w is heard at once; sce_ask_rev = the revision asks made before the last one.
    bool sce_can = false;
    bool sce_refuse = false;   // the source answers Not_Supported (counted in the snapshot): the ask is final
    pd::Err refuse = pd::Err::BadChoice;   // what a Sim that cannot ask answers (the Env default: nothing to ask)
    int sce_asks = 0, sce_busy = 0, sce_lose = 0, sce_ask_rev = -1, sce_ask_reqs = -1;
    std::uint8_t sce_answer_w = 0;
    pd::Err ask_sce() override {
        if (!sce_can) return refuse;
        if (sce_busy > 0) { --sce_busy; return pd::Err::Busy; }
        ++sce_asks;
        sce_ask_rev = rev_asks;
        sce_ask_reqs = requests;
        if (sce_refuse) ++s.sce_refusals;
        else if (sce_asks > sce_lose) pdp_w = sce_answer_w;
        return pd::Err::Ok;
    }
    // Get_Source_Cap: caps_can = the run presented a cable the source read (off = the Env default, BadChoice); the answer (gated, the
    // cable-gated list) comes caps_answer_ms later as a new Source_Capabilities; caps_lose = asks with no answer.
    bool caps_can = false;
    std::vector<pd::Pdo> gated;
    int caps_asks = 0, caps_lose = 0, caps_answer_ms = 5;
    std::uint32_t caps_answer_at = 0;
    std::uint32_t caps_ready_at = 0;   // the sink's Request on the answer: Ready again (PS_RDY) ~130 ms later
    bool caps_gated() override { return caps_can; }
    pd::Err ask_caps() override {
        if (!caps_can) return pd::Err::BadChoice;
        if (s.state != pd::SinkState::Ready || ev != Ev::None) return pd::Err::Busy;
        if (++caps_asks > caps_lose) caps_answer_at = t + std::uint32_t(caps_answer_ms);
        return pd::Err::Ok;
    }
    pd::Err ask_pps_status() override {
        if (!s.attached || s.state != pd::SinkState::Ready || ev != Ev::None || s.pps_ask == pd::PpsAsk::Pending) return pd::Err::Busy;
        ++pps_asks;
        if (sil == Silence::Pps) ++pps_asks_in_ka;
        s.pps_ask = pd::PpsAsk::Pending;
        s.pps_ask_us = (t * 1000) | 1;
        s.pps_rx_us = 0;
        pps_ask_t = t;
        pps_status_at = t + std::uint32_t(pps_status_ms);
        return pd::Err::Ok;
    }
    bool capture_start(std::uint32_t post_us) override {
        if (cap_busy || cap_on) return false;
        ++captures;
        cap_on = true;
        cs.clear();
        cm.clear();
        const std::size_t n = ring_n < ring.size() ? ring_n : ring.size();
        for (std::size_t i = ring_n - n; i < ring_n; ++i) cs.push_back(ring[i % ring.size()]);
        cap_end = t * 1000 + post_us;
        return true;
    }
    bool capture_frozen() override { return cap_on && t * 1000 >= cap_end; }
    Edges capture_edges(std::uint32_t from_us) override { return find_edges(view(), from_us); }
    TransitionOut capture_transition(const TransitionIn& in) override { return analyze_transition(view(), in); }
    StepOut capture_step(const StepIn& in) override { return analyze_step(view(), in); }
    void capture_stop() override {
        if (cap_on) last_end = std::min(cap_end, t * 1000);
        cap_on = false;
    }
    void on_note(const char*) override { ++notes; }
    std::vector<std::pair<CapsEv, pd::CapsFault>> cev;   // Env::on_caps: the list refused at START
    std::vector<std::pair<int, int>> settles;            // Env::on_settle: (lists heard, ms to the last change) of every window
    void on_settle(std::uint8_t n, std::uint16_t ms) override { settles.push_back({n, ms}); }
    // Env::settle_busy: the K2's own traffic that moves the source's list (the sink's vendor chain, a survey) is on the wire. busy_ms = how long
    // the last window waited for it (Env::on_settled).
    bool busy = false;
    int busy_ms = -1;
    bool settle_busy() override { return busy; }
    Judged* jd = nullptr;   // Env::judged: the group's done-set (null = no group: a list change stops)
    Judged* judged() override { return jd; }
    void on_settled(const pd::SourceCaps&, std::uint16_t ms) override { busy_ms = ms; }
    void on_caps(CapsEv e, pd::CapsFault f, std::uint8_t) override { cev.push_back({e, f}); }
    int cev_count(CapsEv e) const { int n = 0; for (const auto& x : cev) n += x.first == e; return n; }
    void on_finish(Stop st) override { finished = true; stop = st; }
    // The item counter as the firmware logs it ("item <family> idx+1/total"): never past its total.
    int items_over = 0;
    std::array<int, kFamilies> item_last{}, item_total{};
    void on_item(Family f, std::uint8_t idx, std::uint8_t total) override {
        if (idx >= total) ++items_over;
        item_last[std::size_t(f)] = idx + 1;
        item_total[std::size_t(f)] = total;
    }
};

std::uint8_t bit(Family f) { return std::uint8_t(1u << std::uint8_t(f)); }

void typical(Sim& m) { m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)}); }

// Runs until the engine ends (or limit ms); hook(t) runs before every poll. Checks the ceiling rule on the way.
template <class F>
std::uint32_t drive(Sim& m, Engine& e, std::uint32_t limit, F hook) {
    std::uint32_t t = m.t;
    while (e.running() && t < limit) {
        ++t;
        m.tick(t);
        hook(t);
        e.poll(t);
        if (std::uint32_t(m.max_req_mv) > m.cap) { CHECK_COND(false); break; }
    }
    return t;
}
std::uint32_t drive(Sim& m, Engine& e, std::uint32_t limit = 3600000) { return drive(m, e, limit, [](std::uint32_t) {}); }

// After any end: nothing silenced, the Rd on, the capture released, the restore asked for, the end reported once.
void check_safe_end(const Sim& m, const Engine& e) {
    CHECK_COND(!e.running());
    CHECK_COND(m.finished);
    CHECK_COND(m.sil == Silence::Off);
    CHECK_COND(!m.rd_is_off);
    CHECK_COND(!m.cap_on);
    CHECK_COND(m.releases >= 1);
    CHECK_COND(!e.release_unconfirmed());
    // At 5 V: a PDO 1 contract, or a source back at vSafe5V with no contract of ours yet (the engine's own end rule).
    const bool at5 = m.s.attached && m.v <= 5500 && m.v >= 800 && (m.s.pos == 1 || m.s.state == pd::SinkState::Idle);
    const bool dark = !m.s.attached && m.v < 800;
    CHECK_COND(at5 || dark);
    if (!(at5 || dark))
        std::printf("  end: attached=%d pos=%d state=%d v=%d stop=%s t=%u\n", int(m.s.attached), int(m.s.pos), int(m.s.state), int(m.v),
                    stop_name(e.stop()), unsigned(m.t));
}

Verdict verdict(const Engine& e, Check c) { return verdict(c, e.agg(c)); }

void clean_source_scores_zero() {
    Sim m;
    typical(m);
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    // 4 fixed levels: 12 transitions, each with its timings.
    CHECK_EQ(int(e.trans().size()), 12);
    CHECK_EQ(int(e.agg(Check::FallTime).n), 6);
    CHECK_EQ(int(e.agg(Check::RiseTime).n), 6);
    CHECK_EQ(int(e.agg(Check::PsRdyEarly).n), 6);
    CHECK_EQ(int(e.agg(Check::PsRdyLow).n), 6);
    CHECK_EQ(int(e.agg(Check::Accuracy).n), 12);
    // 5 -> 20 V: 30 ms dead time + 150 ms at 100 mV/ms; the band (19 V) 10 ms before the top, PS_RDY 10 ms after it.
    for (const TransRec& r : e.trans()) {
        if (r.from == 1 && r.to == 4) {
            CHECK_EQ(int(r.band_ms), 169);    // the ramp's first step 30 ms after the Accept, 19 V on the 140th
            CHECK_EQ(int(r.psrdy_ms), 189);
            CHECK_EQ(int(r.final_mv), 20000);
        }
    }
    CHECK_COND(verdict(e, Check::AcceptTime) == Verdict::Pass);
    CHECK_EQ(e.agg(Check::AcceptTime).worst, 5000);
    // PPS 3.3-11 V (plan.hpp): 5-11 V first, then 3.3-5 V, then the slams: 20 mV in zones (260 + 60 moves), 100 mV (120 + 34), 500 mV
    // (24 + 8) and the two slams; every move measured and judged, the part under 5 V in the record of its class.
    CHECK_EQ(int(e.passes().size()), 4);
    CHECK_EQ(int(e.agg(Check::PpsAccuracy).n), 508);
    // The monotonic check skips the first point of every entry into a zone that is not reached by a step of the pass (a pass's start, a
    // setup move between zones: that point is the first reference, not a comparison).
    CHECK_EQ(int(e.agg(Check::PpsMonotonic).n), 498);
    CHECK_EQ(int(e.agg(Check::PpsPsRdy).n), 508);
    CHECK_EQ(int(e.agg(Check::PpsSettle).n), 320);
    CHECK_EQ(int(e.agg(Check::PpsBand).n), 188);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsBand) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsPsRdy) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsOvershoot) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsTransient) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsSettle) == Verdict::Unverified);   // under the meter's resolution: reported, never judged
    CHECK_EQ(int(e.agg(Check::PpsSettle).fails), 0);
    // Get_PPS_Status at the top and the end of every pass (7), clean, answered in 3 ms; never inside the keep-alive silence.
    CHECK_EQ(int(e.agg(Check::PpsStatus).n), 14);
    CHECK_COND(verdict(e, Check::PpsStatus) == Verdict::Pass);
    CHECK_EQ(e.agg(Check::PpsStatusTime).worst, 3000);
    CHECK_EQ(m.pps_asks, 14);
    CHECK_EQ(m.pps_asks_in_ka, 0);
    const PassRec& p0 = e.passes()[0];
    CHECK_EQ(int(p0.pos), 5);
    CHECK_EQ(int(p0.cls), 0);
    CHECK_EQ(int(p0.lo_mv), 3300);
    CHECK_EQ(int(p0.hi_mv), 11000);
    CHECK_EQ(int(p0.steps), 320);
    CHECK_EQ(int(e.passes()[3].cls), 3);
    CHECK_EQ(int(e.passes()[3].steps), 2);
    // A 3.3 -> 11 V slam: the ramp's first 100 mV 5 ms after the Accept, 11 V on its 77th, PS_RDY 10 ms after: 91 ms, inside
    // tPpsSrcTransLarge.
    CHECK_EQ(int(e.passes()[3].psrdy_100us), 910);
    // No AVS in the list: its checks say so, and the caps note is the advisory one.
    CHECK_COND(e.agg(Check::AvsBand).skip == Skip::NoAvs);
    CHECK_COND(e.caps_note() == CapsNote::PpsNoAvs);
    // The timers.
    CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);
    CHECK_COND(e.timers().pps_ka_ms >= 12900 && e.timers().pps_ka_ms <= 13100);
    CHECK_COND(verdict(e, Check::EprKeepAlive) == Verdict::Skip);
    CHECK_COND(e.agg(Check::EprKeepAlive).skip == Skip::NoEpr);
    for (const Check c : {Check::HrSafe0V, Check::HrRecover, Check::HrTurnOn, Check::HrCaps}) CHECK_COND(verdict(e, c) == Verdict::Pass);
    // The detach limits (Type-C R2.5): tSRCDisconnect + tVBUSOFF to vSafe0V; Rd back -> vSafe5V within tCCDebounce + tBulkDischarge +
    // tVBUSON (750 ms from 20 V), the capabilities within tFirstSourceCap of it. The model: 300 ms dark, 5 V 50 ms into the rise, the
    // capabilities 150 ms after the rise starts.
    for (const Check c : {Check::DetachSafe0V, Check::Reattach, Check::ReattachCaps}) CHECK_COND(verdict(e, c) == Verdict::Pass);
    CHECK_EQ(e.agg(Check::Reattach).hi, 750);
    CHECK_COND(e.agg(Check::Reattach).worst >= 340 && e.agg(Check::Reattach).worst <= 360);
    CHECK_COND(e.agg(Check::ReattachCaps).worst >= 90 && e.agg(Check::ReattachCaps).worst <= 110);
    // 20 V at 100 mV/ms after 25 ms: under 800 mV at 217 ms; 700 ms dark; 5 V at +43 ms, the capabilities 150 ms after the rise.
    CHECK_COND(e.timers().hr_off_ms >= 215 && e.timers().hr_off_ms <= 219);
    CHECK_COND(e.timers().hr_dark_ms >= 700 && e.timers().hr_dark_ms <= 720);
    // The bleeder: 20 V at 50 mV/ms after 20 ms: 404 ms.
    CHECK_COND(e.timers().det_off_ms >= 400 && e.timers().det_off_ms <= 410);
    CHECK_COND(e.timers().det_back_ms >= 470 && e.timers().det_back_ms <= 500);
    CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Pass);
    CHECK_EQ(int(e.timers().poll_gap_ms), 1);
}

void unloaded_slow_fall_and_early_ps_rdy() {
    // No discharge: 10 mV/ms down, PS_RDY 100 ms after the Accept whatever VBUS does.
    Sim m;
    typical(m);
    m.fall = 10;
    m.early_psrdy_ms = 100;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::FallTime) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PsRdyEarly) == Verdict::Fail);
    CHECK_EQ(int(e.agg(Check::PsRdyEarly).fails), 6);
    // Up-steps reach their band in time but PS_RDY at 100 ms comes before VBUS is there on 5 -> 15 / 20 V: PS_RDY low.
    CHECK_COND(verdict(e, Check::PsRdyLow) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::RiseTime) == Verdict::Pass);
    // 20 -> 5 V: (20000 - 5250) / 10 = 1475 ms + 30 ms: past the 1.5 s window, followed live.
    bool live = false;
    for (const TransRec& r : e.trans())
        if (r.from == 4 && r.to == 1) {
            live = (r.flags & kTrLiveBand) != 0;
            CHECK_COND(r.band_ms >= 1500 && r.band_ms <= 1510);
        }
    CHECK_COND(live);
    CHECK_COND(e.score() > 0);
}

void pps_offset_and_slow_settle() {
    // 300 mV high (over 5 % of 5 V, inside 5 % of 7.94 V and 10.9 V) and 40 ms before a step starts to move.
    Sim m;
    typical(m);
    m.pps_offset_mv = 300;
    m.pps_start_ms = 40;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    // Under 6 V the 300 mV are outside vPpsNew: the level, settled where it is, fails its accuracy (and never enters the band).
    CHECK_COND(verdict(e, Check::PpsAccuracy) == Verdict::Fail);
    CHECK_COND(e.agg(Check::PpsAccuracy).fails > 0);
    CHECK_COND(e.passes()[0].acc_fails > 0);
    CHECK_EQ(int(e.passes()[0].worst_err_mv), 300);
    CHECK_COND(verdict(e, Check::PpsBand) == Verdict::Fail);           // 40 ms dead time: late for tPpsSrcTransSmall (verified)
    CHECK_COND(verdict(e, Check::PpsSettle) == Verdict::Unverified);   // slow, but the 20 mV settle is unverified: no fail, no penalty
    CHECK_COND(e.agg(Check::PpsSettle).fails > 0);                     // the count over it is kept
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::Accuracy) == Verdict::Pass);   // the fixed levels are not touched
}

void pps_fold_is_a_finding() {
    // Every request from 9.0 V up lands on 8.59 V (a fixed setpoint): the first step of each upward pass that reaches it is a fold
    // or a break, named once per pass; the same sweep without the fold is clean.
    Sim m;
    typical(m);
    m.pps_fold_from_mv = 9000;
    m.pps_fold_to_mv = 8590;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsTrack) == Verdict::Fail);
    CHECK_COND(e.agg(Check::PpsTrack).n > 0);
    CHECK_COND(e.agg(Check::PpsTrack).fails > 0);
    int flagged = 0, flagged_up = 0;
    for (const PassRec& r : e.passes()) {
        flagged += r.track;
        flagged_up += r.track && r.cls < 3;
    }
    CHECK_COND(flagged > 0);
    CHECK_EQ(flagged, flagged_up);
    CHECK_COND(e.agg(Check::PpsTrack).fails <= std::uint32_t(flagged));   // one per pass, never one per step of the plateau
    CHECK_COND(e.score() > 0);
    CHECK_COND(verdict(e, Check::AvsTrack) != Verdict::Fail);
    // The clean source: judged on every upward step, never failing.
    Sim c;
    typical(c);
    Engine ec(c);
    CHECK_COND(ec.start(0) == StartResult::Ok);
    drive(c, ec);
    CHECK_COND(ec.stop() == Stop::Done);
    CHECK_COND(ec.agg(Check::PpsTrack).n > 0);
    CHECK_EQ(int(ec.agg(Check::PpsTrack).fails), 0);
    CHECK_COND(verdict(ec, Check::PpsTrack) == Verdict::Pass);
    // The AVS sweep: the same rule under its own check.
    Sim a;
    a.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(9000, 20000)});
    a.pps_fold_from_mv = 15000;
    a.pps_fold_to_mv = 14500;
    Engine ea(a);
    CHECK_COND(ea.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(a, ea);
    CHECK_COND(ea.stop() == Stop::Done);
    CHECK_COND(verdict(ea, Check::AvsTrack) == Verdict::Fail);
    CHECK_COND(ea.agg(Check::AvsTrack).fails > 0);
    CHECK_COND(verdict(ea, Check::PpsTrack) != Verdict::Fail);
}

void pps_window_entry_is_not_a_reference() {
    // The UGREEN Nexode Air (2026-11-15): a large jump (the entry of a 20 mV window, a jump between windows, a slam) lands 95 mV high,
    // inside vPpsValid, and holds there; every following small step tracks within 10 mV of its request (10.82 V -> 10.815 V). The
    // fall from the entry's landing to the first in-window step is the landing, not a fold, so neither the monotonic nor the track
    // check may judge it: the first in-window result is the first reference.
    Sim m;
    typical(m);
    m.pps_jump_high_mv = 95;
    m.pps_small_offset_mv = -5;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(e.agg(Check::PpsTrack).n > 0);
    CHECK_COND(e.agg(Check::PpsMonotonic).n > 0);
    CHECK_EQ(int(e.agg(Check::PpsTrack).fails), 0);
    CHECK_EQ(int(e.agg(Check::PpsMonotonic).fails), 0);
    CHECK_COND(verdict(e, Check::PpsTrack) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
    for (const PassRec& r : e.passes()) {
        CHECK_EQ(int(r.track), 0);
        CHECK_COND(r.min_delta_mv >= -8);
    }
}

void pps_fold_inside_a_window_is_still_a_finding() {
    // The FH22 shape at 20 mV: two points of one window (10.92 V and 10.94 V of the top window), the second folding back, is judged by
    // both checks even with the large-jump landing of the same source (the window entry is skipped, the in-window points are not).
    Sim m;
    typical(m);
    m.pps_jump_high_mv = 95;
    m.pps_fold_from_mv = 10940;
    m.pps_fold_to_mv = 10500;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.passes()[0].cls), 0);
    CHECK_EQ(int(e.passes()[0].track), 1);
    CHECK_COND(e.passes()[0].mono_fails > 0);
    CHECK_COND(verdict(e, Check::PpsTrack) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Fail);
}

// ---- the pass shape: gain, step, range, PS_RDY early (prog_shape.hpp) -----------------------------------------------------------

const Sim::Shape* shape_of(const Sim& m, std::uint8_t cls) {
    for (const Sim::Shape& x : m.shapes)
        if (x.cls == cls) return &x;
    return nullptr;
}
bool shape_checks_pass(const Engine& e) {
    for (const Check c : {Check::PpsGain, Check::PpsStep, Check::PpsRange, Check::PpsRdyEarly})
        if (verdict(e, c) != Verdict::Pass || e.agg(c).n == 0) return false;
    return true;
}

// A clean source: every shape check measured and passed; the fine pass reads a 20 mV resolution, no flat run, a flat line; the range is
// the whole window. Filed under the APDO's column.
void shape_clean_source() {
    Sim m;
    typical(m);
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(shape_checks_pass(e));
    CHECK_EQ(int(e.agg(Check::PpsGain).n), 3);    // the 20 / 100 / 500 mV passes; the slams make no line
    CHECK_EQ(int(e.agg(Check::PpsRange).n), 2);   // ... and the 20 mV windows are no one upward pass
    CHECK_EQ(e.agg(Check::PpsRange).worst, 11000);
    CHECK_EQ(e.agg(Check::PpsRange).hi, 3300);   // the advertised bottom
    CHECK_EQ(int(e.agg(Check::PpsRange).b), 33);   // ... and the output held it (the part under 5 V)
    CHECK_EQ(int(e.agg(Check::PpsRange).a & kRangeK2Max), 0);   // 11 V under the 36 V ceiling
    const Sim::Shape* f = shape_of(m, 0);
    CHECK_COND(f && f->res_mv >= 17 && f->res_mv <= 23 && f->flat == 0 && f->gain_e4 == 0 && f->offset_mv == 0);
    CHECK_EQ(int(m.shapes.size()), 3);
    CHECK_COND(e.matrix().at(Check::PpsGain, 4) == Mx::Pass && e.matrix().at(Check::PpsStep, 4) == Mx::Pass);
    CHECK_COND(e.matrix().at(Check::PpsRange, 4) == Mx::Pass && e.matrix().at(Check::PpsRdyEarly, 4) == Mx::Pass);
    CHECK_COND(verdict(e, Check::AvsGain) == Verdict::Skip && verdict(e, Check::EAvsRange) == Verdict::Skip);
    CHECK_EQ(int(e.score()), 0);
}

// A 3 % gain error: every pass's line fails P15 (the levels themselves stay inside +-5 %); a 200 mV offset fails it on the offset.
void shape_gain_off() {
    Sim m;
    typical(m);
    m.pps_gain_permille = 30;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsGain) == Verdict::Fail);
    CHECK_EQ(int(e.agg(Check::PpsGain).fails), 3);
    CHECK_COND(e.agg(Check::PpsGain).worst >= 295 && e.agg(Check::PpsGain).worst <= 305);
    CHECK_COND(verdict(e, Check::PpsAccuracy) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsStep) == Verdict::Pass && verdict(e, Check::PpsRange) == Verdict::Pass);
    Sim o;
    typical(o);
    o.pps_offset_mv = -200;
    Engine f(o);
    CHECK_COND(f.start(0) == StartResult::Ok);
    drive(o, f);
    CHECK_COND(verdict(f, Check::PpsGain) == Verdict::Fail);
    CHECK_COND(std::abs(f.agg(Check::PpsGain).worst) <= 5);   // no gain error: the offset failed it
    CHECK_EQ(offset_of_byte(f.agg(Check::PpsGain).b), -200);
}

// A coarse DAC: the output lands on 60 mV multiples behind 20 mV requests (flat, flat, a 60 mV jump). P35 fails on the jumps; the fine
// pass reads a 60 mV resolution and a flat run of 2. The range and the line pass: the steps are coarse, not short.
void shape_coarse_dac() {
    Sim m;
    typical(m);
    m.pps_dac_mv = 60;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsStep) == Verdict::Fail);
    CHECK_COND(e.agg(Check::PpsStep).worst >= 55 && e.agg(Check::PpsStep).worst <= 65);
    const Sim::Shape* f = shape_of(m, 0);
    CHECK_COND(f && f->res_mv >= 55 && f->res_mv <= 65);
    CHECK_COND(f && f->flat == 2 && f->jump_mv >= 55 && f->jump_mv <= 65);
    CHECK_COND(verdict(e, Check::PpsRange) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsGain) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
}

// A plateau under the advertised top: nothing over 10.80 V on an 11 V APDO. The 100 mV pass fails P45 (eff 10.8 V, more than one step
// short), a plateau (no fold); the 500 mV pass ends within its step and passes (P40 names its last 200 mV step a track break).
void shape_plateau_at_top() {
    Sim m;
    typical(m);
    m.pps_ceiling_mv = 10800;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsRange) == Verdict::Fail);
    CHECK_EQ(int(e.agg(Check::PpsRange).fails), 1);
    CHECK_EQ(e.agg(Check::PpsRange).worst, 10800);
    CHECK_EQ(int(e.agg(Check::PpsRange).a & 0x80), 0);   // a plateau, not a fold
    CHECK_COND(verdict(e, Check::PpsStep) == Verdict::Fail);    // the 100 mV pass's moves on the plateau stay flat (20 mV ones pass)
    // The FH22 shape: a fold at 10.0 V to 9.4 V. P45 fails and names the fold.
    Sim f;
    typical(f);
    f.pps_fold_from_mv = 10000;
    f.pps_fold_to_mv = 9400;
    Engine g(f);
    CHECK_COND(g.start(0) == StartResult::Ok);
    drive(f, g);
    CHECK_COND(verdict(g, Check::PpsRange) == Verdict::Fail);
    CHECK_COND((g.agg(Check::PpsRange).a & 0x80) != 0);
    CHECK_COND(verdict(g, Check::PpsTrack) == Verdict::Fail);
}

// PS_RDY 20 ms after the Accept on an unloaded output that falls at 20 mV/ms: on the larger steps down VBUS is still far over the level
// it settles on: P65 fails there; the steps up (100 mV/ms) are in by then, all but the slam (7.7 V takes 82 ms).
void shape_early_ps_rdy_down() {
    Sim m;
    typical(m);
    m.fall = 20;
    m.early_psrdy_ms = 20;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsRdyEarly) == Verdict::Fail);
    CHECK_COND((e.agg(Check::PpsRdyEarly).a & 0x80) != 0);   // the worst on a move down
    CHECK_COND(e.agg(Check::PpsRdyEarly).worst > e.agg(Check::PpsRdyEarly).hi);
    int up_fails = 0;
    for (const auto& [c, x] : m.apdo)
        if (c == Check::PpsRdyEarly && !(x.a & 0x80) && (x.a >> 4 & 7) < kSlam && excess(Kind::Max, x) > 0) ++up_fails;
    CHECK_EQ(up_fails, 0);
}

// The AVS units bug: an output at 0.80 of the request fails A15 at -20 % and names it; at 1.25 the overvoltage guard (level + 10 % +
// 1 V) stops the run on the first AVS move, before a pass is judged: that case cannot reach the gain check.
void shape_avs_units_bug() {
    Sim m;
    m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(9000, 20000)});
    m.pps_gain_permille = -200;
    Engine e(m);
    CHECK_COND(e.start(0, 0x03) == StartResult::Ok);
    const int notes0 = m.notes;
    drive(m, e);
    CHECK_COND(verdict(e, Check::AvsGain) == Verdict::Fail);
    CHECK_COND(e.agg(Check::AvsGain).worst >= -2005 && e.agg(Check::AvsGain).worst <= -1995);
    CHECK_COND(units_bug(e.agg(Check::AvsGain).worst));
    CHECK_COND(m.notes > notes0);
    Sim h;
    h.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(9000, 20000)});
    h.pps_gain_permille = 250;
    Engine g(h);
    CHECK_COND(g.start(0, 0x03) == StartResult::Ok);
    drive(h, g);
    CHECK_COND(g.stop() == Stop::Overvoltage);
    CHECK_EQ(int(g.agg(Check::AvsGain).n), 0);
}

// A window clipped to the monitor ceiling (PPS 3.3-21 V on a 15 V cap): P45 judges the swept window, so a clean source passes at its
// clipped top (no false fail); the cell's ends are the window's, not the APDO's.
void shape_range_clipped_window() {
    Sim m;
    m.list({fixed(5000), fixed(9000), fixed(15000), pps(3300, 21000)});
    m.cap = 15000;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsRange) == Verdict::Pass);
    CHECK_EQ(e.agg(Check::PpsRange).worst, 15000);
    CHECK_COND((e.agg(Check::PpsRange).a & kRangeK2Max) != 0);   // the readers add "K2 max"
    CHECK_COND(verdict(e, Check::PpsGain) == Verdict::Pass);
}

// The UGREEN crossing: a move down across 8.0 V lands 100 mV high until the next request. P35 fails the
// crossing step of every pass that steps across it (the 100 mV pass moves 0 mV, the 500 mV pass 400 mV) and passes the steps after
// it: the step after a failed one is not judged (its base was off), the ones after that move as asked.
void shape_step_crossing_lands_high() {
    Sim m;
    typical(m);
    m.pps_cross_mv = 8000;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsStep) == Verdict::Fail);
    int fails = 0, after = 0;
    for (const auto& [c, x] : m.apdo) {
        if (c != Check::PpsStep) continue;
        const int to = x.b * 100, step = step_mv(ProgKind::Pps, std::uint8_t(x.a >> 4 & 7));
        // b keeps the request's 100 mV: a 20 mV zone level is up to 80 mV over it (the zones put the 20 mV pass across 8.0 V)
        const bool crossing = (x.a & 0x80) && to < 8000 && to + 99 + step >= 8000;
        if (excess(Kind::Range, x) > 0) {
            ++fails;
            CHECK_COND(crossing);
            if (!crossing) std::printf("  P35 fail off the crossing: c%d to %d mV, move %d\n", x.a >> 4 & 7, to, x.value);
        } else if ((x.a & 0x80) && to < 8000 - 2 * step && to >= 8000 - 3 * step) {
            ++after;   // two steps under the crossing: judged and passed
        }
    }
    CHECK_COND(fails >= 2);   // the 100 and 500 mV passes at least (the 20 mV windows may not reach 8.0 V)
    CHECK_COND(after >= 2);
    CHECK_EQ(int(e.agg(Check::PpsStep).fails), fails);
}

// The UGREEN 65W's APDO 5 (2026-12-11): a move down across 8.0 V lands 100 mV high, and a request ON
// 8.0 V from above toggles (unsteady, no base). P35 judges the move after it from the last steady level against the request between
// them, so each pass fails once, on the high landing: 20 mV 8020 -> 7980 moved -60, 100 mV 8100 -> 7900 moved 100, 500 mV 8500 ->
// 7500 moved 900. The level after it (correct, judged from the high one before the fix: 7960 / 7800 / 7000) is spared.
void shape_step_unsteady_base_bridged() {
    Sim m;
    m.list({fixed(5000), fixed(9000), pps(5000, 11000)});
    m.pps_cross_mv = 8000;
    m.tog_lo_mv = m.tog_hi_mv = 8000;
    m.tog_period_ms = 200; m.tog_high_ms = 100;
    m.snap_ms = 20;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsStable) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
    int fails = 0, c0 = 0, c1 = 0, c2 = 0;
    for (const auto& [c, x] : m.apdo) {
        if (c != Check::PpsStep || excess(Kind::Range, x) <= 0) continue;
        ++fails;
        const int cls = x.a >> 4 & 7;
        const bool down = (x.a & 0x80) != 0;
        if (cls == 0 && down && x.b == 79 && x.value >= -70 && x.value <= -50) ++c0;        // 7980, not 7960 (+120)
        else if (cls == 1 && down && x.b == 79 && x.value >= 90 && x.value <= 110) ++c1;    // 7900, not 7800 (+200)
        else if (cls == 2 && down && x.b == 75 && x.value >= 890 && x.value <= 910) ++c2;   // 7500, not 7000 (+600)
        else std::printf("  P35 fail off the crossing: c%d %s to %d00 mV, move %d\n", cls, down ? "down" : "up", int(x.b), int(x.value));
    }
    CHECK_EQ(c0, 1);
    CHECK_EQ(c1, 1);
    CHECK_EQ(c2, 1);
    CHECK_EQ(fails, 3);
    CHECK_EQ(int(e.agg(Check::PpsStep).fails), 3);
}

// The UGREEN 65W's upward boundary (2026-12-11): a move up across 10.03 V lands on its request, then
// about 35 ms later steps 100 mV high until the next request. Past the level's steady point, so the level is unsteady (P25 fails it).
// P45 bridges it: the 500 mV pass's last step, 10.5 -> 11.0 V, is judged from 10.0 V, and the top is 11.0 V, not a plateau at 10.0 V
// (hardware run 2026-12-11: "eff 5.0-10.0 V (plateau)").
void shape_range_unsteady_level_bridged() {
    Sim m;
    m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000)});
    m.pps_up_cross_mv = 10030;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsStable) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PpsRange) == Verdict::Pass);
    CHECK_EQ(int(e.agg(Check::PpsRange).n), 2);   // the 100 and 500 mV passes
    CHECK_EQ(e.agg(Check::PpsRange).worst, 11000);
    for (const auto& [c, x] : m.apdo)
        if (c == Check::PpsRange && x.value != 11000) std::printf("  P45 pass c%d: eff top %d mV\n", x.a >> 4 & 3, int(x.value));
}

// A source that lands its window entries (and its slams) 95 mV high: the first landing of a pass is a start, not a step, so P35 passes.
void shape_step_first_landing_not_judged() {
    Sim m;
    typical(m);
    m.pps_jump_high_mv = 95;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsStep) == Verdict::Pass);
}

void epr_and_pps_on_one_charger() {
    // EPR stays on at 5 V after the walk (the restore is a Request, not a release): the PPS timeout is timed with the EPR_KeepAlive
    // still running, and the EPR timeout from the sink's own keep-alive stamp.
    Sim m;
    m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)});
    m.c.pdos[7] = fixed(28000);
    m.c.pdos[8] = avs(15000, 28000);   // the EPR list's one EPR AVS APDO (USB PD R3.2 6.5.18)
    m.c.num_pdos = 9;
    m.proof = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    CHECK_COND(e.timers().pps_ka_ms >= 12900 && e.timers().pps_ka_ms <= 13100);
    CHECK_COND(e.timers().epr_ka_ms >= 899 && e.timers().epr_ka_ms <= 903);
    CHECK_COND(!m.s.epr_mode);   // the final release left EPR
}

void source_back_at_its_old_level() {
    // After each reset the sink re-asks the level it had (20 V after the Hard Reset): the engine brings it to 5 V before going on.
    Sim m;
    typical(m);
    m.back_old = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    CHECK_COND(verdict(e, Check::Reattach) == Verdict::Pass);
}

void capture_busy_falls_back_to_stamps_and_polling() {
    Sim m;
    typical(m);
    m.cap_busy = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    for (const Check c : {Check::SrcStart, Check::PsRdyEarly, Check::PsRdyLow, Check::Overshoot, Check::PpsAccuracy})
        CHECK_COND(e.agg(c).skip == Skip::NoCapture);
    CHECK_EQ(int(e.agg(Check::AcceptTime).n), 12 + 508);
    CHECK_EQ(int(e.agg(Check::RiseTime).n), 6);
    CHECK_EQ(int(e.agg(Check::FallTime).n), 6);
    for (const TransRec& r : e.trans()) CHECK_COND((r.flags & kTrNoCapture) && (r.flags & kTrLiveBand));
}

// The Accept's edge stamp can be missing (read behind the GoodCRC in one service pass) while the PS_RDY's is there: with no capture to
// fall back on, Accept and PS_RDY time still come from the sink's millisecond stamps, bracketed, flagged as suspect.
void missing_accept_stamp_falls_back_to_ms_stamps() {
    Sim m;
    typical(m);
    m.cap_busy = true;
    m.no_accept_stamp = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    CHECK_EQ(int(e.agg(Check::AcceptTime).n), 12 + 508);
    CHECK_COND(e.agg(Check::PsRdyTime).n > 0);
    CHECK_COND(e.agg(Check::AcceptTime).skip == Skip::None);
    for (const TransRec& r : e.trans()) CHECK_COND(r.flags & kTrSuspectStamp);
}

// An Accept the K2 did not read (its PS_RDY made the contract): that step has no Accept, PS_RDY or band time, the others keep theirs, and
// nothing fails: not two lost in a row, not the PPS timeout that counts from the last Request, not a step whose Accept never came after one.
void a_lost_accept_is_no_measurement() {
    for (const bool busy : {false, true})
        for (const int nth : {1, 3}) {
            Sim m;
            typical(m);
            m.cap_busy = busy;
            m.lose_accept = nth;
            Engine e(m);
            CHECK_COND(e.start(0) == StartResult::Ok);
            drive(m, e);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::Done);
            CHECK_EQ(int(e.score()), 0);
            for (const Check c : {Check::AcceptTime, Check::PsRdyTime, Check::RiseTime, Check::PpsPsRdy, Check::PpsKeepAlive}) CHECK_EQ(int(e.agg(c).fails), 0);
            CHECK_EQ(e.agg(Check::AcceptTime).n == 0, nth == 1);
            CHECK_EQ(e.agg(Check::PsRdyTime).n == 0, nth == 1);
            CHECK_EQ(int(e.agg(Check::PpsKeepAlive).n), 1);
            CHECK_COND(e.timers().pps_ka_ms >= 12900 && e.timers().pps_ka_ms <= 13400);
            if (nth == 1) CHECK_COND(verdict(e, Check::PsRdyTime) != Verdict::Pass && verdict(e, Check::PsRdyTime) != Verdict::Fail);
            for (const TransRec& r : e.trans()) {
                CHECK_COND(r.psrdy_ms != 0);
                CHECK_COND(r.band_ms == 0xFFFF || r.band_ms < 1000);
            }
        }
}

// An inferred PS_RDY has no read time: the ms fallback times the Accept alone and records no PS_RDY value (and no "never" failure).
void ms_fallback_without_a_ps_rdy_read_time_gives_no_rdy_value() {
    Sim m;
    typical(m);
    m.cap_busy = true;
    m.no_accept_stamp = true;
    m.inferred_rdy = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.agg(Check::AcceptTime).n), 12 + 508);
    CHECK_EQ(int(e.agg(Check::PsRdyTime).n), 0);
    CHECK_EQ(int(e.agg(Check::PsRdyTime).fails), 0);
}

// A main loop that stalled while an Accept with no edge stamp waited in the FIFO: its read time (the capture's marker, the ms stamp) is
// 40 ms late. That is the K2's lag, not the charger's: flagged suspect, counted, never a fail (UGREEN 65W, 2026-12-10: accept_time
// failed 117-281 of 952 at 44-71 ms). The same for a PS_RDY with no stamp of its own, the PPS steps' limit being the tight one.
void late_reads_are_suspect_not_failed() {
    for (int k = 0; k < 3; ++k) {
        Sim m;
        typical(m);
        m.cap_busy = k == 1;                         // 0, 2: the capture's markers; 1: the sink's ms stamps
        if (k < 2) m.no_accept_stamp = true;
        else m.no_psrdy_stamp = true;
        m.late_read_ms = 40;
        m.stall = {41000, 5};
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        CHECK_EQ(m.stall_resets, 1);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(int(e.agg(Check::AcceptTime).fails), 0);
        CHECK_EQ(int(e.agg(Check::PsRdyTime).fails), 0);
        CHECK_EQ(int(e.agg(Check::PpsPsRdy).fails), 0);
        CHECK_EQ(int(e.score()), 0);
        // A late PS_RDY read on a PPS step passes tSrcTransReq (the USB-IF source test's limit); over the spec figure it is suspect, no note.
        CHECK_COND(e.suspects() > 0);
        CHECK_EQ(int(e.agg(Check::PpsRdySpec).fails), 0);
        for (const TransRec& r : e.trans()) CHECK_COND(r.flags & kTrSuspectStamp);
        for (const PassRec& r : e.passes()) CHECK_EQ(int(r.psrdy_fails), 0);
        const Timers& tm = e.timers();
        CHECK_EQ(int(tm.stall_ms), 41);
        CHECK_EQ(int(tm.stall_stage), 5);
        CHECK_EQ(int(tm.suspect), int(e.suspects()));
    }
}

// The same late Accept with its edge stamp kept (the driver's RxStamp): exact, judged, and a slow charger still fails.
void a_slow_accept_with_its_edge_still_fails() {
    Sim m;
    typical(m);
    m.accept_ms = 30;
    m.late_read_ms = 40;   // no effect: every frame has its edge
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.agg(Check::AcceptTime).fails > 0);
    CHECK_EQ(int(e.suspects()), 0);
    CHECK_EQ(int(e.timers().stall_ms), 0);
}

void wait_exhausted_is_a_refusal() {
    Sim m;
    typical(m);
    m.wait_pos = 3;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.trans().size()), 7);
}

void missing_ps_rdy_is_a_measurement() {
    // 15 V Accepted, no PS_RDY: the sink's own Hard Reset after tPSTransition. PS_RDY time fails ("none"), the walk ends there and
    // the run goes on with the next family.
    Sim m;
    typical(m);
    m.no_psrdy_pos = 3;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PsRdyTime) == Verdict::Fail);
    CHECK_EQ(e.agg(Check::PsRdyTime).worst, kNever);
    CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Pass);   // the K2 reset it, not the source
    CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);
}

// A setup move (no capture, nothing measured) Accepted with no PS_RDY, VBUS up: the same finding as a measured one, "never" at that level,
// in every family that makes such moves (ROADMAP 2026-12-28: the run could end with every check passing).
void missing_ps_rdy_on_a_setup_move_is_a_finding() {
    struct Case { const char* what; std::uint8_t fams, pos; int skip; Check c; int mv; };
    const Case cases[] = {
        {"back to 5 V after the sweep", bit(Family::Pps), 1, 0, Check::PsRdyTime, 5000},
        {"pps entry probe", bit(Family::Pps), 5, 0, Check::PpsPsRdy, 0},
        {"pps timeout", bit(Family::PpsKeepAlive), 5, 0, Check::PpsPsRdy, 5000},
        {"hard reset level", bit(Family::HardReset), 4, 0, Check::PsRdyTime, 20000},
        {"detach level", bit(Family::Detach), 4, 0, Check::PsRdyTime, 20000},
    };
    for (const Case& k : cases) {
        const auto run = [&k](auto setup) {
            Sim m;
            typical(m);
            m.no_psrdy_pos = k.pos;
            m.no_psrdy_skip = k.skip;
            m.no_psrdy_n = 1;
            setup(m);
            Engine e(m);
            CHECK_COND(e.start(0, k.fams) == StartResult::Ok);
            drive(m, e);
            CHECK_EQ(int(e.agg(Check::SourceReset).worst), 0);   // the K2 reset it, not the source
            return std::pair{e.agg(k.c), e.stop()};
        };
        const auto [a, stop] = run([](Sim&) {});
        std::printf("  no PS_RDY, %s: %u fails, stop %s\n", k.what, unsigned(a.fails), stop_name(stop));
        CHECK_COND(stop == Stop::Done);
        CHECK_EQ(int(a.fails), 1);
        CHECK_EQ(a.worst, kNever);
        if (k.c == Check::PpsPsRdy) CHECK_EQ(int(a.a & 15), int(k.pos));
        if (k.c == Check::PpsPsRdy && k.mv) CHECK_EQ(int(a.b), k.mv / 100);
        if (k.c == Check::PsRdyTime && k.pos != 1) CHECK_EQ(int(a.a), int(k.pos));
        // The K2's own abort of the attempt (over the cap, a release) sent the Hard Reset: not the charger's.
        for (const pd::SinkResult r : {pd::SinkResult::OverCap, pd::SinkResult::Aborted, pd::SinkResult::HardReset})
            CHECK_EQ(int(run([r](Sim& m) { m.never_result = r; }).first.fails), 0);
        // The output went off after the Accept (pattern pps-off-at-no-load; a pulled plug looks the same): not this finding.
        CHECK_EQ(int(run([](Sim& m) { m.never_dark_ms = 46; }).first.fails), 0);
        // A pulled plug: the source never comes back after the K2's Hard Reset.
        const auto [gone, end] = run([](Sim& m) { m.never_recover = true; });
        CHECK_COND(end == Stop::NoRecovery);
        CHECK_EQ(int(gone.fails), 0);
    }
    // The EPR levels: the EPR timeout's 28 V and the entry of the EPR AVS window (its own row, eavs_ps_rdy).
    for (const bool window : {false, true}) {
        Sim m;
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000)});
        m.c.pdos[7] = fixed(28000);
        m.c.pdos[8] = fixed(48000);
        m.c.pdos[9] = avs(15000, 48000);
        m.c.num_pdos = 10;
        m.proof = true;
        m.no_psrdy_pos = window ? 10 : 8;
        m.no_psrdy_n = 1;
        Engine e(m);
        CHECK_COND(e.start(0, window ? kFamEprAvs : bit(Family::EprKeepAlive)) == StartResult::Ok);
        drive(m, e);
        const Agg a = e.agg(window ? Check::EAvsPsRdy : Check::PsRdyTime);
        std::printf("  no PS_RDY, %s: %u fails at %u, limit %d us, stop %s\n", window ? "epr avs entry" : "epr timeout", unsigned(a.fails), unsigned(a.a),
                    int(a.hi), stop_name(e.stop()));
        CHECK_EQ(int(a.fails), 1);
        CHECK_EQ(a.worst, kNever);
        CHECK_EQ(a.hi >= 760000, true);
        CHECK_EQ(int(e.agg(Check::SourceReset).worst), 0);
    }
    {   // The user's stop and a list change while the Request is out.
        for (const bool list : {false, true}) {
            Sim m;
            typical(m);
            m.no_psrdy_pos = 5;
            Engine e(m);
            CHECK_COND(e.start(0, bit(Family::PpsKeepAlive)) == StartResult::Ok);
            drive(m, e, 3600000, [&](std::uint32_t) {
                if (m.s.state != pd::SinkState::Transition) return;
                if (!list) e.cancel();
                else if (m.c.num_pdos == 5) { --m.c.num_pdos; ++m.s.caps_rx; }
            });
            CHECK_COND(e.stop() == (list ? Stop::CapsChanged : Stop::Cancelled));
            CHECK_EQ(int(e.agg(Check::PpsPsRdy).fails), 0);
        }
    }
    {   // A measured move ended by the K2's own abort is no missing PS_RDY either.
        Sim m;
        typical(m);
        m.no_psrdy_pos = 3;
        m.never_result = pd::SinkResult::OverCap;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(int(e.agg(Check::PsRdyTime).fails), 0);
    }
    {   // A K2 on the charger's VBUS sends no Hard Reset: the finding stands at once.
        Sim m;
        typical(m);
        m.self = m.s.self_powered = true;
        m.no_psrdy_pos = 5;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(int(e.agg(Check::PpsPsRdy).fails), 1);
        CHECK_EQ(e.agg(Check::PpsPsRdy).worst, kNever);
    }
}

void stuck_request_stops() {
    Sim m;
    typical(m);
    m.stuck_pos = 2;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Stuck);
    CHECK_COND(m.releases >= 1 && m.sil == Silence::Off && !m.cap_on);
    CHECK_COND(e.release_unconfirmed());   // the model never leaves Requesting: the end says so
}

void jittered_polls_still_score_zero() {
    // The main loop is not 1 ms on the device: poll at 1..20 ms gaps (a fixed pseudo-random sequence).
    Sim m;
    typical(m);
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    std::uint32_t lcg = 12345, next = 1, t = 0;
    while (e.running() && t < 3600000) {
        ++t;
        m.tick(t);
        if (t >= next) {
            e.poll(t);
            lcg = lcg * 1103515245u + 12345u;
            next = t + 1 + (lcg >> 16) % 20;
        }
    }
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    CHECK_COND(e.timers().poll_gap_ms >= 15 && e.timers().poll_gap_ms <= 20);
}

void refused_level_is_left_out() {
    Sim m;
    typical(m);
    m.reject_pos = 3;   // 15 V
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    // 6 pairs without 15 V measured, the first 15 V pair recorded as refused, the rest left out.
    CHECK_EQ(int(e.trans().size()), 7);
    int refused = 0;
    for (const TransRec& r : e.trans()) {
        if (r.flags & kTrRefused) ++refused;
        else CHECK_COND(r.from != 3 && r.to != 3);
    }
    CHECK_EQ(refused, 1);
    CHECK_EQ(int(e.score()), 0);
}

// The item log of every family ends at its total ("Transitions 12/12", "PPS steps 3/3"), never one past it, also when refused levels
// leave the walk's last pairs out.
void item_counter_never_passes_its_total() {
    for (const std::uint8_t reject : {std::uint8_t(0), std::uint8_t(4)}) {
        Sim m;
        typical(m);
        m.reject_pos = reject;   // 0: none; 4: 20 V, the walk's last pairs skipped
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_EQ(m.items_over, 0);
        CHECK_EQ(m.item_total[std::size_t(Family::Transitions)], 12);
        CHECK_EQ(m.item_last[std::size_t(Family::Transitions)], 12);
        CHECK_EQ(m.item_total[std::size_t(Family::Pps)], 7);   // one APDO window from 3.3 V: three passes over 5 V, three under, the slams
        CHECK_EQ(m.item_last[std::size_t(Family::Pps)], 7);
    }
}

void ceiling_keeps_levels_out() {
    Sim m;
    typical(m);
    m.cap = 15000;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(m.max_req_mv <= 15000);
    CHECK_EQ(int(e.trans().size()), 6);
}

void epr_level_and_keepalive() {
    Sim m;
    m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000)});
    m.c.pdos[7] = fixed(28000);
    m.c.pdos[8] = fixed(48000);
    m.c.pdos[9] = avs(15000, 48000);
    m.c.num_pdos = 10;
    {
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(e.agg(Check::EprKeepAlive).skip == Skip::NoEprProof);
        CHECK_COND(e.agg(Check::PpsKeepAlive).skip == Skip::NoPps);
        CHECK_EQ(int(e.trans().size()), 12);
    }
    Sim p;
    p.c = m.c;
    p.proof = true;
    Engine e(p);
    CHECK_COND(e.start(0, kFamAll & ~kFamEprAvs) == StartResult::Ok);   // the EPR AVS walk is its own family (its own test below)
    drive(p, e);
    check_safe_end(p, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(p.max_req_mv == 28000);   // 48 V is above the ceiling: never asked
    CHECK_EQ(int(e.trans().size()), 20);  // 5 levels
    CHECK_COND(verdict(e, Check::EprKeepAlive) == Verdict::Pass);
    // The source times out 900 ms after the last EPR_KeepAlive (the sink's stamp).
    CHECK_COND(e.timers().epr_ka_ms >= 899 && e.timers().epr_ka_ms <= 903);
    CHECK_EQ(int(e.score()), 0);
}

// Baseus 140W, hardware 2026-12-12: the live list is the SPR one (no PDO 8), the 28 V level only in the
// EPR list, the EPR cable presented. K20 read "no EPR proof"; it stands on the EPR list's 28 V level, alone or after the whole run.
void baseus140(Sim& m);
void epr_keepalive_from_the_epr_list() {
    const auto setup = [](Sim& m) { baseus140(m); m.split_epr(); };
    for (int all = 0; all < 2; ++all) {
        Sim m;
        setup(m);
        Engine e(m);
        CHECK_COND(all ? e.start(0, kFamAll, kOptEprAvs) == StartResult::Ok : e.start(0, kFamNew | kFamEprTimeout) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(int(e.levels().epr), 0);       // no walk node: the live list has no PDO 8
        CHECK_EQ(int(e.levels().epr_ka), 8);    // 28 V from the EPR list (asked for at START)
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.max_req_mv, 28000);
        CHECK_COND(verdict(e, Check::EprKeepAlive) == Verdict::Pass);
        CHECK_COND(e.timers().epr_ka_ms >= 899 && e.timers().epr_ka_ms <= 903);
        if (all) {
            CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);   // its Hard Reset dropped the EPR list before K20
            CHECK_COND(m.el == nullptr);
            CHECK_COND(verdict(e, Check::HrSafe0V) == Verdict::Pass);
            CHECK_COND(verdict(e, Check::DetachSafe0V) == Verdict::Pass);
            CHECK_COND(e.agg(Check::EAvsAccuracy).n > 0);
        }
        if (!all) CHECK_EQ(int(e.score()), 0);   // (the whole run's caps rules judge the test's list: not this test's business)
    }
    {   // No cable proof: the one reason the proof is missing.
        Sim m;
        setup(m);
        m.proof = false;
        Engine e(m);
        CHECK_COND(e.start(0, kFamNew | kFamEprTimeout) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.agg(Check::EprKeepAlive).skip == Skip::NoEprProof);
        CHECK_COND(m.max_req_mv <= 5000);
    }
    {   // The proof, but no EPR list answered: no EPR level to stand on.
        Sim m;
        setup(m);
        m.el_answer = nullptr;
        Engine e(m);
        CHECK_COND(e.start(0, kFamNew | kFamEprTimeout) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.agg(Check::EprKeepAlive).skip == Skip::NoEpr);
    }
    {   // The proof and the list, every EPR level over the ceiling.
        Sim m;
        setup(m);
        m.cap = 21000;
        Engine e(m);
        CHECK_COND(e.start(0, kFamNew | kFamEprTimeout) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.agg(Check::EprKeepAlive).skip == Skip::NoEpr);
        CHECK_COND(m.max_req_mv <= 21000);
    }
}

void pps_keepalive_never_times_out() {
    Sim m;
    typical(m);
    m.pps_timeout_ms = 0;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Fail);
    CHECK_EQ(int(e.score()), int(def(Check::PpsKeepAlive).weight));
}

// Baseus Blade H1 bank (2026-12-16): after the PPS timeout's Hard Reset the list comes back without its PPS APDO until the next attach.
// The timeout is judged, the finding kept in its b byte, one re-attach brings the list back and the run goes on to its end.
void pps_withdrawn_after_the_timeout_reattaches_and_goes_on() {
    for (const bool back : {true, false}) {
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool gone = false, restored = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (e.family() == Family::PpsKeepAlive && m.rs == Sim::Rs::Rising && !gone) {
                m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000)});
                gone = true;
            }
            if (gone && back && !restored && m.rd_is_off) { typical(m); restored = true; }
        });
        CHECK_COND(gone);
        check_safe_end(m, e);
        CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);
        CHECK_COND((e.agg(Check::PpsKeepAlive).b & kKaPpsWithdrawn) != 0);
        if (back) {
            CHECK_COND(restored);
            CHECK_COND(e.stop() == Stop::Done);
            CHECK_COND(e.caps_change() == nullptr);
            CHECK_COND(verdict(e, Check::HrSafe0V) == Verdict::Pass);
            CHECK_COND(verdict(e, Check::DetachSafe0V) == Verdict::Pass);
            CHECK_COND(verdict(e, Check::Reattach) == Verdict::Pass);
        } else {   // still gone after the re-attach: the list change stops the run as before
            CHECK_COND(e.stop() == Stop::CapsChanged);
            CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Removed && e.caps_change()->pos == 5);
            CHECK_COND(e.agg(Check::HrSafe0V).skip == Skip::NotReached);
        }
    }
    {   // The same list after the source-side Hard Reset family is no PPS timeout: it stops the run, no re-attach.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool gone = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (e.family() == Family::HardReset && m.rs == Sim::Rs::Rising && !gone) { m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000)}); gone = true; }
        });
        CHECK_COND(gone);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_COND((e.agg(Check::PpsKeepAlive).b & kKaPpsWithdrawn) == 0);
    }
}

void source_reset_mid_walk_is_counted() {
    Sim m;
    typical(m);
    m.src_hr_at = 1500;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Fail);
    CHECK_EQ(e.agg(Check::SourceReset).worst, 1);
    CHECK_COND((e.agg(Check::SourceReset).a & kLossEnded) != 0);
    CHECK_COND((e.agg(Check::SourceReset).a & kLossCut) == 0);   // it announced itself
    CHECK_COND((e.agg(Check::SourceReset).a & kLossPos) != 0);
    // The walk stopped there; the later families still ran.
    CHECK_COND(e.trans().size() < 12);
    CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::HrSafe0V) == Verdict::Pass);
}

// A source that drops an accepted contract with no Hard Reset and comes back (latch-off-low-pps) is a reset nobody announced:
// source_reset counts it, says where, and that the family ended there.
void source_cut_at_a_low_pps_level_is_counted() {
    for (const bool hr : {false, true}) {   // ... and the source's own Hard Reset on its way back is no second count
        Sim m;
        typical(m);
        m.cut_mv = 3400;
        m.cut_hr = hr;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.cuts, 3);   // two resumes, the third ends the family
        CHECK_EQ(int(m.resumes.size()), 2);
        CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Fail);
        const Agg& r = e.agg(Check::SourceReset);
        CHECK_EQ(r.worst, 3);
        CHECK_EQ(int(r.a & kLossPos), 5);
        CHECK_EQ(int(loss_mv(r.a, r.b)), 3300);
        CHECK_COND((r.a & kLossEnded) != 0 && (r.a & kLossCut) != 0);
        // The passes ran from 5 V up: the range claims no bottom under it.
        CHECK_COND(verdict(e, Check::PpsRange) == Verdict::Pass);
        CHECK_EQ(int(e.agg(Check::PpsRange).b), 50);
        CHECK_EQ(e.agg(Check::PpsRange).worst, 11000);
        CHECK_EQ(e.agg(Check::PpsRange).hi, 3300);   // the advertised bottom
        CHECK_COND(verdict(e, Check::PpsKeepAlive) == Verdict::Pass);   // the later families still ran
    }
    {   // Once, inside a pass: resumed, the rest of the pass runs, one count at its level.
        Sim m;
        typical(m);
        m.cut_mv = 3400;
        m.cut_n = 1;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_EQ(e.agg(Check::SourceReset).worst, 1);
        CHECK_COND((e.agg(Check::SourceReset).a & kLossEnded) == 0);
        CHECK_EQ(int(e.agg(Check::PpsRange).b), 33);   // the part under 5 V ran: the output held 3.3 V
    }
    {   // After PS_RDY, at a fixed level of the walk: the level was offered and held, then dropped.
        Sim m;
        typical(m);
        m.cut_pos = 3;
        m.cut_n = 1;
        m.cut_after_ms = 150;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        const Agg& r = e.agg(Check::SourceReset);
        CHECK_EQ(r.worst, 1);
        CHECK_EQ(int(r.a & kLossPos), 3);
        CHECK_EQ(int(loss_mv(r.a, r.b)), 15000);
        CHECK_COND((r.a & kLossEnded) != 0 && (r.a & kLossCut) != 0);
        CHECK_COND(e.trans().size() < 12);
    }
}

// A source back from a cut with another list stops the run on it: the cut that brought the list is still counted.
void a_cut_back_with_another_list_is_counted() {
    Sim m;
    typical(m);
    m.cut_pos = 3;
    m.cut_n = 1;
    m.cut_after_ms = 150;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    bool swapped = false;
    drive(m, e, 3600000, [&](std::uint32_t) {
        if (m.cuts && m.rs == Sim::Rs::Caps && !swapped) { m.list({fixed(5000), fixed(9000)}); swapped = true; }
    });
    CHECK_COND(swapped);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::CapsChanged);
    CHECK_EQ(e.agg(Check::SourceReset).worst, 1);
    CHECK_COND((e.agg(Check::SourceReset).a & kLossCut) != 0);
}

// The same signal with no source coming back is an unplug as much as a latch-off: the run ends as before and counts nothing.
void an_unplug_is_no_source_reset() {
    for (const int after : {0, 100}) {
        Sim m;
        typical(m);
        m.cut_mv = 3400;
        m.cut_pos = 3;
        m.cut_after_ms = after;
        m.never_recover = true;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::NoRecovery);
        CHECK_EQ(e.agg(Check::SourceReset).worst, 0);
        CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Pass);
    }
}

void stops() {
    {   // VBUS far above the level in flight: overvoltage stop.
        Sim m;
        typical(m);
        m.ov_at = 400;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 60000);
        CHECK_COND(e.stop() == Stop::Overvoltage);
        CHECK_COND(e.ov_where().site >= 1 && e.ov_where().site <= 3);   // the guard that fired is recorded, with the VBUS it saw
        CHECK_COND(e.ov_where().vbus_mv > e.ov_where().limit_mv && e.ov_where().limit_mv > 0);
        CHECK_COND(m.finished && m.sil == Silence::Off && !m.rd_is_off && !m.cap_on && m.releases >= 1);
    }
    {   // A load on the output.
        Sim m;
        typical(m);
        m.load_at = 700;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 60000);
        CHECK_COND(e.stop() == Stop::Load);
        CHECK_COND(m.releases >= 1 && !m.cap_on);
    }
    {   // The source never comes back after the K2's Hard Reset (the PPS timeout's reset before it still recovers).
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 3600000, [&](std::uint32_t) { if (e.family() == Family::HardReset) m.never_recover = true; });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::NoRecovery);
        CHECK_COND(verdict(e, Check::HrRecover) == Verdict::Fail);
        CHECK_COND(e.agg(Check::DetachSafe0V).skip == Skip::NotReached);
    }
    {   // An inline link appears mid-run.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 3600000, [&](std::uint32_t t) { if (t == 900) m.inl = true; });
        CHECK_COND(e.stop() == Stop::Inline);
    }
}

void family_selection() {
    // Only the Hard Reset and the detach: no Request above 5 V is ever made, the rest reads "not selected".
    Sim m;
    typical(m);
    Engine e(m);
    const auto bit = [](Family f) { return std::uint8_t(1u << std::uint8_t(f)); };
    CHECK_COND(e.start(0, bit(Family::HardReset) | bit(Family::Detach)) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.trans().size()), 0);
    CHECK_COND(e.agg(Check::AcceptTime).skip == Skip::NotSelected);
    CHECK_COND(e.agg(Check::PpsKeepAlive).skip == Skip::NotSelected);
    CHECK_COND(verdict(e, Check::HrSafe0V) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::DetachSafe0V) == Verdict::Pass);
    CHECK_EQ(m.max_req_mv, 20000);   // the top fixed level the reset is made from
}

// A self-powered K2 runs the walks and skips the families that cut VBUS, with the reason.
void self_powered_run() {
    Sim m;
    typical(m);
    m.self = true;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    for (const Check c : {Check::PpsKeepAlive, Check::HrSafe0V, Check::HrCaps, Check::DetachSafe0V, Check::Reattach, Check::ReattachCaps}) {
        CHECK_COND(verdict(e, c) == Verdict::Skip);
        CHECK_COND(e.agg(c).skip == Skip::SelfPowered);
    }
    CHECK_COND(verdict(e, Check::PdoOrder) != Verdict::Skip);   // the moves ran
    CHECK_EQ(int(e.score()), 0);
}

// Hardware 2026-11-29: Xiaomi 55 W bank, the 6 A vendor spoof on the top port: the full run stopped "VBUS over the limit" before the Hard
// Reset family. A vendor cable raises the 5-11 V PPS to 5 A; the full family sequence must still finish.
void vendor_cable_full_run() {
    for (const std::uint16_t cmv : {std::uint16_t(20000), std::uint16_t(50000)}) {
        for (const bool proof : {false, true}) {
            Sim m;
            m.list({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 20000)});
            m.cb = {kCableVendor, 6000, cmv};
            m.proof = proof;
            m.cable5 = true;
            m.pps_timeout_ms = 13900;
            Engine e(m);
            CHECK_COND(e.start(0) == StartResult::Ok);
            drive(m, e);
            if (e.stop() != Stop::Done) std::printf("  vendor cable %u mV proof %d: stop=%s\n", unsigned(cmv), int(proof), stop_name(e.stop()));
            CHECK_COND(e.stop() == Stop::Done);
            check_safe_end(m, e);
        }
    }
    {   // the run that read "cable: unset": no cable choice, the armed spoof is the only cable fact
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 20000)});
        m.cable5 = true;
        m.pps_timeout_ms = 13900;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        check_safe_end(m, e);
    }
}

void start_refusals() {
    Sim a;
    typical(a);
    a.self = true;
    CHECK_COND(Engine(a).start(0) == StartResult::Ok);   // a self-powered K2 runs now (user, 2026-11-29); the VBUS cutters are skipped
    Sim b;
    typical(b);
    b.inl = true;
    CHECK_COND(Engine(b).start(0) == StartResult::Inline);
    Sim c;
    CHECK_COND(Engine(c).start(0) == StartResult::NoCaps);
    Sim d;
    typical(d);
    Engine e(d);
    CHECK_COND(e.start(0) == StartResult::Ok);
    CHECK_COND(e.start(1) == StartResult::Running);
}

// A Source_Capabilities read out of the FUSB302 FIFO before its last byte arrived decodes to PDOs no source offers (UGREEN Nexode Air
// 65 W, 2026-11-28: a 0-2 V AVS, a 40.9 V fixed object in the SPR list, 0 A). The run plans and judges from the list only when it is
// sane (see the settle window below).
pd::Pdo raw_pdo(std::uint32_t raw) { return pd::decode_pdo(raw); }
const pd::Pdo kBadAvs = raw_pdo(0xD0000000u | (20u << 17) | 90u), kBadFixed = raw_pdo(818u << 10);

// The run's list is the one the source's list settled on (kCapsSettleMs unchanged); lists inside the window are normal. After it a list that
// differs (a level, less current, an object added or gone, a corrupt one) ends the run: the old and the new list, and where, are kept.
const std::initializer_list<pd::Pdo> kList6 = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), pps(3300, 16000)};
const std::initializer_list<pd::Pdo> kList7 = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), pps(3300, 16000), avs(9000, 20000)};

void caps_guard() {
    {   // A corrupt list at START: refused, nothing planned or asked.
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), kBadAvs, kBadFixed});
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::BadCaps);
        CHECK_COND(!e.running());
        CHECK_EQ(m.cev_count(CapsEv::Refused), 1);
        CHECK_EQ(m.requests, 0);
        m.list({fixed(5000), fixed(9000)});   // the same source's next, clean announce
        CHECK_COND(e.start(1) == StartResult::Ok);
    }
    int levels7 = 0;
    {   // The reference: the 7-object list from the start.
        Sim m;
        m.list(kList7);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        levels7 = int(e.levels().n_prog);
        CHECK_COND(levels7 >= 3);
        CHECK_COND(e.caps_change() == nullptr);
        CHECK_EQ(int(m.settles.size()) >= 1, 1);
    }
    {   // UGREEN: six objects, the seventh (AVS) about 390 ms after START, inside the window: planned on the seven, completes.
        Sim m;
        m.list(kList6);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t == 390) { CHECK_EQ(m.requests, 0); m.list(kList7); ++m.s.caps_rx; swapped = true; }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(e.caps_change() == nullptr);
        CHECK_EQ(int(e.levels().n_prog), levels7);
        CHECK_EQ(int(m.settles[0].first), 1);
        CHECK_COND(m.settles[0].second >= 380 && m.settles[0].second <= 400);
    }
    {   // The same around the Detach family's re-attach: the first list of the re-attach has six objects, the seventh follows 400 ms later;
        // the settled list is the run's (seven), so the run goes on.
        Sim m;
        m.list(kList6);
        Engine e(m);
        CHECK_COND(e.start(0, kFamAll) == StartResult::Ok);
        std::uint32_t t_caps = 0;
        bool swapped = false, six_sent = false;
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t == 390) { m.list(kList7); ++m.s.caps_rx; }
            if (e.family() == Family::Detach && !six_sent && (m.rs == Sim::Rs::Dark || m.rs == Sim::Rs::Rising)) m.list(kList6);
            if (e.family() == Family::Detach && m.rs == Sim::Rs::Caps && !t_caps) { t_caps = t; six_sent = true; }
            if (t_caps && !swapped && t >= t_caps + 400) { m.list(kList7); ++m.s.caps_rx; swapped = true; }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(e.caps_change() == nullptr);
    }
    {   // The K2's own vendor chain moves the list after a re-attach (Anker Nano Neo, hardware 2026-12-19): the first list of the attach has the
        // AVS the run's list lacks, the chain runs from ~220 ms after PS_RDY, and the source re-announces the run's list as it ends. The window
        // stays open while the chain runs, and the list that holds kCapsSettleMs after it is the one compared: the run goes on.
        for (const bool gated : {false, true}) {
            Sim m;
            m.list(kList6);
            Engine e(m);
            CHECK_COND(e.start(0, kFamAll) == StartResult::Ok);
            std::uint32_t t_caps = 0;
            bool pre = false, post = false;
            drive(m, e, 3600000, [&](std::uint32_t t) {
                if (e.family() == Family::Detach && !pre && (m.rs == Sim::Rs::Dark || m.rs == Sim::Rs::Rising)) m.list(kList7);
                if (e.family() == Family::Detach && m.rs == Sim::Rs::Caps && !t_caps) { t_caps = t; pre = true; }
                if (!t_caps) return;
                if (gated) m.busy = t >= t_caps + 220 && t < t_caps + 1300;
                if (!post && t >= t_caps + 1100) { m.list(kList6); ++m.s.caps_rx; post = true; }
            });
            check_safe_end(m, e);
            if (gated) {
                CHECK_COND(e.stop() == Stop::Done);
                CHECK_COND(e.caps_change() == nullptr);
                CHECK_COND(m.busy_ms >= 1000);
            } else {   // the old behaviour, kept without the chain: the window closed on the first list
                CHECK_COND(e.stop() == Stop::CapsChanged);
                CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Added);
            }
        }
    }
    {   // After a Hard Reset the settled list has an object the run's list has not: stop, "PDO added", old and new recorded.
        Sim m;
        m.list(kList6);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (e.family() == Family::HardReset && m.rs == Sim::Rs::Rising && !swapped) { m.list(kList7); swapped = true; }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        const CapsChange* c = e.caps_change();
        CHECK_COND(c != nullptr);
        if (c) {
            CHECK_COND(c->why == ChgWhy::Added);
            CHECK_EQ(int(c->pos), 7);
            CHECK_EQ(int(c->family), int(Family::HardReset));
            CHECK_EQ(c->old_raw[6], 0u);
            CHECK_EQ(c->new_raw[6], kList7.begin()[6].raw);
            CHECK_EQ(c->old_raw[2], kList6.begin()[2].raw);
            CHECK_COND(c->at_ms > 0);
        }
    }
    {   // A level moved after the window (an object's voltage): stop, with the old and the new object and where.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (m.requests >= 2 && !swapped) { m.list({fixed(5000), fixed(9000), fixed(12000), fixed(20000), pps(3300, 11000)}); ++m.s.caps_rx; swapped = true; }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        const CapsChange* c = e.caps_change();
        CHECK_COND(c != nullptr);
        if (c) {
            CHECK_COND(c->why == ChgWhy::Voltage);
            CHECK_EQ(int(c->pos), 3);
            CHECK_EQ(c->old_raw[2], fixed(15000).raw);
            CHECK_EQ(c->new_raw[2], fixed(12000).raw);
            CHECK_COND(!c->epr);
            CHECK_COND(c->at_ms > 1000);
        }
    }
    for (const int why : {0, 1}) {   // An object gone / one added mid-run
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (m.requests >= 2 && !swapped) {
                if (why == 0) m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000)});
                else m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), avs(9000, 20000)});
                ++m.s.caps_rx;
                swapped = true;
            }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_COND(e.caps_change() && e.caps_change()->why == (why == 0 ? ChgWhy::Removed : ChgWhy::Added));
        CHECK_COND(e.caps_change() && e.caps_change()->pos == (why == 0 ? 5 : 6));
    }
    for (const unsigned ma10 : {200u, 400u}) {   // less current stops the run, more (the Xiaomi 3 -> 5 A, same voltages) goes on silently
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (m.requests >= 2 && !swapped) {
                typical(m);
                m.c.pdos[1].max_ma = static_cast<std::uint16_t>(ma10 * 10);
                m.c.pdos[1].raw = (m.c.pdos[1].raw & ~0x3FFu) | ma10;
                ++m.s.caps_rx;
                swapped = true;
            }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        if (ma10 < 300) {
            CHECK_COND(e.stop() == Stop::CapsChanged);
            CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Less && e.caps_change()->pos == 2);
        } else {
            CHECK_COND(e.stop() == Stop::Done);
            CHECK_COND(e.caps_change() == nullptr);
        }
    }
    {   // The same list sent again mid-run (the counter moves, the objects do not): nothing.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (m.requests >= 2 && !swapped) { ++m.s.caps_rx; swapped = true; }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
    }
    {   // A corrupt list that stays: the settled list is corrupt, stop before any request, the bad list is the new one.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t == 2) { m.list({fixed(5000), fixed(9000), kBadAvs, kBadFixed}); ++m.s.caps_rx; }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_EQ(m.requests, 0);
        const CapsChange* c = e.caps_change();
        CHECK_COND(c != nullptr);
        if (c) {
            CHECK_COND(c->why == ChgWhy::Corrupt);
            CHECK_COND(c->fault != 0 && c->pos == 3);
            CHECK_EQ(c->new_raw[2], kBadAvs.raw);
            CHECK_EQ(c->old_raw[2], fixed(15000).raw);
        }
    }
    {   // A corrupt list that a clean one replaces inside the window is normal.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t == 100) { m.list({fixed(5000), fixed(9000), kBadAvs, kBadFixed}); ++m.s.caps_rx; }
            if (t == 400) { typical(m); ++m.s.caps_rx; }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(int(m.settles[0].first), 2);
    }
    {   // A corrupt list mid-run.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (m.requests >= 2 && !swapped) { m.list({fixed(5000), fixed(9000), kBadAvs, kBadFixed}); ++m.s.caps_rx; swapped = true; }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Corrupt);
    }
    {   // A list that never settles (it changes every 300 ms): stopped when the cap is reached, no request sent.
        Sim m;
        m.list(kList6);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool odd = false;
        const std::uint32_t end = drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t % 300 == 0) { m.list(odd ? kList6 : kList7); odd = !odd; ++m.s.caps_rx; }
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_EQ(m.requests, 0);
        CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::NeverSettled);
        CHECK_COND(end >= kCapsSettleMaxMs && end < kCapsSettleMaxMs + 1000);
    }
    {   // Findings are made on the settled list: the PDO order is judged on the list that replaced the first (bad -> good, good -> bad).
        for (const int mode : {0, 1}) {
            Sim m;
            const std::initializer_list<pd::Pdo> good = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)};
            const std::initializer_list<pd::Pdo> bad = {fixed(5000), fixed(15000), fixed(9000), fixed(20000), pps(3300, 11000)};   // 15 V before 9 V
            m.list(mode == 0 ? bad : good);
            Engine e(m);
            CHECK_COND(e.start(0) == StartResult::Ok);
            bool swapped = false;
            drive(m, e, 3600000, [&](std::uint32_t t) {
                if (t == 2 && !swapped) { CHECK_EQ(m.requests, 0); m.list(mode == 0 ? good : bad); ++m.s.caps_rx; swapped = true; }
            });
            CHECK_COND(swapped);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::Done);
            CHECK_COND(verdict(e, Check::PdoOrder) == (mode == 1 ? Verdict::Fail : Verdict::Pass));
        }
    }
    {   // A list that changes while the SCEDB is awaited (Get_Source_Cap_Extended unanswered once): planned on the latest.
        Sim m;
        typical(m);
        m.c.spec_rev = 2; m.sce_can = true; m.sce_answer_w = 65; m.sce_lose = 1;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (t == 2 && !swapped) {
                CHECK_EQ(m.requests, 0);
                m.list({fixed(5000), fixed(9000)});
                m.c.spec_rev = 2; m.sce_can = true; m.sce_answer_w = 65; m.sce_lose = 1;
                ++m.s.caps_rx;
                swapped = true;
            }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(m.max_req_mv <= 9000);
    }
    {   // The Hard Reset family's re-announce comes back corrupt (the Xiaomi 55 W bank stopped "VBUS over the limit" there, 2026-11-29):
        // a stop on the list, never a limit derived from it.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        bool swapped = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            if (e.family() == Family::HardReset && m.rs == Sim::Rs::Caps && !swapped) { m.list({fixed(5000), fixed(9000), kBadAvs, kBadFixed}); swapped = true; }
        });
        CHECK_COND(swapped);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::CapsChanged);
        CHECK_COND(e.stop() != Stop::Overvoltage);
        CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Corrupt);
    }
    for (const bool at_start : {false, true}) {   // A corrupt EPR list (a store of its own: the SPR counter never moves for it): refused at START, else stops the run.
        Sim m;
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)});
        m.c.spec_rev = 2;
        m.proof = true;
        pd::SourceCaps el = m.c;
        for (std::size_t i = el.num_pdos; i < 7; ++i) el.pdos[i] = pd::decode_pdo(0);
        el.num_pdos = 7;
        el.pdos[el.num_pdos++] = pd::decode_pdo((28000u / 50) << 10 | 300u);
        el.pdos[el.num_pdos++] = pd::decode_pdo(0xD0000000u | (20u << 17) | 90u);   // an EPR AVS from 0 V
        el.epr = true;
        m.el = &el;
        Engine e(m);
        if (at_start) {
            CHECK_COND(e.start(0) == StartResult::BadCaps);
            CHECK_EQ(m.cev_count(CapsEv::Refused), 1);
            CHECK_EQ(m.requests, 0);
        } else {
            m.el = nullptr;   // not heard at START: it arrives during the run
            CHECK_COND(e.start(0, kFamAll & ~kFamEprAvs) == StartResult::Ok);
            m.el_answer = &el;
            drive(m, e, 3600000);
            CHECK_COND(m.el != nullptr);   // the engine asked for it itself
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::CapsChanged);
            CHECK_COND(e.caps_change() && e.caps_change()->why == ChgWhy::Corrupt && e.caps_change()->epr);
        }
    }
    {   // A clean run: one window at START (no list heard in it), no change record.
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.cev.size(), std::size_t(0));
        CHECK_COND(e.caps_change() == nullptr);
        CHECK_COND(!m.settles.empty() && m.settles[0].first == 0);
    }
}

void cancel_anywhere_ends_safe() {
    // Cancel every 700 ms of a clean run (every 4.3 s on the quick gate), each time on a fresh run.
    Sim probe;
    typical(probe);
    Engine pe(probe);
    pe.start(0);
    const std::uint32_t len = drive(probe, pe);
    int checked = 0;
    for (std::uint32_t at = 50; at < len; at += full_gate() ? 700 : 4300) {
        Sim m;
        typical(m);
        Engine e(m);
        e.start(0);
        drive(m, e, 3600000, [&](std::uint32_t t) { if (t == at) e.cancel(); });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Cancelled);
        ++checked;
    }
    CHECK_COND(checked > (full_gate() ? 50 : 8));
    // The short windows a stride can step over: the detach gap, the keep-alive silences, the Hard Reset's dark time.
    enum class Where { RdOff, PpsSilence, EprSilence, Dark };
    for (const Where w : {Where::RdOff, Where::PpsSilence, Where::EprSilence, Where::Dark}) {
        for (const std::uint32_t d : {0u, 50u, 300u, 3000u}) {
            if (w == Where::RdOff && d == 3000) continue;   // the detach is the last family: the run is over by then
            Sim m;
            m.list({fixed(5000, true), fixed(9000), fixed(20000), pps(3300, 11000)});
            m.c.pdos[7] = fixed(28000);
            m.c.num_pdos = 8;
            m.proof = true;
            Engine e(m);
            e.start(0);
            std::uint32_t seen = 0;
            drive(m, e, 3600000, [&](std::uint32_t t) {
                const bool in = w == Where::RdOff ? m.rd_is_off
                              : w == Where::PpsSilence ? m.sil == Silence::Pps
                              : w == Where::EprSilence ? m.sil == Silence::Epr
                              : m.rs == Sim::Rs::Dark;
                if (in && !seen) seen = t;
                if (seen && t == seen + d) e.cancel();
            });
            CHECK_COND(seen != 0);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::Cancelled);
            if (e.stop() != Stop::Cancelled) std::printf("  where=%d d=%u stop=%s\n", int(w), unsigned(d), stop_name(e.stop()));
        }
    }
}

// A source that drains slowly after the detach and comes back late: both are over the Type-C limits (tSRCDisconnect + tVBUSOFF, 670 ms;
// tCCDebounce + tBulkDischarge + tVBUSON, 750 ms from 20 V): two verified fails, their weights in the score.
void slow_detach_fails_the_type_c_limits() {
    Sim m;
    typical(m);
    m.bleed = 20;          // 20 V at 20 mV/ms: about 960 ms to vSafe0V
    m.reattach_ms = 6000;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(e.timers().det_off_ms >= 900);
    CHECK_COND(e.agg(Check::DetachSafe0V).fails == 1);
    CHECK_COND(e.agg(Check::Reattach).fails == 1);
    CHECK_COND(verdict(e, Check::DetachSafe0V) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::Reattach) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::ReattachCaps) == Verdict::Pass);
    CHECK_EQ(int(e.score()), int(def(Check::DetachSafe0V).weight + def(Check::Reattach).weight));
}

// Get_PPS_Status answers: a refusal (it is required of a PPS source), silence, OMF set at no load, a voltage 10 % off. Each is a verified
// fail with its fault bit; the answer time is timed only when an answer came.
void pps_status_answers() {
    const struct { int mode; std::int32_t bits; } cases[] = {{1, kPsNotSupported}, {2, kPsNoAnswer}, {3, kPsOmf}, {4, kPsVoltage}};
    for (const auto& k : cases) {
        Sim m;
        m.list({fixed(5000), pps(3300, 5900)});
        m.pps_status_mode = k.mode;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(verdict(e, Check::PpsStatus) == Verdict::Fail);
        CHECK_EQ(e.agg(Check::PpsStatus).worst, k.bits);
        CHECK_EQ(int(e.agg(Check::PpsStatus).n), 14);   // 3.3-5.9 V: seven passes (split at 5 V)
        CHECK_EQ(int(e.agg(Check::PpsStatus).fails), 14);
        CHECK_EQ(int(e.passes()[0].status), int(k.bits));
        CHECK_EQ(int(e.agg(Check::PpsStatusTime).n), k.mode == 2 ? 0 : 14);
        CHECK_EQ(int(e.score()), int(def(Check::PpsStatus).weight));   // 14 of 14, under 20 measurements: the weight once
    }
    // The pure judgement: 0xFFFF / 0xFF are "not supported" fields, PTF 1 is normal, +-3 % rounded to 20 mV.
    CHECK_EQ(pps_status_faults(pd::PpsAsk::Got, 0xFFFF, 0xFF, 0x02, 5000), 0);
    CHECK_EQ(pps_status_faults(pd::PpsAsk::Got, 5160 / 20, 3, 0x00, 5000), 0);       // +160 mV: 3 % of 5 V is 150, rounded to 160
    CHECK_EQ(pps_status_faults(pd::PpsAsk::Got, 5180 / 20, 4, 0x01, 5000), kPsVoltage | kPsCurrent | kPsFlags);
    CHECK_EQ(pps_status_faults(pd::PpsAsk::Got, 250, 0, 0x06, 5000), kPsFlags);       // PTF 3
}

// A step up that overshoots its level by 300 mV for 10 ms: beyond vPpsNew + vPpsValid on the low levels (5 % of 3.3 V is 165 mV),
// inside it above 8 V; back inside vPpsNew well within tPpsTransient.
// pps-dropout-below-16v5: a level reached cleanly that collapses ~56 ms after its PS_RDY and snaps back high is flagged on the
// crossing step by the checks that watch the level after the PS_RDY; a source without the dip passes them.
void pps_dropout_after_ps_rdy_is_flagged() {
    for (const bool dip : {false, true}) {
        Sim m;
        m.list({fixed(5000), pps(5000, 21000)});
        if (dip) m.dip_at_mv = 16500;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        for (const Check c : {Check::PpsStable, Check::PpsOvershoot, Check::PpsToggle})
            CHECK_COND(verdict(e, c) == (dip ? Verdict::Fail : Verdict::Pass));
        CHECK_COND(e.agg(Check::PpsStable).worst >= (dip ? 800 : 0));   // the 15 ms fall at 60 mV/ms, against the level
        CHECK_COND(verdict(e, Check::PpsAccuracy) == Verdict::Pass);     // the level itself is right
        if (dip) std::printf("  dropout under 16.5 V: pps_stable %u fails, worst %d mV\n", unsigned(e.agg(Check::PpsStable).fails),
                             int(e.agg(Check::PpsStable).worst));
    }
}

void pps_overshoot_fails_low_levels() {
    Sim m;
    m.list({fixed(5000), pps(3300, 11000)});
    m.pps_overshoot_mv = 300;
    m.pps_overshoot_ms = 10;
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsOvershoot) == Verdict::Fail);
    CHECK_COND(e.agg(Check::PpsOvershoot).fails > 0);
    CHECK_COND(verdict(e, Check::PpsTransient) == Verdict::Pass);
    CHECK_COND(e.agg(Check::PpsTransient).worst > 0);
    CHECK_COND(verdict(e, Check::PpsAccuracy) == Verdict::Pass);
}

// An unloaded source that falls at 20 mV/ms: the down slam (7.7 V) takes 390 ms, past tPpsSrcTransLarge, and a 500 mV step down
// 30 ms, past tPpsSrcTransSmall; the run waits for each level before the next move, so the later moves stay clean.
// An unloaded PPS output falling at 6 V/s: the 11 -> 3.3 V slam misses its band inside the capture and the next move waits for VBUS
// (go()). The overvoltage guard keeps the old level (11 V) while VBUS comes down, so the run ends Done, the whole stage too. A
// genuine overshoot above the old level on the way down still stops at once; an output that never comes down stops once the
// bounded fall hold (kSettleMaxMs) has run out.
void baseus140(Sim& m);
void slow_pps_fall_keeps_the_old_guard() {
    for (const bool all : {false, true}) {
        Sim m;
        if (all) typical(m); else m.list({fixed(5000), pps(3300, 11000)});
        m.fall = 6;
        m.early_psrdy_ms = 20;   // the source's PS_RDY once its converter is set, VBUS still on its way (the contract moves first)
        Engine e(m);
        CHECK_COND(e.start(0, all ? 0xFF : bit(Family::Pps)) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        if (e.stop() != Stop::Done) std::printf("  slow fall (%s): stop=%d t=%u\n", all ? "all" : "pps", int(e.stop()), unsigned(m.t));
    }
    {   // the same 6 V/s fall on a real EPR list, every family, the EPR AVS window too
        Sim m;
        baseus140(m);
        m.fall = 6;
        m.early_psrdy_ms = 20;
        Engine e(m);
        CHECK_COND(e.start(0, 0xFF, kOptEprAvs) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        if (e.stop() != Stop::Done) std::printf("  slow fall (epr avs): stop=%d t=%u\n", int(e.stop()), unsigned(m.t));
    }
    // After the 11 -> 3.3 V contract, VBUS still near 11 V: (0) it jumps to 14 V, above 11 V + 10 % + 1 V: stopped within the guard's
    // polls; (1) it stays flat there: the window reads it settled off its level, the next step's guard stops it; (2) it falls at 1 V/s
    // (never settled in the window) and stalls in the Settle that follows: the old level is held for kSettleMaxMs, then stopped.
    for (const int kind : {0, 1, 2}) {
        Sim m;
        m.list({fixed(5000), pps(3300, 11000)});
        m.fall = 6;
        m.early_psrdy_ms = 20;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
        std::uint32_t at = 0, stopped = 0;
        drive(m, e, 3600000, [&](std::uint32_t t) {
            if (!at && m.s.pos == 2 && m.s.mv == 3300 && m.v > 9000) {
                at = t;
                if (kind == 0) m.v = m.vt = 14000;
                if (kind == 1) m.vt = m.v;
                if (kind == 2) m.rate = 1;
            }
            if (at && !stopped && e.stop() != Stop::None) stopped = t;
            if (kind == 2 && at && !stopped && t - at > 1000) m.ramp_at = t + 2;   // stalled until the stop (the restore then falls)
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Overvoltage);
        CHECK_COND(at != 0);
        const std::uint32_t after_ms = stopped - at;
        if (kind == 0) CHECK_COND(after_ms <= 5);
        if (kind == 1) CHECK_COND(after_ms > 5 && after_ms <= kPostLargeUs / 1000 + 500);
        if (kind == 2) CHECK_COND(after_ms > kSettleMaxMs && after_ms <= kSettleMaxMs + 2000);
        CHECK_COND(e.ov_where().site != 0 && e.ov_where().vbus_mv > e.ov_where().limit_mv);
        CHECK_COND(kind != 2 || e.ov_where().site == 3);
        std::printf("  fall guard (%d): stop=%d %u ms after\n", kind, int(e.stop()), unsigned(after_ms));
    }
}

void slow_pps_fall_fails_the_band() {
    Sim m;
    m.list({fixed(5000), pps(3300, 11000)});
    m.fall = 20;
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(verdict(e, Check::PpsBand) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
    CHECK_COND(verdict(e, Check::PpsAccuracy) == Verdict::Pass);
    const PassRec& slam = e.passes()[3];
    CHECK_EQ(int(slam.band_fails), 1);                   // the way down: 7.535 V to the top of vPpsNew (3465 mV), 377 ms + 5
    CHECK_COND(slam.band_100us >= 3800 && slam.band_100us <= 3850);
    // A 500 mV step down enters vPpsNew (+-5 %) after at most 335 mV of the fall (22 ms): in band in time, but PS_RDY comes 10 ms after
    // the level, 40 ms after the Accept: inside tSrcTransReq (the USB-IF source test's limit), past tPpsSrcTransSmall (the spec figure):
    // a note on every such step (the 200 mV last step is 25 ms, on the limit).
    CHECK_EQ(int(e.passes()[2].band_fails), 0);
    CHECK_EQ(int(e.passes()[2].psrdy_fails), 0);
    CHECK_EQ(int(e.agg(Check::PpsRdySpec).fails), 15);
    CHECK_EQ(int(e.passes()[1].band_fails), 0);          // 100 mV down: 10 ms
    CHECK_EQ(int(e.agg(Check::PpsPsRdy).fails), 1);     // only the down slam's (399 ms, past tPpsSrcTransLarge + 2 ms)
    CHECK_EQ(int(e.agg(Check::PpsPsRdy).hi), 277000);
    CHECK_COND(verdict(e, Check::PpsPsRdy) == Verdict::Fail);
    CHECK_COND(verdict(e, Check::PpsRdySpec) == Verdict::Unverified);
}

// An SPR AVS APDO beside the PPS one: the AVS window (9-20 V) is swept at 100 / 500 / 1000 mV and slammed, against tAvsSrcTransSmall /
// the large-step 325 ms, vAvsNew and vAvsValid; no Get_PPS_Status for it. The caps note says both kinds are there.
// PS_RDY is stamped when its frame has been received, so the reading carries the frame's own wire time (pd_spec_timing.hpp
// kPsRdyWireOverheadMs, 2 ms). A PPS step up to vPpsSmallStep is judged as the USB-IF source test judges it: tSrcTransReq + 2 ms (327 ms,
// CTS TEST.PD.PS.SRC.2 #2). Past the spec figure (tPpsSrcTransSmall + 2 ms, 27 ms) it is a note (PpsRdySpec: counted, no penalty).
// A large step (the slams) keeps tPpsSrcTransLarge + 2 ms (277 ms). 26 ms: pass, no note; 30 ms: pass + a note on every small step;
// 280 ms: the small steps pass with a note, the slams fail; 330 ms: every step fails (the small ones stay in the note's count).
void pps_ps_rdy_wire_allowance() {
    for (const int at : {26, 30, 280, 310, 330}) {   // 310: past the small step's capture window (kPostStepUs)
        Sim m;
        m.list({fixed(5000), pps(3300, 11000)});
        m.early_psrdy_ms = at;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        const Agg& rdy = e.agg(Check::PpsPsRdy);
        const Agg& note = e.agg(Check::PpsRdySpec);
        const int small = int(e.passes()[0].steps) + int(e.passes()[1].steps) + int(e.passes()[2].steps);   // the 20, 100 and 500 mV passes
        CHECK_EQ(int(note.n), small);
        CHECK_EQ(int(note.hi), 27000);
        CHECK_EQ(int(note.fails), at > 27 ? small : 0);   // a step past 327 ms fails P60 and stays in the note's count
        CHECK_COND(verdict(e, Check::PpsRdySpec) == (at > 27 ? Verdict::Unverified : Verdict::Pass));
        CHECK_EQ(int(note.worst), at * 1000);
        CHECK_EQ(int(e.passes()[1].psrdy_fails), at > 327 ? int(e.passes()[1].steps) : 0);
        CHECK_EQ(int(e.passes()[3].psrdy_fails), at > 277 ? 2 : 0);              // the slam pass, up and down
        CHECK_COND(verdict(e, Check::PpsPsRdy) == (at > 277 ? Verdict::Fail : Verdict::Pass));
        if (at == 280) CHECK_EQ(int(rdy.hi), 277000);                             // the worst is a slam's
        static unsigned clean = 0;                                                // the note adds no penalty
        if (at == 26) clean = e.score();
        if (at == 30) CHECK_EQ(int(e.score()), int(clean));
        if (at == 330) CHECK_EQ(int(rdy.fails), small + 2);
        std::printf("  pps ps_rdy %d ms: P60 %s %u/%u, P61 %u/%u, score %u\n", at, verdict_name(verdict(e, Check::PpsPsRdy)), unsigned(rdy.fails),
                    unsigned(rdy.n), unsigned(note.fails), unsigned(note.n), unsigned(e.score()));
    }
}

// USB PD R3.3 3.2.5.2 item 2: PPS without the SPR AVS APDO. Asked with one Get_Revision; fails only from a reported R3.3 whose list came
// after the K2's Sink_Capabilities_Extended (3.2.4 item 3c), a note before it (the AVS may be deferred) and nothing below R3.3.
void pps_without_avs_on_r33() {
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    struct Case { pd::Revision answer; bool skedb; Verdict v; std::int32_t bits; };
    for (const Case& k : {Case{rev(3, 3), true, Verdict::Fail, 4}, Case{rev(3, 3), false, Verdict::Unverified, 8},
                          Case{rev(3, 2), true, Verdict::Pass, 0}, Case{pd::Revision{}, true, Verdict::Pass, 0}}) {
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 21000)});
        m.c.spec_rev = 2;
        m.rev_answer = k.answer;
        m.skedb = k.skedb;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        CHECK_COND(e.caps_note() == CapsNote::PpsNoAvs);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 1);   // the caps note alone asks
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Pass);
        CHECK_COND(verdict(e, Check::PdpPps) == k.v);
        CHECK_EQ(e.agg(Check::PdpPps).worst, k.bits);
        CHECK_EQ(int(e.score()), k.v == Verdict::Fail ? int(def(Check::PdpPps).weight) : 0);
    }
}

// USB PD R3.3 6.5.18: a live EPR list with no EPR object (a 100 W EPR source at 20 V) asks the revision; in order from R3.3, an EPR
// layout fail below it.
void bare_epr_list_on_r33() {
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    for (const bool r33 : {true, false}) {
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000)});
        m.c.spec_rev = 2;
        m.c.epr = true;
        m.rev_answer = r33 ? rev(3, 3) : rev(3, 2);
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 1);
        CHECK_COND(verdict(e, Check::PdoOrder) == (r33 ? Verdict::Pass : Verdict::Fail));
        CHECK_EQ(e.agg(Check::PdoOrder).worst, r33 ? 0 : kOrdEpr);
    }
}

// USB PD R3.2 3.2.2 item 2a, 3.2.3 item 4a: a 100 W source whose every offer is 3 A, on a cable with no 5 A e-marker (none read, or a 3 A
// one), has a Present PDP of 60 W: the EPR list's 20 V 5 A is not due. A 5 A e-marker brings it back. The 9 V Prog bar (Table 3.4, on the
// Max PDP) is the revision's: a fail on R3.2 either way.
void caps_on_a_cable_that_stops_at_3a() {
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    for (const bool c5 : {false, true}) {
        Sim m;
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)});
        m.c.spec_rev = 2;
        // The EPR list a source on a 3 A cable can send: the SPR objects, zero fill to 7, 28 V at 3 A, an EPR AVS of 100 W (in order on R3.2).
        pd::SourceCaps el = m.c;
        for (std::size_t i = el.num_pdos; i < 7; ++i) el.pdos[i] = pd::decode_pdo(0);
        el.num_pdos = 7;
        el.pdos[el.num_pdos++] = pd::decode_pdo((28000u / 50) << 10 | 300u);
        el.pdos[el.num_pdos++] = pd::decode_pdo(0xD0000000u | (28000u / 100) << 17 | (15000u / 100) << 8 | 100u);
        el.epr = true;
        m.el = &el;
        m.rmdo = rev(3, 2);
        m.pdp_w = m.epr_pdp_w = 100;
        m.cable5 = c5;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(verdict(e, Check::PdpPps) == (c5 ? Verdict::Fail : Verdict::Unverified));   // the 9 V Prog is a note
        CHECK_EQ(e.agg(Check::PdpPps).worst, c5 ? 32 | 2 | 128 : 32);   // with 5 A, R3.0 / R3.1 wanted the barred Prog at 5 A (a note on R3.2)
        CHECK_COND(verdict(e, Check::PdpEpr) == (c5 ? Verdict::Fail : Verdict::Pass));
        CHECK_EQ(e.agg(Check::PdpEpr).worst, c5 ? 2 | 8 : 0);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Pass);
        CHECK_EQ(int(e.agg(Check::PdoOrder).b), 0x32);   // a pass carries the revision the verdicts were judged on
    }
}

// The soak of 2026-12-19 (Baseus 140W, cable off): pdp_epr read "skip (no EPR)" or "unverified" by what an earlier command left on the
// attach (a pd rescan heard the EPR list). The verdict must not depend on that: same source, same cable, list held or not.
void pdp_epr_not_from_an_earlier_command() {
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    pd::SourceCaps el{};
    Agg agg[2]{};
    Verdict caps[2][5]{};   // pdo_order and the four caps rules: the list feeds the order and the revision claim too
    std::uint32_t score[2]{};    for (const bool held : {false, true}) {
        Sim m;
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)});
        m.c.spec_rev = 2;
        el = m.c;
        for (std::size_t i = el.num_pdos; i < 7; ++i) el.pdos[i] = pd::decode_pdo(0);
        el.num_pdos = 7;
        el.pdos[el.num_pdos++] = pd::decode_pdo((28000u / 50) << 10 | 500u);
        el.pdos[el.num_pdos++] = pd::decode_pdo(0xD0000000u | (28000u / 100) << 17 | (15000u / 100) << 8 | 140u);
        el.epr = true;
        m.el = held ? &el : nullptr;   // held: a pd rescan before the run heard the list on this attach
        m.el_answer = &el;             // the source answers EPR_Get_Source_Cap either way
        m.rmdo = rev(3, 2);
        m.pdp_w = 100;
        m.epr_pdp_w = 140;
        m.proof = false;               // cable off, nothing read
        m.cb = {kCableOff, 0, 0};
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        agg[held] = e.agg(Check::PdpEpr);
        const Check cc[5] = {Check::PdoOrder, Check::PdpFixed, Check::PdpAvs, Check::PdpPps, Check::PdpEpr};
        for (int k = 0; k < 5; ++k) caps[held][k] = verdict(e, cc[k]);
        score[held] = e.score();    }
    CHECK_COND(verdict(Check::PdpEpr, agg[0]) == verdict(Check::PdpEpr, agg[1]));
    CHECK_COND(agg[0].skip == agg[1].skip);
    CHECK_EQ(agg[0].worst, agg[1].worst);
    CHECK_EQ(score[0], score[1]);
    for (int k = 0; k < 5; ++k) CHECK_COND(caps[0][k] == caps[1][k]);
    CHECK_COND(verdict(Check::PdpEpr, agg[0]) == Verdict::Unverified);   // the run asked for the list itself: 28 V 5 A on an unread cable
    CHECK_EQ(agg[0].worst & 256u, 256u);
}

// The PDO order (USB PD R3.2 6.4.1.1): AVS after PPS fails only on a source that reports R3.2 or later, asked with one Get_Revision
// before the first family when no RMDO was heard; with R3.1 or no answer it is a note (Unverified, no penalty).
void pdo_order_on_the_source_revision() {
    const auto sbs = [](Sim& m) {
        m.list({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000), pps(5000, 11000), avs(9000, 20000)});
        m.c.spec_rev = 2;
    };
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    {   // R3.2: asked once, before any Request; a fail with its weight
        Sim m;
        sbs(m);
        m.rev_answer = rev(3, 2);
        m.rev_busy = 3;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.rev_asks, 1);
        CHECK_EQ(m.rev_ask_reqs, 0);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Fail);
        CHECK_EQ(e.agg(Check::PdoOrder).worst, kOrdAvsPps);
        CHECK_EQ(int(e.agg(Check::PdoOrder).a), 7);
        CHECK_EQ(int(e.agg(Check::PdoOrder).b), 0x32);
        // The caps power rules on the same revision: 12 V optional and a 9 V Prog at 60 W (both out of spec: notes); the AVS matches its fixed PDOs, no EPR.
        CHECK_COND(verdict(e, Check::PdpFixed) == Verdict::Unverified);
        CHECK_EQ(e.agg(Check::PdpFixed).worst, 8);
        CHECK_EQ(int(e.agg(Check::PdpFixed).a), 3);
        CHECK_EQ(int(e.agg(Check::PdpFixed).b), 12);
        CHECK_EQ(e.agg(Check::PdpFixed).lo, 60);
        CHECK_COND(verdict(e, Check::PdpAvs) == Verdict::Pass);
        CHECK_COND(verdict(e, Check::PdpPps) == Verdict::Fail);   // no 20 V Prog at 60 W (Table 3.4)
        CHECK_EQ(e.agg(Check::PdpPps).worst, 32 | 256);
        CHECK_EQ(int(e.agg(Check::PdpPps).a), 6);
        CHECK_COND(verdict(e, Check::PdpEpr) == Verdict::Skip);
        CHECK_COND(e.agg(Check::PdpEpr).skip == Skip::NoEpr);
        CHECK_EQ(int(e.score()), int(def(Check::PdoOrder).weight + def(Check::PdpPps).weight));   // the notes cost nothing
    }
    for (const bool answers : {true, false}) {   // R3.1, or no answer: the header claims R3.0
        Sim m;
        sbs(m);
        if (answers) m.rev_answer = rev(3, 1);
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 1);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Unverified);
        CHECK_EQ(int(e.agg(Check::PdoOrder).b), answers ? 0x31 : 0);
        CHECK_EQ(e.agg(Check::PdoOrder).lo, 0x30);   // the header's claim
        CHECK_EQ(int(e.heard_rev()), answers ? 0x31 : 0x30);
        CHECK_COND(verdict(e, Check::PdpFixed) == Verdict::Unverified);
        CHECK_COND(verdict(e, Check::PdpPps) == Verdict::Fail);   // the missing 20 V Prog is an R3.0 rule
        CHECK_EQ(int(e.score()), int(def(Check::PdpPps).weight));
    }
    {   // An RMDO already heard: no ask
        Sim m;
        sbs(m);
        m.rmdo = rev(3, 2);
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 0);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Fail);
    }
    {   // A PD 2.0 header: never asked (Get_Revision is a PD 3 message), a note
        Sim m;
        sbs(m);
        m.c.spec_rev = 1;
        m.rev_answer = rev(3, 2);
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 0);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Unverified);
    }
    {   // The specification's order: nothing asked, a pass; a fixed level out of order fails without asking
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(9000, 20000), pps(3300, 21000)});
        m.c.spec_rev = 2;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 0);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Pass);
        for (const Check c : {Check::PdpFixed, Check::PdpAvs, Check::PdpPps}) CHECK_COND(verdict(e, c) == Verdict::Pass);   // no finding: judged without a revision
        Sim m2;
        m2.list({fixed(5000), fixed(15000), fixed(9000)});
        m2.c.spec_rev = 2;
        Engine e2(m2);
        CHECK_COND(e2.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m2, e2);
        CHECK_EQ(m2.rev_asks, 0);
        CHECK_COND(verdict(e2, Check::PdoOrder) == Verdict::Fail);
        CHECK_EQ(e2.agg(Check::PdoOrder).worst, kOrdVolt);
    }
    {   // A caps rule finding alone (12 V, the order clean) asks the revision too
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000)});
        m.c.spec_rev = 2;
        m.rev_answer = rev(3, 2);
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.rev_asks, 1);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Pass);
        CHECK_COND(verdict(e, Check::PdpFixed) == Verdict::Unverified);   // 12 V optional: out of spec, a note
        CHECK_COND(e.agg(Check::PdpAvs).skip == Skip::NoAvs);
        CHECK_COND(e.agg(Check::PdpPps).skip == Skip::NoPps);
    }
    {   // Cancelled while the revision is asked: judged at the stop on what is known
        Sim m;
        sbs(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        e.cancel();
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Cancelled);
        CHECK_EQ(int(e.agg(Check::PdoOrder).n), 1);
        CHECK_COND(verdict(e, Check::PdoOrder) == Verdict::Unverified);
    }
}

// The caps power rules read the source's own PDP (Source_Capabilities_Extended), which the stage asks for until it is heard: a lost answer
// is asked again, and a source that never answers reads "no SCE" (every finding a note), never a verdict on a smaller PDP made of the PDOs.
void caps_rules_ask_the_scedb() {
    const auto rev = [](std::uint8_t maj, std::uint8_t min) { pd::Revision r; r.valid = true; r.rev_major = maj; r.rev_minor = min; return r; };
    const auto xiaomi = [&rev](Sim& m) {   // the 100 W desk charger: fixed 5/9/15/20 V 3 A, PPS 5-11 V and 5-21 V 3 A
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)});
        m.c.spec_rev = 2;
        m.rev_answer = rev(3, 2);
        m.sce_can = true;
        m.sce_answer_w = 100;
    };
    {   // One answer lost, then heard: PDP 100 W from the SCEDB
        Sim m;
        xiaomi(m);
        m.sce_lose = 1;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.sce_asks, 2);
        CHECK_EQ(m.sce_ask_reqs, 0);   // before any Request
        CHECK_EQ(m.sce_ask_rev, 0);    // and before the one Get_Revision
        CHECK_EQ(m.rev_asks, 1);
        for (const Check c : {Check::PdpFixed, Check::PdpPps}) {
            CHECK_EQ(e.agg(c).lo, 100 | 0x100);
            CHECK_EQ(e.agg(c).worst & kCapsNoSce, 0);
        }
    }
    // A PD3 source with no SCEDB: the four PDP rules skip with "no SCE" (user, 2026-11-29), no verdict on a PDP made of the PDOs.
    const auto no_sce = [](const Engine& e) {
        for (const Check c : {Check::PdpFixed, Check::PdpAvs, Check::PdpPps, Check::PdpEpr}) {
            CHECK_COND(verdict(e, c) == Verdict::Skip);
            CHECK_COND(e.agg(c).skip == Skip::NoSce);
        }
        CHECK_EQ(int(e.score()), 0);
    };
    {   // Never heard: three asks, then "no SCE" on every rule
        Sim m0;
        Sim m;
        xiaomi(m);
        m.sce_lose = 99;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.sce_asks, int(kSceAttempts));
        CHECK_EQ(m.sce_ask_rev, 0);
        no_sce(e);
    }
    {   // Not_Supported: final at once, one ask, no waiting for more
        Sim m;
        xiaomi(m);
        m.sce_refuse = true;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.sce_asks, 1);
        no_sce(e);
    }
    {   // The sink is busy for a while: the ask is made when it frees up, still one answer
        Sim m;
        xiaomi(m);
        m.sce_busy = 5;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.sce_asks, 1);
        CHECK_EQ(e.agg(Check::PdpFixed).lo, 100 | 0x100);
    }
    {   // Busy for good: nothing was heard, so the rules read "no SCE" too
        Sim m;
        xiaomi(m);
        m.sce_busy = 1000000;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.sce_asks, 0);
        no_sce(e);
    }
    {   // Heard already (the survey read it): no ask
        Sim m;
        xiaomi(m);
        m.pdp_w = 100;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.sce_asks, 0);
        CHECK_EQ(e.agg(Check::PdpFixed).lo, 100 | 0x100);
    }
    {   // A PD 2.0 header has no SCEDB to ask for: not asked, the PDOs' PDP as before (no "no SCE")
        Sim m;
        xiaomi(m);
        m.c.spec_rev = 1;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.sce_asks, 0);
        CHECK_EQ(e.agg(Check::PdpFixed).lo, 60);
        CHECK_EQ(e.agg(Check::PdpFixed).worst & kCapsNoSce, 0);
    }
    {   // An Env that cannot ask (the default): the PDOs' PDP as before
        Sim m;
        xiaomi(m);
        m.sce_can = false;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(e.agg(Check::PdpFixed).lo, 60);
    }
    {   // A refusal that is not "nothing to ask" (no caps, ...): nothing was heard, so "no SCE", not the PDOs' PDP
        Sim m;
        xiaomi(m);
        m.sce_can = false;
        m.refuse = pd::Err::NoCaps;
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(m.sce_asks, 0);
        no_sce(e);
    }
    {   // Cancelled while the SCEDB is awaited: judged at the stop as "no SCE"
        Sim m;
        xiaomi(m);
        m.sce_lose = 99;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        e.poll(10);
        e.cancel();
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Cancelled);
        CHECK_COND(e.agg(Check::PdpFixed).skip == Skip::NoSce);
    }
}

void avs_sweep_and_caps_note() {
    Sim m;
    m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), avs(9000, 20000)});
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.score()), 0);
    CHECK_COND(e.caps_note() == CapsNote::PpsAvs);
    CHECK_EQ(int(e.passes().size()), 8);
    CHECK_EQ(int(e.passes()[4].cls), int(kPassAvs));
    CHECK_EQ(int(e.passes()[4].pos), 6);
    CHECK_EQ(int(e.agg(Check::AvsAccuracy).n), 220 + 44 + 22 + 2);
    CHECK_EQ(int(e.agg(Check::AvsBand).n), 220 + 44 + 22 + 2);
    for (const Check c : {Check::AvsMonotonic, Check::AvsAccuracy, Check::AvsBand, Check::AvsPsRdy, Check::AvsOvershoot, Check::AvsTransient})
        CHECK_COND(verdict(e, c) == Verdict::Pass);
    CHECK_EQ(int(e.agg(Check::PpsStatus).n), 14);        // the PPS passes only
    CHECK_EQ(int(e.agg(Check::PpsAccuracy).n), 508);
    // An AVS-only list: the PPS checks say why they are empty.
    Sim m2;
    m2.list({fixed(5000), fixed(9000), avs(9000, 15000)});
    Engine e2(m2);
    CHECK_COND(e2.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(m2, e2);
    CHECK_COND(e2.caps_note() == CapsNote::AvsOnly);
    CHECK_COND(e2.agg(Check::PpsBand).skip == Skip::NoPps);
    CHECK_COND(e2.agg(Check::PpsStatus).skip == Skip::NoPps);
    CHECK_COND(verdict(e2, Check::AvsBand) == Verdict::Pass);
    CHECK_EQ(m2.pps_asks, 0);
}

// The full 20 mV option sweeps the whole window at 20 mV (385 up, 385 down) instead of three 10-step windows each way.
void full_20mv_sweep_option() {
    Sim m;
    m.list({fixed(5000), pps(3300, 11000)});
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Pps), kOptFull20) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.opts()), int(kOptFull20));
    CHECK_EQ(int(e.agg(Check::PpsSettle).n), 770);
    CHECK_EQ(int(e.passes()[0].steps), 770);
    CHECK_COND(verdict(e, Check::PpsMonotonic) == Verdict::Pass);
}

#if K2_SPECROWS
// The per-transition rows the Deep result lists (spec_rows.hpp) are the engine's own judgements, one per measurement: a fixed check has
// a row per transition that measured it, a programmable check one per pass; the failing ones add up to the aggregate's count.
void rows_follow_the_aggregates_one_run(Sim& m, std::uint8_t families, bool expect_fail) {
    Engine e(m);
    CHECK_COND(e.start(0, families) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    std::size_t listed = 0, failing_rows = 0;
    for (std::size_t i = 0; i < specsec::kCells; ++i) {
        const Check c = specsec::kOrder[i];
        const Agg& a = e.agg(c);
        const std::size_t n = specsec::row_count(e, i);
        if (!specsec::has_list(i)) { CHECK_EQ(int(n), 0); continue; }
        std::size_t bad = 0, fixed_rows = 0, prog_rows = 0;
        for (std::size_t k = 0; k < n; ++k) {
            specsec::Row r;
            CHECK_COND(specsec::row_at(e, i, k, r));
            CHECK_EQ(int(r.check), int(c));
            if (r.flags & specsec::kRowProg) { ++prog_rows; bad += std::size_t(r.margin); }
            else { ++fixed_rows; if (r.flags & specsec::kRowFail) ++bad; }
            if (r.flags & specsec::kRowFail) ++failing_rows;
        }
        CHECK_COND(fixed_rows == 0 || prog_rows == 0);   // a check lists one kind of row
        if (c == Check::AcceptTime) {
            // The aggregate also counts the programmable steps' Accepts: the rows are the fixed transitions'.
            CHECK_EQ(int(n), int(e.trans().size()));
            CHECK_COND(bad <= a.fails);
        } else if (fixed_rows) {
            CHECK_EQ(int(bad), int(a.fails));
            CHECK_COND(n <= a.n);   // every row has a measurement behind it
        } else if (prog_rows) {
            CHECK_EQ(int(bad), int(a.fails));
            CHECK_COND(n <= e.passes().size());
        }
        listed += n;
        // The worst row: a failing one when any failed.
        if (n) {
            const std::size_t w = specsec::worst_row(e, i);
            CHECK_COND(w < n);
            specsec::Row r;
            CHECK_COND(specsec::row_at(e, i, w, r));
            if (a.fails) CHECK_COND((r.flags & specsec::kRowFail) != 0);
        }
    }
    CHECK_COND(listed > 0);
    if (expect_fail) CHECK_COND(failing_rows > 0); else CHECK_EQ(int(failing_rows), 0);
    // The file the journal writes: the header, then the rows in cell order, read back in 64-byte pieces.
    const std::size_t size = specsec::rows_file_size(e);
    CHECK_EQ(int(size), int(specsec::kRowsHdr + listed * specsec::kRowBytes));
    std::array<std::uint8_t, 6144> file{};
    CHECK_COND(size <= file.size());
    for (std::size_t off = 0; off < size; off += 64)
        specsec::rows_fill(e, 0xC0FFEEu, off, file.data() + off, std::min<std::size_t>(64, size - off));
    specsec::RowsIndex ix;
    CHECK_COND(specsec::rows_parse(file.data(), size, 0xC0FFEEu, ix));
    CHECK_EQ(int(ix.total()), int(listed));
    for (std::size_t i = 0; i < specsec::kCells; ++i) {
        CHECK_EQ(int(ix.count(i)), int(specsec::row_count(e, i)));
        if (ix.count(i)) CHECK_EQ(int(ix.worst(i)), int(specsec::worst_row(e, i)));
        for (std::size_t k = 0; k < ix.count(i); ++k) {
            specsec::Row want, got;
            CHECK_COND(specsec::row_at(e, i, k, want));
            specsec::row_decode(file.data() + ix.offset(i, k), got);
            CHECK_COND(got == want);
        }
    }
}

void rows_follow_the_aggregates() {
    {   // a clean run: every row passes
        Sim m;
        typical(m);
        rows_follow_the_aggregates_one_run(m, 0, false);
    }
    {   // an unloaded source: slow falls and a PS_RDY that comes early
        Sim m;
        typical(m);
        m.fall = 10;
        m.early_psrdy_ms = 100;
        rows_follow_the_aggregates_one_run(m, bit(Family::Transitions), true);
    }
    {   // a PPS source that overshoots the low levels
        Sim m;
        m.list({fixed(5000), pps(3300, 11000)});
        m.pps_overshoot_mv = 300;
        m.pps_overshoot_ms = 10;
        rows_follow_the_aggregates_one_run(m, bit(Family::Pps), true);
    }
    {   // a PPS source that falls slowly: the band fails
        Sim m;
        m.list({fixed(5000), pps(3300, 11000)});
        m.fall = 20;
        rows_follow_the_aggregates_one_run(m, bit(Family::Pps), true);
    }
    {   // PPS and AVS together
        Sim m;
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), avs(9000, 20000)});
        rows_follow_the_aggregates_one_run(m, bit(Family::Pps), false);
    }
    {   // a level that toggles (the stable check, with its holds): the rows still follow
        Sim m;
        m.list({fixed(5000), fixed(9000), pps(5000, 11000)});
        m.tog_lo_mv = 7920; m.tog_hi_mv = 8020; m.tog_period_ms = 600; m.tog_high_ms = 300; m.tog_phase_ms = 89;
        m.noise_mv = 13; m.snap_ms = 20;
        rows_follow_the_aggregates_one_run(m, bit(Family::Pps), true);
    }
}

// What a row says: the transition in volts and the value and margin the check judged.
void rows_name_the_transition() {
    Sim m;
    typical(m);
    m.fall = 10;
    m.early_psrdy_ms = 100;
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Transitions)) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    std::size_t cell = 0;
    for (std::size_t i = 0; i < specsec::kCells; ++i) if (specsec::kOrder[i] == Check::PsRdyEarly) cell = i;
    bool seen_20_5 = false;
    for (std::size_t k = 0; k < specsec::row_count(e, cell); ++k) {
        specsec::Row r;
        CHECK_COND(specsec::row_at(e, cell, k, r));
        CHECK_COND(r.flags & specsec::kRowFail);                  // every down-step fails the check here
        CHECK_COND(r.a > r.b);                                    // a down-step: from above to below
        CHECK_COND(r.margin > 0);                                 // positive = past the limit
        if (r.a == 20000 && r.b == 5000) {
            seen_20_5 = true;
            CHECK_COND(r.value > 1000);                           // VBUS at PS_RDY, in 10 mV
        }
    }
    CHECK_COND(seen_20_5);
}

// A record the pool refused is only counted: the rows are what the pool kept, never more than the aggregates counted, and the file
// stays inside its cap.
void rows_never_outnumber_the_measurements() {
    Sim m;
    m.list({fixed(5000), fixed(9000), fixed(12000), fixed(15000), fixed(20000), pps(3300, 11000)});
    m.c.pdos[7] = fixed(28000);
    m.c.num_pdos = 8;
    m.cap = 36000;
    Engine e(m);
    CHECK_COND(e.start(0) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    for (std::size_t i = 0; i < specsec::kCells; ++i) CHECK_COND(specsec::row_count(e, i) <= e.agg(specsec::kOrder[i]).n);
    CHECK_COND(specsec::rows_file_size(e) <= specsec::kRowsMaxFile);
}
#endif


// Env::on_apdo: every measurement of a programmable move (its Accept and the Get_PPS_Status asks included) is reported with its APDO
// in the place byte, as many as the merged aggregate counted; the fixed walk reports none.
void apdo_hook_reports_every_programmable_measurement() {
    Sim m;
    m.list({fixed(5000), fixed(9000), pps(3300, 11000), avs(9000, 20000)});
    Engine e(m);
    CHECK_COND(e.start(0, 0x03) == StartResult::Ok);
    drive(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    std::array<int, kChecks> n{};
    int wrong_place = 0;
    for (const auto& [c, x] : m.apdo) {
        ++n[std::size_t(c)];
        const bool avs_move = avs_check(c) || ((c == Check::AcceptTime || probe_move_check(c)) && (x.a & 15) == 4);
        if ((x.a & 15) != (avs_move ? 4 : 3)) ++wrong_place;
    }
    CHECK_EQ(wrong_place, 0);
    for (std::size_t k = 0; k < kChecks; ++k) {
        const Check c = Check(k);
        if (c == Check::AcceptTime) continue;
        CHECK_EQ(n[k], owns(Family::Pps, c) ? int(e.agg(c).n) : 0);
    }
    CHECK_COND(n[std::size_t(Check::PpsStatus)] > 0 && n[std::size_t(Check::AvsBand)] > 0);
    CHECK_EQ(n[std::size_t(Check::AcceptTime)], int(e.agg(Check::AcceptTime).n) - 2);   // the walk 5 -> 9 -> 5 V keeps its two
}

// The per-APDO stream adds up to the merged aggregates on failing sources too: every Pps-family measurement, whatever path took it.
void apdo_sums_match(const Sim& m, const Engine& e) {
    for (std::size_t k = 0; k < kChecks; ++k) {
        const Check c = Check(k);
        if (!owns(Family::Pps, c)) continue;
        std::uint32_t n = 0, fails = 0;
        for (const auto& [ck, x] : m.apdo)
            if (ck == c) { ++n; fails += excess(def(c).kind, x) > 0 || ((c == Check::PpsGain || c == Check::AvsGain || c == Check::EAvsGain) && offset_bad(x.b)); }
        CHECK_EQ(n, std::uint32_t(e.agg(c).n));
        CHECK_EQ(fails, std::uint32_t(e.agg(c).fails));
    }
}
void apdo_hook_on_failing_sources() {
    const auto run = [](auto setup, std::uint8_t families) {
        Sim m;
        typical(m);
        setup(m);
        Engine e(m);
        CHECK_COND(e.start(0, families) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        apdo_sums_match(m, e);
        return std::pair{e.agg(Check::PpsPsRdy).fails, e.agg(Check::PpsBand).fails};
    };
    const std::uint8_t pps = bit(Family::Pps);
    run([](Sim& m) { m.pps_offset_mv = 300; m.pps_start_ms = 40; }, pps);
    run([](Sim& m) { m.pps_fold_from_mv = 9000; m.pps_fold_to_mv = 8590; }, pps);
    run([](Sim& m) { m.fall = 20; }, pps);
    run([](Sim& m) { m.pps_overshoot_mv = 300; m.pps_overshoot_ms = 10; }, pps);
    run([](Sim& m) { m.pps_status_mode = 3; }, pps);
    // No PS_RDY on a programmable step: the K2's own Hard Reset ends the move, measured outside the step's judging.
    const auto [rdy_fails, band_fails] = run([](Sim& m) { m.no_psrdy_pos = 5; m.no_psrdy_skip = 7; }, pps);   // past the entry, its re-asks and the handoff
    (void)band_fails;
    CHECK_COND(rdy_fails > 0);
}

// EPR AVS option (kOptEprAvs, the cable proof): the window is swept inside EPR mode, never above the ceiling, its moves reported with
// their APDO; the run without the option judges no AVS on a list whose only AVS is EPR.
void epr_avs_window_in_a_deep_run() {
    const auto list = [](Sim& m) {
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)});
        m.c.pdos[7] = fixed(28000);
        m.c.pdos[8] = avs(15000, 28000);
        m.c.num_pdos = 9;
        m.proof = true;
    };
    Sim m;
    list(m);
    Engine e(m);
    CHECK_COND(e.start(0, bit(Family::Pps), kOptEprAvs) == StartResult::Ok);
    bool epr = true;
    int at9 = 0;
    drive(m, e, 3600000, [&](std::uint32_t) {
        if (m.s.pos == 9 && m.s.state == pd::SinkState::Ready) { ++at9; epr = epr && m.s.epr_mode; }
    });
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(at9 > 0);
    CHECK_COND(epr);
    CHECK_EQ(m.max_req_mv, 28000);
    CHECK_COND(verdict(e, Check::EAvsAccuracy) == Verdict::Pass);   // the EPR window files under its own checks
    CHECK_EQ(int(e.agg(Check::EAvsAccuracy).n), 260 + 52 + 26 + 2);
    CHECK_EQ(int(e.agg(Check::AvsAccuracy).n), 0);
    CHECK_EQ(int(e.score()), 0);
    int avs_n = 0, off = 0;
    for (const auto& [c, x] : m.apdo) {
        if (!eavs_check(c)) continue;
        ++avs_n;
        off += (x.a & 15u) != 9u;
    }
    CHECK_EQ(avs_n > 0, true);
    CHECK_EQ(off, 0);
    Sim s;
    list(s);
    Engine es(s);
    CHECK_COND(es.start(0, bit(Family::Pps)) == StartResult::Ok);
    drive(s, es);
    CHECK_COND(es.agg(Check::AvsAccuracy).skip == Skip::NoAvs);
    CHECK_EQ(s.max_req_mv, 11000);
    // The stage time the EPR AVS window adds (Baseus 140 W shape).
    std::uint32_t t[2] = {};
    for (int opt = 0; opt < 2; ++opt) {
        Sim b;
        list(b);
        Engine eb(b);
        CHECK_COND(eb.start(0, 0x03, opt ? kOptEprAvs : 0) == StartResult::Ok);
        t[opt] = drive(b, eb);
        check_safe_end(b, eb);
        CHECK_COND(eb.stop() == Stop::Done);
    }
    CHECK_COND(t[1] > t[0]);
    std::printf("  spec epr avs: %u ms -> %u ms\n", unsigned(t[0]), unsigned(t[1]));
}

// The Baseus 140 W list as the K2 read it in EPR mode (hardware 2026-11-19): PPS at 5 and 6, PDO 7 empty, 28 V at 8, EPR AVS 15-28 V
// at 9.
void baseus140(Sim& m) {
    m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(5000, 11000), pps(5000, 21000)});
    m.c.pdos[7] = fixed(28000);
    m.c.pdos[8] = avs(15000, 28000);
    m.c.num_pdos = 9;
    m.proof = true;
}
void epr_avs_stage_on_the_real_list() {
    Sim m;
    baseus140(m);
    Engine e(m);
    CHECK_COND(e.start(0, 0x03, kOptEprAvs) == StartResult::Ok);
    CHECK_EQ(int(e.levels().n_prog), 3);
    int items = 0;
    drive(m, e, 3600000, [&](std::uint32_t) { if (e.family() == Family::Pps) items = e.items(); });
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(items, 3 * int(kClasses));
    for (const Check c : {Check::EAvsAccuracy, Check::EAvsBand, Check::EAvsOvershoot, Check::EAvsPsRdy, Check::AcceptTime}) {
        CHECK_COND(e.agg(c).n > 0);
        CHECK_COND(verdict(e, c) == Verdict::Pass);
    }
}

// The sink's edge stamps are lost now and then (another frame's interrupt took them) and the capture is busy: a PS_RDY that came is
// timed from the sink's ms stamps, never read as "not seen"; an Accept timed by the ms fallback that passes only on its bracket is not
// shown over its limit.
void stamps_lost_without_a_capture() {
    for (int k = 0; k < 2; ++k) {
        Sim m;
        baseus140(m);
        m.cap_busy = true;
        if (k == 0) m.no_psrdy_stamp = true;
        else { m.no_accept_stamp = true; m.accept_ms = 20; }
        Engine e(m);
        CHECK_COND(e.start(0, bit(Family::Pps), kOptEprAvs) == StartResult::Ok);
        drive(m, e, 3600000, [](std::uint32_t) {});
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        for (const Check c : {Check::EAvsPsRdy, Check::PpsPsRdy, Check::AcceptTime}) {
            const Agg& a = e.agg(c);
            CHECK_COND(a.n > 0);
            CHECK_EQ(int(a.fails), 0);
            CHECK_COND(a.worst <= a.hi);
        }
    }
}

}  // namespace

// ---- The stable check (pps_stable / avs_stable / eavs_stable) ----

// The UGREEN 65W's APDO (5-11 V) at 7.92-8.02 V reached from above (2026-12-10): the output toggles between the request and +100 mV,
// in-step edges seen in every recorded run; the readings carry the INA226's scatter (about +-13 mV a sample).
void ugreen_toggle(Sim& m, int period, int high, int phase) {
    m.list({fixed(5000), fixed(9000), pps(5000, 11000)});
    m.tog_lo_mv = 7920; m.tog_hi_mv = 8020;
    m.tog_period_ms = period; m.tog_high_ms = high; m.tog_phase_ms = phase;
    m.noise_mv = 13; m.noise_seed = std::uint32_t(phase * 7919 + period);
    m.snap_ms = 20;
}

struct StableRun { Verdict stable, mono; std::int32_t worst; std::uint8_t a, b; std::uint16_t holds, mono_n; std::uint32_t t; int edges; };
template <class F>
StableRun stable_run(F setup, std::uint16_t families) {
    Sim m;
    setup(m);
    Engine e(m);
    m.eng = &e;
    CHECK_COND(e.start(0, families) == StartResult::Ok);
    const std::uint32_t t = drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(std::size_t(e.holds()), m.holds.size());
    if (std::getenv("K2_HOLDS"))
        for (const auto& h : m.holds) std::printf("    hold APDO %u %u mV: spread %d mV in %u ms\n", unsigned(h.pos), unsigned(h.mv), int(h.spread), unsigned(h.ms));
    return {verdict(e, Check::PpsStable), verdict(e, Check::PpsMonotonic), e.agg(Check::PpsStable).worst, e.agg(Check::PpsStable).a,
            e.agg(Check::PpsStable).b, e.holds(), e.agg(Check::PpsMonotonic).n, t, m.tog_edges};
}

void toggling_level_fails_stable_every_phase() {
    // Every phase, period and duty: the stable check fails, on a level of the toggling window, with the toggle's size; the monotonic
    // check never sees the toggle (an unsteady level is the stable check's), so it passes every time instead of 2 runs in 7.
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    int runs = 0, nth = 0;
    for (const int period : {300, 450, 600, 800, 1000})
        for (const int duty : {30, 50, 70})
            for (const int phase : {0, 89, 173, 251, 337, 421, 503, 599, 677, 761, 853, 947}) {
                if (phase >= period) continue;
                if (!full_gate() && ++nth % 4 != 0) continue;   // quick: a quarter of the grid, every period, duty and phase in it
                const StableRun r = stable_run([&](Sim& m) { ugreen_toggle(m, period, period * duty / 100, phase); }, fam);
                ++runs;
                const bool ok = r.stable == Verdict::Fail && r.worst > stable_limit_mv(false) && r.worst <= 130 && r.b >= 79 && r.b <= 80 && (r.a & 15) == 3 &&
                                r.mono == Verdict::Pass;
                CHECK_COND(ok);
                if (!ok || std::getenv("K2_STABLE"))
                    std::printf("  toggle %4d ms %2d%% phase %3d: stable %s %d mV at APDO %u %u, monotonic %s n %u, %u holds, %u ms\n", period, duty,
                                phase, verdict_name(r.stable), int(r.worst), unsigned(r.a & 15), unsigned(r.b), verdict_name(r.mono), unsigned(r.mono_n),
                                unsigned(r.holds), unsigned(r.t));
                CHECK_COND(r.holds <= 4 * kHoldsPerPass);
            }
    CHECK_COND(runs >= (full_gate() ? 100 : 30));
}

// The measured toggle (UGREEN 65W, `pd request` 20 mV down through 8.02-7.92 V, APDO 5 and 6, two passes each):
// the offset above the request of each of the 4 reads per level, about 0.5 s apart (negative readings as 0; the model adds its own
// scatter). Replayed as a clock of 500 ms slots that runs whatever level is asked, from any phase.
constexpr int kUgreenReads[] = {
    0, 0, 99, 0,   0, 99, 100, 0,  0, 100, 99, 93, 100, 84, 100, 0,  0, 0, 15, 0,  98, 98, 98, 99,    // APDO 5, pass 1: 8020 ... 7920
    15, 0, 96, 0,  39, 98, 0, 99,  70, 96, 0, 0,  29, 0, 33, 98,   0, 0, 0, 0,   0, 0, 0, 0,          // APDO 5, pass 2
    0, 0, 99, 98,  99, 13, 0, 98,  0, 0, 96, 99,  0, 0, 0, 0,      0, 0, 0, 0,   0, 0, 0, 0,          // APDO 6, pass 1
    0, 0, 66, 69,  8, 0, 89, 99,   100, 4, 0, 98, 99, 0, 60, 99,   99, 93, 0, 0, 99, 99, 98, 99,      // APDO 6, pass 2
};

void measured_toggle_fails_stable_every_phase() {
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    constexpr std::size_t n = std::size(kUgreenReads);
    int runs = 0, quiet = 0;
    for (const int slot : {250, 500})
        for (int phase = 0; phase < int(n) * slot; phase += full_gate() ? 977 : 4 * 977) {
            const StableRun r = stable_run([&](Sim& m) {
                ugreen_toggle(m, 1000, 0, phase);
                m.tog_track = kUgreenReads; m.tog_track_n = n; m.tog_slot_ms = slot;
            }, fam);
            ++runs;
            quiet += r.edges == 0;
            // A run in which the replay never moved while the K2 sat on one of those levels saw a steady output: nothing to find.
            const bool ok = (r.edges == 0 || r.stable == Verdict::Fail) && r.mono == Verdict::Pass;
            CHECK_COND(ok);
            if (!ok || std::getenv("K2_STABLE"))
                std::printf("  replay slot %d phase %5d: stable %s %d mV at APDO %u %u, monotonic %s n %u, %u holds, %d edges, %u ms\n", slot,
                            phase, verdict_name(r.stable), int(r.worst), unsigned(r.a & 15), unsigned(r.b), verdict_name(r.mono),
                            unsigned(r.mono_n), unsigned(r.holds), r.edges, unsigned(r.t));
        }
    std::printf("  measured toggle replayed: %d runs, %d with no edge on a held level\n", runs, quiet);
    CHECK_COND(runs >= (full_gate() ? 50 : 12) && quiet * 4 < runs);
}

// Slower toggles than the measured one (a phase held for seconds): the stable check's reach, reported, and the boundary pinned.
void slow_toggle_reach() {
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    for (const int period : {1500, 2000, 3000, 4000, 6000}) {
        if (!full_gate() && period > 2000) break;   // reported, not checked
        int fails = 0, mono_pass = 0, runs = 0, missed = 0;
        for (const int duty : {30, 50, 70})
            for (int phase = 0; phase < period; phase += period / (full_gate() ? 12 : 4)) {
                const StableRun r = stable_run([&](Sim& m) { ugreen_toggle(m, period, period * duty / 100, phase); }, fam);
                ++runs;
                fails += r.stable == Verdict::Fail;
                mono_pass += r.mono == Verdict::Pass;
                missed += r.edges > 0 && r.stable != Verdict::Fail;
                if (std::getenv("K2_STABLE"))
                    std::printf("  slow %4d ms %2d%% phase %4d: stable %s %d mV, monotonic %s, %u holds, %d edges, %u ms\n", period, duty,
                                phase, verdict_name(r.stable), int(r.worst), verdict_name(r.mono), unsigned(r.holds), r.edges, unsigned(r.t));
            }
        std::printf("  toggle period %4d ms: pps_stable fails %d of %d runs (%d with an edge on a held level missed), pps_monotonic passes %d\n",
                    period, fails, runs, missed, mono_pass);
        if (period <= 2000) CHECK_EQ(fails, runs);
    }
}

// AVS and EPR AVS: the same check under their own ids (limit 250 mV), a toggle over the limit fails the walk it is on, and a kind the
// list lacks says why it is empty.
void stable_on_avs_and_epr_avs() {
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    const auto avs_list = [](Sim& m) {
        m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), avs(9000, 20000)});
        m.noise_mv = 13; m.noise_seed = 11; m.snap_ms = 20;
    };
    {
        Sim m;
        avs_list(m);
        Engine e(m);
        CHECK_COND(e.start(0, fam) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.agg(Check::AvsStable).n > 0 && verdict(e, Check::AvsStable) == Verdict::Pass);
        CHECK_COND(e.agg(Check::PpsStable).n > 0 && verdict(e, Check::PpsStable) == Verdict::Pass);
        CHECK_COND(e.agg(Check::EAvsStable).n == 0);
        CHECK_EQ(int(e.holds()), 0);
    }
    {   // 300 mV on the AVS levels of 12.0-12.5 V reached from above: AVS fails, PPS stays clean
        Sim m;
        avs_list(m);
        m.tog_lo_mv = 12000; m.tog_hi_mv = 12500; m.tog_mv = 300; m.tog_period_ms = 500; m.tog_high_ms = 250;
        Engine e(m);
        CHECK_COND(e.start(0, fam) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(verdict(e, Check::AvsStable) == Verdict::Fail);
        CHECK_COND(e.agg(Check::AvsStable).worst > stable_limit_mv(true));
        CHECK_COND(verdict(e, Check::AvsMonotonic) == Verdict::Pass);
        CHECK_COND(verdict(e, Check::PpsStable) == Verdict::Pass);
    }
    {   // no AVS in the list / no PPS in the list
        Sim m;
        m.list({fixed(5000), fixed(9000), pps(5000, 11000)});
        Engine e(m);
        CHECK_COND(e.start(0, fam) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.agg(Check::AvsStable).skip == Skip::NoAvs);
        Sim m2;
        m2.list({fixed(5000), fixed(9000), avs(9000, 15000)});
        Engine e2(m2);
        CHECK_COND(e2.start(0, fam) == StartResult::Ok);
        drive(m2, e2);
        CHECK_COND(e2.agg(Check::PpsStable).skip == Skip::NoPps);
        CHECK_COND(verdict(e2, Check::AvsStable) == Verdict::Pass);
    }
    const auto epr_list = [](Sim& m) {
        m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)});
        m.c.pdos[7] = fixed(28000);
        m.c.pdos[8] = avs(15000, 28000);
        m.c.num_pdos = 9;
        m.proof = true;
        m.noise_mv = 13; m.noise_seed = 3; m.snap_ms = 20;
    };
    for (const bool toggle : {false, true}) {   // the EPR AVS walk files under EAvsStable, never AvsStable
        Sim m;
        epr_list(m);
        if (toggle) { m.tog_lo_mv = 20000; m.tog_hi_mv = 20500; m.tog_mv = 300; m.tog_period_ms = 500; m.tog_high_ms = 250; }
        Engine e(m);
        CHECK_COND(e.start(0, fam, kOptEprAvs) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(e.agg(Check::EAvsStable).n > 0);
        CHECK_COND(verdict(e, Check::EAvsStable) == (toggle ? Verdict::Fail : Verdict::Pass));
        CHECK_EQ(int(e.agg(Check::AvsStable).n), 0);
        if (toggle) CHECK_EQ(int(e.agg(Check::EAvsStable).a & 15), 9);
    }
}

// A run cancelled, or reset by the source, in the middle of a hold ends safe like any other (a fold: each pass holds its wrong-way
// step for the whole 3 s).
void hold_ends_safe() {
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    const auto fold = [](Sim& m) {
        m.list({fixed(5000), fixed(9000), pps(5000, 11000)});
        m.pps_fold_from_mv = 9000; m.pps_fold_to_mv = 8590;
    };
    for (const std::uint32_t d : {0u, 10u, 500u, 2500u})
        for (const bool reset : {false, true}) {
            Sim m;
            fold(m);
            Engine e(m);
            CHECK_COND(e.start(0, fam) == StartResult::Ok);
            std::uint32_t seen = 0;
            drive(m, e, 3600000, [&](std::uint32_t t) {
                if (!seen && e.holds() > 0) seen = t;
                if (seen && t == seen + d) {
                    if (reset) m.src_hr_at = int(t + 1);
                    else e.cancel();
                }
            });
            CHECK_COND(seen != 0);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == (reset ? Stop::Done : Stop::Cancelled));
            if (reset) CHECK_COND(verdict(e, Check::SourceReset) == Verdict::Fail);
        }
}

void steady_sources_pass_stable() {
    // A clean source with the meter's scatter, and the quirks the walk already knows (landing high, tracking low, an overshoot, a slow
    // fall, a fold, an offset): each level holds still, so the stable check passes and nothing is looked at longer.
    const std::uint16_t fam = std::uint16_t(1u << unsigned(Family::Pps));
    const auto base = [](Sim& m) { m.list({fixed(5000), fixed(9000), pps(5000, 11000)}); m.noise_mv = 13; m.noise_seed = 5; m.snap_ms = 20; };
    const StableRun clean = stable_run(base, fam);
    CHECK_COND(clean.stable == Verdict::Pass && clean.mono == Verdict::Pass);
    CHECK_EQ(int(clean.holds), 0);
    CHECK_COND(clean.worst < stable_doubt_mv(false));
    const std::function<void(Sim&)> quirks[] = {
        [&](Sim& m) { base(m); m.pps_jump_high_mv = 95; m.pps_small_offset_mv = -10; },
        [&](Sim& m) { base(m); m.pps_overshoot_mv = 300; m.pps_overshoot_ms = 10; },
        [&](Sim& m) { base(m); m.fall = 20; },
        [&](Sim& m) { base(m); m.pps_fold_from_mv = 9000; m.pps_fold_to_mv = 8590; },
        [&](Sim& m) { base(m); m.pps_offset_mv = 300; m.pps_start_ms = 40; },
        [&](Sim& m) { base(m); m.tog_lo_mv = 7920; m.tog_hi_mv = 8020; m.tog_period_ms = 600; m.tog_high_ms = 300; m.tog_mv = 20; },   // under the limit
    };
    int i = 0;
    for (const auto& q : quirks) {
        const StableRun r = stable_run(q, fam);
        CHECK_COND(r.stable == Verdict::Pass);
        if (r.stable != Verdict::Pass || std::getenv("K2_STABLE"))
            std::printf("  quirk %d: stable %s %d mV at APDO %u %u, monotonic %s, %u holds\n", i, verdict_name(r.stable), int(r.worst),
                        unsigned(r.a & 15), unsigned(r.b), verdict_name(r.mono), unsigned(r.holds));
        ++i;
    }
}

// The matrix files each measurement under the level asked for: fixed steps under their target PDO, programmable moves under their APDO,
// with the column kinds of the list; an unmeasured cell is "not applicable" unless the run cut its family or refused its level (skip).
void matrix_per_level() {
    {
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        const Matrix& x = e.matrix();
        for (std::size_t c = 0; c < 4; ++c) CHECK_EQ(int(x.kind(c)), int(kColKindFix));
        CHECK_EQ(int(x.kind(4)), int(kColKindPps));
        CHECK_EQ(int(x.kind(5)), int(kColKindNone));
        CHECK_EQ(int(x.skip_cols), 0);
        for (std::size_t c = 0; c < 4; ++c) CHECK_COND(x.at(Check::Accuracy, c) == Mx::Pass);
        CHECK_COND(x.at(Check::PsRdyLow, 0) == Mx::Na);     // no step goes up to 5 V
        CHECK_COND(x.at(Check::PsRdyEarly, 3) == Mx::Na);   // nor down to 20 V
        CHECK_COND(x.at(Check::PsRdyLow, 3) == Mx::Pass && x.at(Check::PsRdyEarly, 0) == Mx::Pass);
        CHECK_COND(x.at(Check::Accuracy, 4) == Mx::Na);     // a fixed check has no PPS cell
        CHECK_COND(x.at(Check::PpsAccuracy, 4) == Mx::Pass && x.at(Check::PpsAccuracy, 0) == Mx::Na);
        CHECK_COND(x.at(Check::AcceptTime, 4) == Mx::Pass && x.at(Check::AcceptTime, 1) == Mx::Pass);   // fixed and programmable moves
        CHECK_COND(x.at(Check::AvsAccuracy, 4) == Mx::Na);
        CHECK_COND(x.at(Check::HrSafe0V, 0) == Mx::Na);     // a run check has no row
        CHECK_EQ(int(matrix_row(Check::HrSafe0V)), int(kMatrixRows));
    }
    {
        // the slow fall fails each down-step's target, never the top level
        Sim m;
        typical(m);
        m.fall = 10;
        m.early_psrdy_ms = 100;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        const Matrix& x = e.matrix();
        CHECK_COND(x.at(Check::FallTime, 0) == Mx::Fail);
        CHECK_COND(x.at(Check::FallTime, 3) == Mx::Na);
        CHECK_COND(x.at(Check::RiseTime, 3) == Mx::Pass);
    }
    {
        // a refused level: its cells read skip, the others as measured
        Sim m;
        typical(m);
        m.reject_pos = 3;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        const Matrix& x = e.matrix();
        CHECK_COND(x.at(Check::Accuracy, 2) == Mx::Skip);
        CHECK_COND(x.at(Check::Accuracy, 3) == Mx::Pass);
    }
    {
        // a family left out: its levels' cells read skip
        Sim m;
        typical(m);
        Engine e(m);
        CHECK_COND(e.start(0, kFamNew | kFamFixed | kFamCaps) == StartResult::Ok);
        drive(m, e);
        const Matrix& x = e.matrix();
        CHECK_COND(x.at(Check::Accuracy, 1) == Mx::Pass);
        CHECK_COND(x.at(Check::AcceptTime, 4) == Mx::Skip);
    }
}

// The version 7 record of a whole run (fixed, PPS, an EPR level and its AVS APDO; a slow fall fails the down-steps): the golden the host
// decoders read (tests/fixtures/pdspec/tool_v7_gold.hex), and its cells and matrix as they must decode them (tool_v7_gold.tsv: per present
// cell "C key code fails value lo hi n a b", per matrix cell "M key col mx"). K2_WRITE_V7_GOLD=1 rewrites both.
void v7_record_of_a_run() {
    Sim m;
    m.list({fixed(5000, true), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000)});
    m.c.pdos[7] = fixed(28000);
    m.c.pdos[8] = avs(15000, 28000);
    m.c.num_pdos = 9;
    m.proof = true;
    m.fall = 20;
    m.limit_list = {fixed(5000, true), fixed(9000), fixed(20000)};   // the 3 A cable's list, EPR refused: C60 passes with the reason
    m.epr_entry = Sim::EprEntry::Refuse;
    Engine e(m);
    CHECK_COND(e.start(0, kFamAll) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    specsec::ToolMeta meta;
    meta.ver = 3; meta.cable_id = 2; meta.cable_ma50 = 100; meta.cable_mv1000 = 50; meta.rev = 0x32; meta.seq = 7;
    std::array<std::uint8_t, specsec::kToolWireBytes> w{};
    const std::size_t n = specsec::rec_from_engine(e, specsec::End::Done, 0, false, meta, {}, w);
    CHECK_COND(n > 0);
    specsec::rec::Index ix;
    CHECK_COND(specsec::rec::parse(w.data(), n, ix));
    {   // one byte short for the matrix: the same record without it, not a fallback to an older version
        std::array<std::uint8_t, specsec::kToolWireBytes> s{};
        const std::size_t m = specsec::rec_from_engine(e, specsec::End::Done, 0, false, meta, {}, std::span<std::uint8_t>(s.data(), n - 1));
        specsec::rec::Index sx;
        CHECK_COND(m == ix.matrix_at && specsec::rec::parse(s.data(), m, sx));
        CHECK_EQ(sx.flags & specsec::rec::kFlagMatrix, 0);
        CHECK_EQ(sx.matrix_at, 0u);
        CHECK_COND(std::equal(s.begin() + std::ptrdiff_t(sx.cells_at), s.begin() + std::ptrdiff_t(m), w.begin() + std::ptrdiff_t(ix.cells_at)));
        CHECK_EQ(specsec::rec_from_engine(e, specsec::End::Done, 0, false, meta, {}, std::span<std::uint8_t>(s.data(), m - 1)), 0u);
    }
    std::string hex, tsv = "# written by tests/test_pdspec_engine.cpp v7_record_of_a_run\n";
    char line[128];
    for (std::size_t i = 0; i < n; ++i) { std::snprintf(line, sizeof line, "%02x", w[i]); hex += line; }
    hex += "\n";
    unsigned indexed = 0, own = 0;
    for (std::size_t id = 0; id < kChecks; ++id) {
        if (!ix.has(id)) continue;
        std::uint16_t f = 0;
        const specsec::Cell c = specsec::rec::cell(w.data(), n, id, &f);
        CHECK_COND(c == specsec::cell_of(Check(id), e.agg(Check(id))));
        CHECK_EQ(f, e.agg(Check(id)).fails);
        char ref[4];
        key_text(Check(id), ref);
        std::snprintf(line, sizeof line, "C %s %u %u %d %d %d %u %u %u\n", ref, c.code, f, c.value, c.lo, c.hi, c.n, c.a, c.b);
        tsv += line;
        if (c.measured() && (c.lo || c.hi)) {
            bool common = false;
            for (unsigned k = 1; const specsec::rec::CommonLimit* l = specsec::rec::common_limit(Check(id), k); ++k)
                common = common || (l->lo == c.lo && l->hi == c.hi);
            ++(common ? indexed : own);
            if (!common && std::getenv("K2_V7_LIMITS")) std::printf("  own limit %s %d %d\n", ref, c.lo, c.hi);
        }
        for (std::size_t col = 0; col < kCols; ++col) {
            const Mx x = specsec::rec::matrix_at(w.data(), n, id, col);
            CHECK_COND(x == (c.measured() ? e.matrix().at(Check(id), col) : Mx::Na));
            if (x == Mx::Na) continue;
            std::snprintf(line, sizeof line, "M %s %zu %u\n", ref, col, unsigned(x));
            tsv += line;
        }
    }
    std::printf("  v7 record of a run: %zu B, %u limits indexed, %u own\n", n, indexed, own);
    CHECK_COND(indexed > own);
    CHECK_COND(e.matrix().at(Check::FallTime, 0) == Mx::Fail);
    const auto file = [](const char* path) {
        std::string have;
        if (FILE* f = std::fopen(path, "rb")) {
            char buf[512];
            for (std::size_t k; (k = std::fread(buf, 1, sizeof buf, f)) > 0;) have.append(buf, k);
            std::fclose(f);
        }
        return have;
    };
    if (std::getenv("K2_WRITE_V7_GOLD")) {
        for (const auto& [path, body] : {std::pair{"tests/fixtures/pdspec/tool_v7_gold.hex", &hex}, std::pair{"tests/fixtures/pdspec/tool_v7_gold.tsv", &tsv}})
            if (FILE* f = std::fopen(path, "wb")) { std::fwrite(body->data(), 1, body->size(), f); std::fclose(f); }
        return;
    }
    CHECK_COND(file("tests/fixtures/pdspec/tool_v7_gold.hex") == hex);   // the engine or the layout moved: K2_WRITE_V7_GOLD=1
    CHECK_COND(file("tests/fixtures/pdspec/tool_v7_gold.tsv") == tsv);
}

// ---- probes (ROADMAP "programmable-output checks, second set") ----------------------------------------------------------------------
// A 65 W PPS + AVS charger: fixed 5 / 9 / 15 / 20 V, PPS 3.3-11 V and 3.3-21 V, SPR AVS 9-20 V.
void charger65(Sim& m) { m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(3300, 11000), pps(3300, 21000), avs(9000, 20000)}); }
constexpr std::uint16_t kFamProgOnly = std::uint16_t(1u << unsigned(Family::Pps));

struct ProbeRun {
    std::uint32_t total = 0, stage[6] = {};   // ms per Engine::probe_stage (0 = the passes and the rest)
};
ProbeRun probe_drive(Sim& m, Engine& e) {
    ProbeRun r;
    const std::uint32_t t0 = m.t;
    r.total = drive(m, e, 3600000, [&](std::uint32_t) { ++r.stage[e.probe_stage() < 6 ? e.probe_stage() : 0]; }) - t0;
    return r;
}
void print_run(const char* what, const ProbeRun& r) {
    std::printf("  %s: %.1f s (passes and rest %.1f, entry %.1f, handoff %.1f, zoom %.1f, revisit %.1f, backlash %.1f)\n", what, r.total / 1000.0,
                r.stage[0] / 1000.0, r.stage[1] / 1000.0, r.stage[2] / 1000.0, r.stage[3] / 1000.0, r.stage[4] / 1000.0, r.stage[5] / 1000.0);
}

// A clean source: every entry and handoff clean, the backlash small, no toggle; the probes' run time on the 65 W model.
void probes_clean_source() {
    for (const std::uint8_t opts : {std::uint8_t(0), kOptFull20}) {
        Sim m;
        charger65(m);
        m.noise_mv = 5;
        Engine e(m);
        CHECK_COND(e.start(0, kFamProgOnly, opts) == StartResult::Ok);
        const ProbeRun r = probe_drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        print_run(opts ? "65W clean, --pps-full" : "65W clean, default", r);
        std::printf("    measured levels: PPS %u (20 mV %u), AVS %u\n", unsigned(e.agg(Check::PpsAccuracy).n), unsigned(e.agg(Check::PpsSettle).n), unsigned(e.agg(Check::AvsAccuracy).n));
        for (std::uint8_t pos : {5, 6}) {   // the 20 mV moves per PPS window (the three 10-step windows before the zones: 60)
            unsigned n20 = 0;
            for (const PassRec& p : e.passes()) if (p.pos == pos && p.cls == 0) n20 += p.steps;
            std::printf("    APDO %u: %u moves at 20 mV\n", unsigned(pos), n20);
        }
        CHECK_EQ(int(e.agg(Check::ApdoEntry).n), 6);      // 3 windows x middle and top
        CHECK_EQ(int(e.agg(Check::ApdoEntry).fails), 0);
        CHECK_EQ(int(e.agg(Check::ApdoHandoff).n), 4);    // 2 pairs (PPS-PPS, PPS-AVS) x there and back
        CHECK_EQ(int(e.agg(Check::ApdoHandoff).fails), 0);
        CHECK_EQ(int(verdict(e, Check::ApdoEntry)), int(Verdict::Pass));
        CHECK_COND(e.agg(Check::PpsBacklash).n > 300);   // 4 dither centres + every request both legs of a pass reach
        CHECK_COND(e.agg(Check::AvsBacklash).n > 100);
        CHECK_EQ(int(e.agg(Check::PpsBacklash).fails + e.agg(Check::AvsBacklash).fails), 0);
        CHECK_EQ(e.spans().size(), 0u);
        CHECK_EQ(int(verdict(e, Check::PpsBacklash)), int(Verdict::Pass));
        CHECK_COND(e.agg(Check::PpsBacklash).worst <= 20);
        CHECK_COND(e.agg(Check::PpsToggle).n > 300);
        CHECK_EQ(int(e.agg(Check::PpsToggle).fails + e.agg(Check::AvsToggle).fails), 0);
        CHECK_EQ(int(verdict(e, Check::PpsToggle)), int(Verdict::Pass));
        CHECK_EQ(e.toggles().size(), 0u);
        CHECK_EQ(int(e.resumes()), 0);
        CHECK_EQ(r.stage[3] + r.stage[4], 0u);   // nothing to zoom on or look at again
        // The matrix: entry and handoff filed under the APDO asked for.
        for (std::uint8_t pos : {5, 6, 7}) CHECK_EQ(int(e.matrix().at(Check::ApdoEntry, pos - 1)), int(Mx::Pass));
    }
    for (const std::uint8_t opts : {std::uint8_t(0), kOptFull20, kOptPhone}) {   // every family: the whole run inside kMaxRunMs
        Sim m;
        charger65(m);
        Engine e(m);
        CHECK_COND(e.start(0, 0, opts) == StartResult::Ok);
        const ProbeRun r = probe_drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        print_run(opts == kOptFull20 ? "65W every family, --pps-full" : opts ? "65W every family, --phone" : "65W every family, default", r);
        // The stored record with the provenance (the card's section): a full run of this charger keeps its matrix and probe checks.
        specsec::ToolMeta meta;
        std::array<std::uint8_t, specsec::kToolRecBytes> w{};
        const std::array<std::uint8_t, specsec::rec::kProv> prov{};
        const std::size_t n = specsec::rec_from_engine(e, specsec::End::Done, 0, false, meta, prov, w);
        specsec::rec::Index x;
        CHECK_COND(n > 0 && specsec::rec::parse(w.data(), n, x) && x.matrix_at != 0);
        std::printf("    stored record: %zu B of %zu\n", n, specsec::kToolRecBytes);
    }
}

// The UGREEN 65W's run of 2026-12-11 (default preset): PPS toggles / lands +100 mV at 7.9-8.02, 10.04-10.5,
// 13.9-14.0 and 16.04-16.5 V; every move into 19.7-20.4 V settles in two stages (step windows spread 31-41 mV, steady over a 1 s hold);
// AVS toggles at 14.0 V and reads about 100 mV high over 9-10 V and 14-16 V (its 500 mV / 1 V passes). P25 / A25 find the boundaries and
// AVS 14.0 V, nothing else: not the slow settle (the old detector: 17 hits at 20.02-20.30 V), not the AVS band edges (+-50 mV), not the
// AVS bands on the coarse passes (levels volts apart, outside the 700 mV span).
void ugreen_run(Sim& m, bool faults) {
    charger65(m);
    m.noise_mv = 5;
    m.creep_lo_mv = 19700; m.creep_hi_mv = 20400; m.creep_mv = 40; m.creep_ms = 250;
    if (!faults) return;
    m.quirks_pps = true;
    m.tog_lo_mv = 7980; m.tog_hi_mv = 8020; m.tog2_lo_mv = 13960; m.tog2_hi_mv = 14000;
    m.tog_from_above = false; m.tog_period_ms = 600; m.tog_high_ms = 300; m.tog_phase_ms = 77;
    m.cross_at = {8000, 14000}; m.cross_off_mv = 100;
    m.up_at = {10030, 16030}; m.up_off_mv = 90;
    m.stuck_mv = 16040; m.stuck_off_mv = 90;
    m.avs_band = {{{9000, 10000, 100}, {14000, 16000, 100}}};
}
void probes_ugreen_run_2026_12_11() {
    {   // the slow settle alone: no hit, no window; the levels in doubt past the pass's holds are counted
        Sim m;
        ugreen_run(m, false);
        Engine e(m);
        CHECK_COND(e.start(0, kFamProgOnly, 0) == StartResult::Ok);
        probe_drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        std::printf("  UGREEN 20 V settle: holds %zu, unheld %d, hits %d, pps_stable worst %d, pps_toggle worst %d n %u\n", m.holds.size(), m.unheld, m.hits,
                    int(e.agg(Check::PpsStable).worst), int(e.agg(Check::PpsToggle).worst), unsigned(e.agg(Check::PpsToggle).n));
        CHECK_COND(e.agg(Check::PpsStable).worst > 30);   // the window spreads as on the K2 ...
        CHECK_COND(!m.holds.empty() && m.unheld > 0);      // ... the holds read it steady, the rest are counted
        CHECK_EQ(m.hits, 0);
        CHECK_EQ(e.toggles().size(), 0u);
        CHECK_EQ(int(e.agg(Check::PpsToggle).fails + e.agg(Check::AvsToggle).fails), 0);
    }
    Sim m;
    ugreen_run(m, true);
    Engine e(m);
    CHECK_COND(e.start(0, kFamProgOnly, 0) == StartResult::Ok);
    probe_drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    std::printf("  UGREEN run 2026-12-11: hits %d (dropped %d), unheld %d\n", m.hits, m.hits_dropped, m.unheld);
    // The boundaries: a PPS window on each, AVS 14.0 V; every window on one of them.
    constexpr std::array<std::array<int, 2>, 4> kPps{{{7900, 8100}, {10000, 10600}, {13800, 14100}, {16000, 16600}}};
    std::array<bool, 4> found{};
    bool avs14 = false;
    for (const Toggle& t : e.toggles()) {
        std::printf("    toggle APDO %u %u-%u mV at %u: size %d, trend %d, phase %d, looks %u/%u\n", unsigned(t.pos), unsigned(t.lo_mv), unsigned(t.hi_mv),
                    unsigned(t.at_mv), int(t.size_mv), int(t.trend_mv), int(t.phase), unsigned(t.seen), unsigned(t.looks));
        bool known = false;
        if (t.flags & kTgAvs) {
            known = t.lo_mv >= 13800 && t.hi_mv <= 14200;
            avs14 = avs14 || known;
        } else {
            for (std::size_t i = 0; i < kPps.size(); ++i)
                if (t.lo_mv >= kPps[i][0] && t.hi_mv <= kPps[i][1]) { found[i] = true; known = true; }
        }
        CHECK_COND(known);
    }
    for (const bool f : found) CHECK_COND(f);
    CHECK_COND(avs14);
    CHECK_EQ(int(e.toggles_dropped()), 0);
    CHECK_COND(e.agg(Check::PpsToggle).fails > 0);
    CHECK_COND(e.agg(Check::AvsToggle).fails > 0);
}

// The UGREEN 65W map (tests/fixtures/pdspec/pps_map_down.txt): 7.98-8.02 V toggling by 100 mV, 16.04 V stuck 90 mV high, both when
// reached from above. --pps-full finds both and looks at them again; a default run finds 8 V on its 100 mV pass and zooms on it, and
// says nothing of 16.04 V (no zone and no coarse level lands there).
void probes_find_the_ugreen_toggles() {
    for (const std::uint8_t opts : {kOptFull20, std::uint8_t(0)}) {
        Sim m;
        charger65(m);
        m.noise_mv = 5;
        m.tog_lo_mv = 7980; m.tog_hi_mv = 8020; m.tog_period_ms = 600; m.tog_high_ms = 300; m.tog_phase_ms = 77;
        m.stuck_mv = 16040; m.stuck_off_mv = 90;
        Engine e(m);
        CHECK_COND(e.start(0, kFamProgOnly, opts) == StartResult::Ok);
        const ProbeRun r = probe_drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        print_run(opts ? "65W UGREEN map, --pps-full" : "65W UGREEN map, default", r);
        const Toggle* eight = nullptr;
        const Toggle* stuck = nullptr;
        for (const Toggle& t : e.toggles()) {
            std::printf("    toggle APDO %u %u-%u mV at %u: size %d, trend %d, phase %d, looks %u/%u, flags %x\n", unsigned(t.pos), unsigned(t.lo_mv),
                            unsigned(t.hi_mv), unsigned(t.at_mv), int(t.size_mv), int(t.trend_mv), int(t.phase), unsigned(t.seen), unsigned(t.looks),
                            unsigned(t.flags));
            if (t.lo_mv <= 8000 && t.hi_mv >= 8000 && t.pos == 6) eight = &t;
            if (t.lo_mv <= 16040 && t.hi_mv >= 16040) stuck = &t;
        }
        CHECK_COND(eight != nullptr);
        if (eight) {
            CHECK_COND(eight->lo_mv >= 7900 && eight->hi_mv <= 8100);
            CHECK_EQ(int(eight->phase), int(TogglePhase::Toggling));
            CHECK_COND(eight->looks >= 2);
        }
        if (opts) {
            CHECK_COND(stuck != nullptr);
            if (stuck) {
                CHECK_EQ(int(stuck->lo_mv), 16040);
                CHECK_EQ(int(stuck->hi_mv), 16040);
                CHECK_EQ(int(stuck->phase), int(TogglePhase::StuckHigh));
                CHECK_COND(stuck->size_mv >= 70);
            }
        } else {
            CHECK_COND(stuck == nullptr);
            CHECK_COND(r.stage[3] > 0);   // the 100 mV hit was zoomed on
        }
        CHECK_COND(e.agg(Check::PpsToggle).fails > 0);
        CHECK_EQ(int(verdict(e, Check::PpsToggle)), int(Verdict::Fail));
        CHECK_EQ(m.toggles.size(), e.toggles().size());   // each reported once, at its window's end
        // every hit logged, the dropped ones too; the lists ride in the record (between the cells and the matrix) and the blob's tail
        CHECK_COND(m.hits >= int(e.toggles().size()));
        CHECK_EQ(m.hits_dropped, int(e.toggles_dropped()));
        const ProbeLists pl = e.probe_lists();
        CHECK_EQ(pl.size(), kPlHead + e.toggles().size() * kPlToggle + e.spans().size() * kPlSpan);
        std::array<std::uint8_t, specsec::kToolRecBytes> w{};
        const std::size_t n = specsec::rec_from_engine(e, specsec::End::Done, 0, false, specsec::ToolMeta{}, {}, w);
        specsec::rec::Index x;
        CHECK_COND(n > 0 && specsec::rec::parse(w.data(), n, x) && x.lists_at != 0 && x.matrix_at == x.lists_at + pl.size());
        for (std::size_t i = 0; x.lists_at && i < pl.size(); ++i) CHECK_EQ(int(w[x.lists_at + i]), int(pl.at(i)));
        std::array<std::uint8_t, kProvBytes> prov{};
        BlobHead h;
        h.prov = prov.data();
        h.lists = &pl;
        const BlobReader br(h, e.agg(), e.timers(), e.trans(), e.passes(), e.caps_change());
        CHECK_EQ(br.size(), blob_len(e.trans().size(), e.passes().size(), false, true, pl.size()));
        std::array<std::uint8_t, kMaxPlBytes> tail{};
        CHECK_EQ(br.read(br.size() - pl.size(), tail), pl.size());
        for (std::size_t i = 0; i < pl.size(); ++i) CHECK_EQ(int(tail[i]), int(pl.at(i)));
    }
}

// An output that lands 30 mV over a request reached from above and 30 mV under one from below: the backlash check sees 60 mV.
void probes_backlash_source() {
    Sim m;
    charger65(m);
    m.backlash_mv = 30;
    Engine e(m);
    CHECK_COND(e.start(0, kFamProgOnly) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_COND(e.agg(Check::PpsBacklash).n > 300);
    CHECK_EQ(int(e.agg(Check::PpsBacklash).fails), int(e.agg(Check::PpsBacklash).n));   // the dither and every up/down pair: 60 mV
    CHECK_COND(e.agg(Check::PpsBacklash).worst >= 55 && e.agg(Check::PpsBacklash).worst <= 65);
    CHECK_EQ(e.spans().size(), kMaxPerApdo * 2);   // each window's spans, capped (each pass is its own span)
    CHECK_COND(e.spans_dropped() > 0);
    CHECK_EQ(int(verdict(e, Check::PpsBacklash)), int(Verdict::Fail));
}

// The UGREEN crossing: a request that goes down across 8.0 V or 14.0 V lands +100 mV high until the next
// Request; from below it is exact. In a pass that is the first level under the boundary on the way down, so P55's up/down compare
// fails it in every phase of the grid (the window's minimum moves where the 500 mV levels land) and every preset; the handoff from
// the AVS window's middle (14.5 V) back to the PPS one's (13.0 V) crosses 14.0 V and its re-asked level tells (kEnLanded).
void updown_crossing_fails_backlash_every_phase() {
    int runs = 0, nth = 0;
    for (const int lo : {3300, 3400, 3500, 3600, 3700, 4200})
        for (const std::uint8_t opts : {std::uint8_t(0), kOptFull20, kOptPhone}) {
            if (!full_gate() && nth++ % 4 != 0) continue;   // quick: every other window start, each preset
            Sim m;
            m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(lo, 11000), pps(lo, 21000), avs(9000, 20000)});
            m.noise_mv = 5;
            m.cross_at = {8000, 14000};
            m.cross_off_mv = 100;
            Engine e(m);
            CHECK_COND(e.start(0, kFamProgOnly, opts) == StartResult::Ok);
            drive(m, e);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::Done);
            ++runs;
            const Agg& b = e.agg(Check::PpsBacklash);
            const bool fail = verdict(e, Check::PpsBacklash) == Verdict::Fail && b.worst >= 85 && b.worst <= 115;
            bool eight = false, fourteen = false;
            for (const UdSpan& u : e.spans()) {
                if (u.lo_mv <= 7900 && u.hi_mv >= 7900 && u.worst_mv >= 85) eight = true;
                if (u.pos == 6 && u.lo_mv <= 13900 && u.hi_mv >= 13900 && u.worst_mv >= 85) fourteen = true;
            }
            const bool handoff = (e.agg(Check::ApdoHandoff).worst & kEnLanded) != 0;
            CHECK_COND(fail && eight && fourteen && handoff);
            if (!(fail && eight && fourteen && handoff) || std::getenv("K2_UPDOWN")) {
                std::printf("  crossing lo %d opts %u: P55 %s worst %d n %u fails %u, handoff bits %d, %zu spans\n", lo, unsigned(opts),
                            verdict_name(verdict(e, Check::PpsBacklash)), int(b.worst), unsigned(b.n), unsigned(b.fails),
                            int(e.agg(Check::ApdoHandoff).worst), e.spans().size());
                for (const UdSpan& u : e.spans())
                    std::printf("    APDO %u %u-%u mV: %+d mV over %u\n", unsigned(u.pos), unsigned(u.lo_mv), unsigned(u.hi_mv), int(u.worst_mv), unsigned(u.n));
            }
            CHECK_EQ(int(e.agg(Check::ApdoEntry).fails), 0);   // from 5 V up nothing crosses down
        }
    CHECK_EQ(runs, full_gate() ? 18 : 5);
}

// The whole UGREEN 65W map: down across 8.0 V or 14.0 V lands +100 mV high, up
// across 10.03 V or 16.03 V lands +90 mV high, each until the next Request. P55 fails both kinds, and its spans say which leg was high:
// just under 8.0 / 14.0 V the down leg (worst > 0), just over 10.03 / 16.03 V the up leg (worst < 0), at the measured size.
void updown_both_directions_name_the_high_leg() {
    int runs = 0, nth = 0;
    for (const int lo : {3300, 3600, 4200})
        for (const std::uint8_t opts : {std::uint8_t(0), kOptFull20, kOptPhone}) {
            if (!full_gate() && nth++ % 4 != 0) continue;   // quick: each window start and each preset once
            Sim m;
            m.list({fixed(5000), fixed(9000), fixed(15000), fixed(20000), pps(lo, 11000), pps(lo, 21000), avs(9000, 20000)});
            m.noise_mv = 5;
            m.cross_at = {8000, 14000};
            m.cross_off_mv = 100;
            m.up_at = {10030, 16030};
            m.up_off_mv = 90;
            Engine e(m);
            CHECK_COND(e.start(0, kFamProgOnly, opts) == StartResult::Ok);
            drive(m, e);
            check_safe_end(m, e);
            CHECK_COND(e.stop() == Stop::Done);
            ++runs;
            const Agg& b = e.agg(Check::PpsBacklash);
            const bool fail = verdict(e, Check::PpsBacklash) == Verdict::Fail;
            // [down high under 8.0 V, under 14.0 V, up high over 10.03 V, over 16.03 V]
            std::array<int, 4> hit{};
            bool off = false;   // a span away from the four boundaries
            for (const UdSpan& u : e.spans()) {
                const int w = u.worst_mv;
                if (u.pos == 7) continue;   // the AVS window's own limit (200 mV) holds both
                const bool down = w >= 85 && w <= 115, up = w <= -75 && w >= -105;
                if (down && u.lo_mv <= 7900 && u.hi_mv >= 7800 && u.hi_mv < 8000) hit[0] = w;
                else if (down && u.pos == 6 && u.lo_mv <= 13900 && u.hi_mv >= 13800 && u.hi_mv < 14000) hit[1] = w;
                else if (up && u.lo_mv >= 10030 && u.lo_mv <= 10200) hit[2] = w;
                else if (up && u.pos == 6 && u.lo_mv >= 16030 && u.lo_mv <= 16200) hit[3] = w;
                else off = true;
            }
            const bool all = fail && hit[0] && hit[1] && hit[2] && hit[3] && !off;
            CHECK_COND(all);
            if (!all || std::getenv("K2_UPDOWN")) {
                std::printf("  four boundaries lo %d opts %u: P55 %s worst %d n %u fails %u, %zu spans (+%u dropped)\n", lo, unsigned(opts),
                            verdict_name(verdict(e, Check::PpsBacklash)), int(b.worst), unsigned(b.n), unsigned(b.fails), e.spans().size(),
                            unsigned(e.spans_dropped()));
                for (const UdSpan& u : e.spans())
                    std::printf("    APDO %u %u-%u mV: %+d mV over %u\n", unsigned(u.pos), unsigned(u.lo_mv), unsigned(u.hi_mv), int(u.worst_mv), unsigned(u.n));
            }
        }
    CHECK_EQ(runs, full_gate() ? 9 : 3);
}

// A source that Hard Resets on requests in 7.0-7.1 V: once, the pass resumes from its next step and the family ends Done with every
// probe; three times (each resume skips the level that reset, the next one in the band resets again), the third stops the family.
void probes_resume_after_a_reset() {
    for (const int n : {1, 3}) {
        Sim m;
        charger65(m);
        m.reset_lo_mv = 7000; m.reset_hi_mv = 7100; m.reset_n = n;
        Engine e(m);
        CHECK_COND(e.start(0, kFamProgOnly) == StartResult::Ok);
        drive(m, e);
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(int(e.agg(Check::SourceReset).worst), n);
        CHECK_EQ(int(m.resumes.size()), n == 1 ? 1 : 2);
        if (!m.resumes.empty()) CHECK_COND(m.resumes[0].mv >= 7000 && m.resumes[0].mv <= 7100);
        if (n == 1) {
            CHECK_EQ(int(e.agg(Check::PpsAccuracy).skip), int(Skip::None));
            CHECK_COND(e.agg(Check::AvsBacklash).n > 2);   // the family went on to the AVS window
        } else {
            CHECK_EQ(int(e.agg(Check::AvsAccuracy).skip), int(Skip::Stopped));   // the family stopped at the third
            CHECK_EQ(int(e.agg(Check::AvsAccuracy).n), 0);
        }
    }
    {   // A self-powered K2 keeps the old way: the first reset ends the family.
        Sim m;
        charger65(m);
        m.self = true;
        m.reset_lo_mv = 7000; m.reset_hi_mv = 7100; m.reset_n = 1;
        Engine e(m);
        CHECK_COND(e.start(0, kFamProgOnly) == StartResult::Ok);
        drive(m, e);
        CHECK_EQ(int(m.resumes.size()), 0);
        CHECK_EQ(int(e.agg(Check::AvsAccuracy).skip), int(Skip::Stopped));
    }
}

// A source that Hard Resets on every direct entry (3 times): two resumes, and the third ends the entry and handoff stage, not the
// family: the passes still run (before the probes they always did).
void probes_entry_resets() {
    Sim m;
    charger65(m);
    m.reset_entry = true; m.reset_n = 3;
    Engine e(m);
    CHECK_COND(e.start(0, kFamProgOnly) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.agg(Check::SourceReset).worst), 3);
    CHECK_EQ(int(e.agg(Check::ApdoEntry).n), 3);
    CHECK_EQ(int(e.agg(Check::ApdoEntry).fails), 3);
    CHECK_COND(e.agg(Check::ApdoEntry).worst & kEnReset);
    CHECK_EQ(int(e.agg(Check::ApdoHandoff).n), 0);
    CHECK_EQ(int(e.agg(Check::PpsAccuracy).skip), int(Skip::None));
    CHECK_COND(e.agg(Check::PpsAccuracy).n > 400);
    CHECK_COND(e.agg(Check::AvsBacklash).n > 2);
}

// A source that takes no programmable Request over 5.9 V from a fixed contract: every entry fails on Reject, the passes (which start
// at the window's minimum) still run, the handoffs have no way in (their setup is refused) and read no data.
// No probe buffer (the charger test holds the lent one): the run is refused as busy ports, before anything is asked of the source.
void probes_no_buffer_refused() {
    Sim m;
    typical(m);
    m.no_probes = true;
    Engine e(m);
    CHECK_EQ(int(e.start(0)), int(StartResult::Busy));
    CHECK_COND(!e.running() && e.toggles().empty() && e.spans().empty());
    CHECK_EQ(m.requests, 0);
}

void probes_entry_refused() {
    Sim m;
    charger65(m);
    m.entry_max_mv = 5900;
    m.list({fixed(5000), fixed(9000), pps(3300, 11000), pps(3300, 21000)});
    Engine e(m);
    CHECK_COND(e.start(0, kFamProgOnly) == StartResult::Ok);
    drive(m, e);
    check_safe_end(m, e);
    CHECK_COND(e.stop() == Stop::Done);
    CHECK_EQ(int(e.agg(Check::ApdoEntry).n), 4);
    CHECK_EQ(int(e.agg(Check::ApdoEntry).fails), 4);
    CHECK_EQ(int(e.agg(Check::ApdoEntry).worst), kEnReject);
    CHECK_EQ(int(verdict(e, Check::ApdoEntry)), int(Verdict::Fail));
    CHECK_EQ(int(e.agg(Check::ApdoHandoff).n), 0);
    CHECK_EQ(int(verdict(e, Check::ApdoHandoff)), int(Verdict::Skip));
    CHECK_COND(e.agg(Check::PpsAccuracy).n > 400);   // the passes ran
}

// A cable-gated list (OnePlus 120W, hardware 2026-12-12): the first Source_Capabilities of every attach is the six-object list, the seventh
// object only answers a Get_Source_Cap after the source read the presented cable. The run asks before the START window and before every
// re-attach window: it plans on seven and the resets do not end it on the six.
void caps_ask_for_a_cable_gated_list() {
    int levels7 = 0;
    {
        Sim m;
        m.list(kList7);
        Engine e(m);
        CHECK_COND(e.start(0, kFamAll) == StartResult::Ok);
        drive(m, e);
        levels7 = int(e.levels().n_prog);
    }
    {
        Sim m;
        m.list(kList6);
        m.gated = kList7;
        m.caps_can = true;
        Engine e(m);
        CHECK_COND(e.start(0, kFamAll) == StartResult::Ok);
        int resets = 0;
        bool dark = false;
        drive(m, e, 3600000, [&](std::uint32_t) {
            const bool d = m.rs == Sim::Rs::Dark || m.rs == Sim::Rs::Rising;
            if (d && !dark) { ++resets; m.list(kList6); }   // the source starts over on its first list
            dark = d;
        });
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(e.caps_change() == nullptr);
        CHECK_EQ(int(e.levels().n_prog), levels7);
        CHECK_COND(resets >= 2);   // the Hard Reset and the Detach families at least
        CHECK_EQ(m.caps_asks, 1 + resets);
        CHECK_EQ(int(m.c.num_pdos), 7);
    }
    {   // Nothing presented (the Env default): no ask, the six-object run as before.
        Sim m;
        m.list(kList6);
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_EQ(m.caps_asks, 0);
        CHECK_EQ(m.notes, 0);
    }
    {   // An ask the source never answers: a note, and the run goes on with the list it has.
        Sim m;
        m.list(kList6);
        m.gated = kList7;
        m.caps_can = true;
        m.caps_lose = 99;
        Engine e(m);
        CHECK_COND(e.start(0) == StartResult::Ok);
        drive(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(m.caps_asks >= 1);
        CHECK_COND(m.notes >= m.caps_asks);
        CHECK_EQ(int(m.c.num_pdos), 6);
    }
}


// ---- list changes under a group: the run ends as a segment, the next one goes on ----
pd::Pdo ppsr(std::uint16_t lo, std::uint16_t hi) {   // a PPS APDO with its own word (pps() gives every one the same)
    pd::Pdo d = pps(lo, hi);
    d.raw = 0xC0000000u | std::uint32_t(hi / 100) << 17 | std::uint32_t(lo / 100) << 8 | 60u;
    return d;
}
// The Anker shape: the first list has an AVS at 5, the one after the chain two PPS at 5 and 6 (the fixed levels are the same).
const std::initializer_list<pd::Pdo> kLA = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), avs(9000, 20000)};
const std::initializer_list<pd::Pdo> kLB = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), ppsr(5000, 16000), ppsr(4500, 20000)};
const std::initializer_list<pd::Pdo> kLC = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), ppsr(3300, 21000)};
const std::initializer_list<pd::Pdo> kLD = {fixed(5000), fixed(9000), fixed(15000), fixed(20000), ppsr(3300, 11000)};

// One segment on the Sim's live list: swap to `next` once the segment has sent `after` Requests (0 = never); returns its engine's end.
struct Seg {
    Stop stop = Stop::None;
    bool cont = false;
    ChgWhy why = ChgWhy::None;
    Act act = Act::None;
    std::uint8_t act_pos = 0;
    std::size_t trans = 0;
    std::vector<std::uint8_t> pass_pos;
    std::uint32_t t_end = 0;
    bool same = false;
};
Seg run_seg(Sim& m, std::initializer_list<pd::Pdo> next, int after) {
    m.finished = false;
    Engine e(m);
    Seg s;
    if (e.start(m.t, kFamAll) != StartResult::Ok) return s;
    const int base = m.requests;
    bool swapped = false;
    drive(m, e, m.t + 3600000, [&](std::uint32_t) {
        if (after && !swapped && m.requests >= base + after) { m.list(next); ++m.s.caps_rx; swapped = true; }
    });
    check_safe_end(m, e);
    s.stop = e.stop();
    s.cont = e.continues();
    s.same = e.same_as();
    if (const CapsChange* c = e.caps_change()) s.why = c->why;
    s.act = static_cast<Act>(e.seg().act);
    s.act_pos = e.seg().act_pos;
    s.trans = e.trans().size();
    for (const PassRec& p : e.passes()) s.pass_pos.push_back(p.pos);
    s.t_end = m.t;
    return s;
}

void list_epochs() {
    {   // The Anker sequence: the list changes after the transitions; the run ends Done as a segment, the next one leaves the judged pairs out.
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        Seg a = run_seg(m, kLB, 13 + 6);   // the 12 pairs (and their setup steps), then into the AVS window
        CHECK_COND(a.stop == Stop::Done);
        CHECK_COND(a.cont);
        CHECK_COND(a.why == ChgWhy::Voltage);
        CHECK_EQ(int(a.trans), 12);
        CHECK_EQ(int(jd.events), 1);
        CHECK_EQ(int(jd.fresh), 1);
        m.list(kLB);
        const int before = m.requests;
        Seg b = run_seg(m, kLB, 0);
        const int used = m.requests - before;
        Sim full;   // the same list from a plain START, no group: the segment must have asked for less
        full.list(kLB);
        const int b0 = full.requests;
        run_seg(full, kLB, 0);
        CHECK_COND(used < full.requests - b0);
        CHECK_COND(b.stop == Stop::Done);
        CHECK_COND(!b.cont);
        CHECK_EQ(int(b.trans), 0);   // every fixed pair was judged in the first list
        CHECK_COND(!b.pass_pos.empty());
        for (const std::uint8_t p : b.pass_pos) CHECK_COND(p == 5 || p == 6);
    }
    {   // Presentations: the next pass on the list an earlier one judged is skipped ("same as list 1"); on another list only the new
        // programmable window is judged, no fixed pair again.
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        const Seg a = run_seg(m, kLA, 0);
        CHECK_COND(a.stop == Stop::Done && !a.same);
        CHECK_EQ(int(a.trans), 12);
        jd.mark_ran(jd.list[0]);   // the session marks the final run's list
        jd.begin_pass();
        jd.pass = 1;
        const int before = m.requests;
        const Seg b = run_seg(m, kLA, 0);
        CHECK_COND(b.stop == Stop::Done && b.same);
        CHECK_EQ(int(b.trans), 0);
        CHECK_COND(m.requests - before < 10);   // the settle only
        CHECK_EQ(jd.list_no(jd.list[0]), 1);
        jd.begin_pass();
        jd.pass = 2;
        m.list(kLC);
        const Seg c = run_seg(m, kLC, 0);
        CHECK_COND(c.stop == Stop::Done && !c.same && !c.cont);
        CHECK_EQ(int(c.trans), 0);   // the fixed pairs were judged in pass 1
        CHECK_COND(!c.pass_pos.empty());
        CHECK_EQ(int(jd.n_list), 2);
        CHECK_EQ(int(jd.fresh), 0);   // a presentation's own list is no mid-run change
    }
    {   // A change right after a Request of the K2's (the splitter re-splitting for the level asked): the segment says what it did before.
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        Seg a = run_seg(m, kLB, 3);
        CHECK_COND(a.cont);
        CHECK_COND(a.act == Act::Request);
        CHECK_COND(a.act_pos >= 1);
    }
    {   // A to B to A: the return to A is no new list (one counted), and A's own windows run in the third segment.
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        Seg a = run_seg(m, kLB, 4);
        CHECK_COND(a.cont);
        m.list(kLB);
        Seg b = run_seg(m, kLA, 4);
        CHECK_COND(b.cont);
        m.list(kLA);
        Seg c = run_seg(m, kLA, 0);
        CHECK_COND(c.stop == Stop::Done);
        CHECK_COND(!c.cont);
        CHECK_EQ(int(jd.events), 2);
        CHECK_EQ(int(jd.fresh), 1);
        CHECK_EQ(int(c.trans), 12);   // A's own card holds A's run: the return to A judges it whole, not what B left over
    }
    {   // The cap: a third list never seen before ends the run, "list keeps changing".
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        CHECK_COND(run_seg(m, kLB, 3).cont);
        m.list(kLB);
        CHECK_COND(run_seg(m, kLC, 3).cont);
        m.list(kLC);
        const Seg d = run_seg(m, kLD, 3);
        CHECK_COND(d.stop == Stop::CapsChanged);
        CHECK_COND(!d.cont);
        CHECK_COND(d.why == ChgWhy::Churn);
    }
    {   // A charger that flaps between two lists it has shown: free as new lists, stopped at the hard cap of changes.
        Sim m;
        m.list(kLA);
        Judged jd;
        m.jd = &jd;
        int segs = 0;
        Stop last = Stop::None;
        ChgWhy why = ChgWhy::None;
        const std::initializer_list<pd::Pdo>* cur[2] = {&kLA, &kLB};
        while (segs < 12) {
            const Seg s = run_seg(m, *cur[(segs + 1) & 1], 3);
            ++segs;
            if (!s.cont) { last = s.stop; why = s.why; break; }
            m.list(*cur[(segs) & 1]);
        }
        CHECK_COND(last == Stop::CapsChanged);
        CHECK_COND(why == ChgWhy::Churn);
        CHECK_EQ(segs, int(Judged::kMaxEvents) + 1);
    }
    {   // No group: a change is a stop, as before (the firmware's tools with no Judged).
        Sim m;
        m.list(kLA);
        const Seg a = run_seg(m, kLB, 6);
        CHECK_COND(a.stop == Stop::CapsChanged);
        CHECK_COND(!a.cont);
    }
}

// Check::CableLimit, the last stage of a run: a charger that can give more than a 3 A cable carries is offered one.
void cable_limit_stage() {
    const auto amps = [](pd::Pdo d, std::uint16_t ma) { d.max_ma = ma; d.raw = (d.raw & ~0x3FFu) | ma / 10u; d.max_mw = std::uint32_t(d.max_mv) * ma / 1000u; return d; };
    const std::vector<pd::Pdo> held{fixed(5000, true), fixed(9000), fixed(20000)};
    std::vector<pd::Pdo> over = held;
    over[2] = amps(over[2], 5000);
    using E = Sim::EprEntry;
    struct Row {
        const char* what; std::uint16_t fams; bool self, simple, unasked, silent; Cable cb; std::vector<pd::Pdo> list; E epr;
        Skip skip; int bits, a, b, gaps;   // skip None: judged
    };
    const std::uint16_t caps = kFamNew | kFamCaps;
    const Cable def{kCableEpr, 5000, 50000}, real{kCableOff, 3000, 20000}, saved{kCableVendor, 3000, 20000};
    const Row rows[] = {
        {"respects the cable", 0, false, false, false, false, def, held, E::Refuse, Skip::None, 0, 0, 1, 1},
        {"refuses by silence", 0, false, false, false, false, def, held, E::Silent, Skip::None, 0, 0, kLimNoReply, 1},
        {"refuses by a Hard Reset", 0, false, false, false, false, def, held, E::HardReset, Skip::None, 0, 0, kLimNoReply, 1},
        {"no EPR over it", 0, false, false, false, false, def, {fixed(5000), fixed(9000), fixed(20000)}, E::Refuse, Skip::None, 0, 0, 0, 1},
        {"still offers 5 A", 0, false, false, false, false, def, over, E::Refuse, Skip::None, kLimOffer, 3, 100, 1},
        {"enters EPR", 0, false, false, false, false, def, held, E::Grant, Skip::None, kLimEpr, 0, 0, 1},
        {"enters EPR, no exit", 0, false, false, false, false, def, held, E::GrantStuck, Skip::None, kLimEpr, 0, 0, 1},
        {"never asks it", 0, false, false, false, true, def, over, E::Grant, Skip::NotAsked, 0, 0, 0, 1},
        {"never asked the run's", 0, false, false, true, false, {kCableRefused, 0, 0, true}, over, E::Grant, Skip::NotAsked, 0, 0, 0, 0},
        {"simple charger", 0, false, true, false, false, def, held, E::Refuse, Skip::SmallCharger, 0, 0, 0, 0},
        {"self-powered", 0, true, false, false, false, def, held, E::Refuse, Skip::SelfPowered, 0, 0, 0, 0},
        {"identity refused", 0, false, false, false, false, def, {}, E::Refuse, Skip::NotShown, 0, 0, 0, 1},
        {"part of a run", caps, false, false, false, false, def, held, E::Refuse, Skip::NotSelected, 0, 0, 0, 0},
        {"a 3 A cable presented", caps, false, false, false, false, saved, held, E::Refuse, Skip::None, kLimOffer, 3, 100, 0},
        {"a real 3 A cable read", caps, false, false, false, false, real, held, E::Grant, Skip::None, kLimOffer | kLimEpr, 3, 100, 0},
    };
    for (const Row& r : rows) {
        Sim m;
        if (r.simple) m.list({fixed(5000), fixed(9000), fixed(20000)});
        else m.list({fixed(5000, true), fixed(9000), over[2]});
        m.self = r.self; m.cb = r.cb; m.limit_list = r.list; m.epr_entry = r.epr; m.limit_silent = r.silent;
        Engine e(m);
        CHECK_COND(e.start(0, r.fams) == StartResult::Ok);
        drive(m, e);
        const Agg& g = e.agg(Check::CableLimit);
        const int before = g_failures;
        check_safe_end(m, e);
        CHECK_COND(e.stop() == Stop::Done);
        CHECK_COND(!m.s.epr_mode);
        CHECK_EQ(m.limits, r.gaps);
        if (r.skip != Skip::None) {
            CHECK_EQ(int(g.n), 0);
            CHECK_EQ(int(g.skip), int(r.skip));
        } else {
            CHECK_EQ(int(g.n), 1);
            CHECK_EQ(int(g.worst), r.bits); CHECK_EQ(int(g.a), r.a); CHECK_EQ(int(g.b), r.b);
            CHECK_EQ(int(verdict(e, Check::CableLimit)), int(r.bits ? Verdict::Fail : Verdict::Pass));
            CHECK_COND((e.score() >= 20) == (r.bits != 0));
            CHECK_EQ(int(e.agg(Check::SourceReset).worst), 0);
        }
        if (r.gaps) CHECK_COND(m.lim_req_mv <= 5000);   // nothing above 5 V over the 3 A cable
        if (g_failures != before) std::printf("  row: %s (limits %d, epr asks %d)\n", r.what, m.limits, m.epr_asks);
    }
}

int main() {
    list_epochs();
    cable_limit_stage();
    shape_clean_source();
    shape_gain_off();
    shape_coarse_dac();
    shape_plateau_at_top();
    shape_early_ps_rdy_down();
    shape_avs_units_bug();
    shape_range_clipped_window();
    shape_step_crossing_lands_high();
    shape_step_unsteady_base_bridged();
    shape_range_unsteady_level_bridged();
    shape_step_first_landing_not_judged();
    probes_clean_source();
    probes_find_the_ugreen_toggles();
    probes_ugreen_run_2026_12_11();
    probes_backlash_source();
    probes_resume_after_a_reset();
    probes_entry_refused();
    probes_no_buffer_refused();
    probes_entry_resets();
    updown_crossing_fails_backlash_every_phase();
    updown_both_directions_name_the_high_leg();
    toggling_level_fails_stable_every_phase();
    measured_toggle_fails_stable_every_phase();
    slow_toggle_reach();
    steady_sources_pass_stable();
    stable_on_avs_and_epr_avs();
    hold_ends_safe();
#if K2_SPECROWS
    rows_follow_the_aggregates();
    rows_name_the_transition();
    rows_never_outnumber_the_measurements();
#endif
    clean_source_scores_zero();
    matrix_per_level();
    v7_record_of_a_run();
    late_reads_are_suspect_not_failed();
    a_slow_accept_with_its_edge_still_fails();
    unloaded_slow_fall_and_early_ps_rdy();
    pps_offset_and_slow_settle();
    pps_fold_is_a_finding();
    pps_window_entry_is_not_a_reference();
    pps_fold_inside_a_window_is_still_a_finding();
    epr_and_pps_on_one_charger();
    source_back_at_its_old_level();
    capture_busy_falls_back_to_stamps_and_polling();
    missing_accept_stamp_falls_back_to_ms_stamps();
    a_lost_accept_is_no_measurement();
    ms_fallback_without_a_ps_rdy_read_time_gives_no_rdy_value();
    wait_exhausted_is_a_refusal();
    missing_ps_rdy_is_a_measurement();
    missing_ps_rdy_on_a_setup_move_is_a_finding();
    stuck_request_stops();
    jittered_polls_still_score_zero();
    refused_level_is_left_out();
    ceiling_keeps_levels_out();
    epr_level_and_keepalive();
    epr_keepalive_from_the_epr_list();
    pps_keepalive_never_times_out();
    pps_withdrawn_after_the_timeout_reattaches_and_goes_on();
    source_reset_mid_walk_is_counted();
    source_cut_at_a_low_pps_level_is_counted();
    an_unplug_is_no_source_reset();
    a_cut_back_with_another_list_is_counted();
    stops();
    family_selection();
    start_refusals();
    caps_guard();
    caps_ask_for_a_cable_gated_list();
    self_powered_run();
    cancel_anywhere_ends_safe();
    slow_detach_fails_the_type_c_limits();
    item_counter_never_passes_its_total();
    pps_status_answers();
    pps_overshoot_fails_low_levels();
    pps_dropout_after_ps_rdy_is_flagged();
    slow_pps_fall_fails_the_band();
    slow_pps_fall_keeps_the_old_guard();
    avs_sweep_and_caps_note();
    pdo_order_on_the_source_revision();
    caps_rules_ask_the_scedb();
    caps_on_a_cable_that_stops_at_3a();
    pdp_epr_not_from_an_earlier_command();
    vendor_cable_full_run();
    pps_without_avs_on_r33();
    bare_epr_list_on_r33();
    full_20mv_sweep_option();
    pps_ps_rdy_wire_allowance();
    apdo_hook_reports_every_programmable_measurement();
    apdo_hook_on_failing_sources();
    epr_avs_window_in_a_deep_run();
    epr_avs_stage_on_the_real_list();
    stamps_lost_without_a_capture();
    return test_report("test_pdspec_engine");
}
