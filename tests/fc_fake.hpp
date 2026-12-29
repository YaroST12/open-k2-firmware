// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A fake QC charger and clock for the engine tests: implements fc::Env, models the HVDCP D+/D- short
// that opens 1.25 s after D+ goes to 0.6 V, the QC2.0 level table and the QC3 +-200 mV pulses.
#pragma once
#include <cstdint>
#include <string_view>
#include <span>
#include <utility>
#include <vector>
#include <algorithm>

#include <array>

#include "k2/fastcharge/accp.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/fastcharge/vooc.hpp"

namespace accp = k2::accp;

struct FakeCharger : k2::fc::Env {
    using Drive = k2::fc::Drive;

    // configuration
    bool hvdcp = true;
    int ceiling = 36000;
    std::uint32_t qc2_delay_ms = 100;
    int qc3_max_mv = 12000;
    k2::link::Reason inline_now = k2::link::Reason::None;   // PD contract / load behind the K2
    bool silent_caps = false;   // the PdContract reason is only the source's own unanswered caps
    bool hv_lock = false;          // the HID-cable loop 5 V lock (k2/core/loop_guard.hpp)
    bool vbus_known = true;
    bool afc_ok = true;            // AFC charger answers the ping
    bool accp_charger = false;     // answers ACCP register frames (FCP / SCP) once the switch opened
    bool scp_charger = false;
    bool fcp_too = false;          // an SCP charger whose FCP VoutEn moves VBUS too (Baseus FH22 USB-A answers both)
    bool scp_needs_hsb = false;    // SCP registers (0x7E and up) answered only in a session the strict handshake opened
    bool hsb_open = false;
    std::array<bool, 256> nack_write{};   // registers whose write is refused with [0x03, crc] (read-only on that adapter)
    std::array<std::uint8_t, 256> regs{};
    bool scp_on = false;
    // 0xB8/0xB9 read back the set the adapter applied (FH22 and A2343 readbacks); 0 = nothing set yet, they read VBUS.
    int scp_set_mv = 0;
    // Baseus FH22 USB-A (hardware 2026-12-08): the 8-bit 0xCA set moves the output, clamped to the floor; the single-byte 16-bit
    // 0xB0/0xB1 pair is stored and never applied (scp_multi_set adds the multi-byte 0xB8 set it does apply).
    bool scp_set8_only = false;
    int scp_floor_mv = 0;
    int scp_out_floor_mv = 0;
    int down_drop_every = 0;       // QC3: every Nth down pulse moves nothing (Huawei 100W: 24 pulses from 9 V moved 2.84 V, ~13 steps)      // Huawei 100W, no load: the readback shows the set, the output stops at this floor (~4.0 V)
    // FH22 USB-A (hardware 2026-12-08): a multi-byte write (0x1B, 0xB8, 2, hi, lo) applies the 16-bit set.
    bool scp_multi_set = false;
    std::uint32_t last_xfer = 0;
    bool multi_nack = false, multi_deaf = false;   // it stops taking the multi-byte set: a NACK / an ACK and nothing moves
    std::uint32_t rb_lag_ms = 0, rb_at = 0;   // the set readback shows the old set for this long after the first look at a new one
    int rb_set = 0, rb_old = 0;
    bool stuck_at_12v = false;     // misbehaving charger: ignores requests and sits at 12 V once opened
    int dm_fixed_mv = -1;          // >= 0: D- reads this with the pin released (Apple divider 2.7 V, a bare 0 V), never an HVDCP
    // An AFC port that answers the ping only after its BC1.2 short has opened (TOPADRE USB-A, hardware 2026-11-16): the HVDCP model
    // above (D+ 0.6 V with D- released for 1.25 s opens it, D- then reads 0 V). false = it answers whenever D+ sits at 0.6 V.
    bool afc_needs_open = false;
    // A QC-only bank (Xiaomi 20K, hardware 2026-11-07): it reads D+ 0.6 V / D- 0 V as a QC request and moves VBUS to this
    // many mV 100 ms later, whatever protocol the K2 means to speak (AFC / FCP / SCP never get an answer unless the usual
    // afc_ok / accp_charger knobs say so). 0 = off.
    int dpdm_rise_mv = 0;
    // clock
    std::uint32_t now = 0;
    std::uint32_t us_rem = 0;
    // pins and charger state
    Drive dp = k2::dpdm::kIdle.dp, dm = k2::dpdm::kIdle.dm;   // the K2's passive idle until a session drives them
    bool open = false;
    std::uint32_t dp_since = 0;
    bool continuous = false;
    std::uint32_t qc5v_at = 0, continuous_at = 0;   // first D+ 0.6 / D- 0 after the short opened; first continuous-mode entry
    int vbus = 5000;               // volts the charger delivers right now
    int vbus_pending = 5000;
    int floor_mv = 0;              // a QC3 charger's own floor above 3.6 V (OnePlus 120W holds 5.025 V)
    // An output floor the setpoint passes under (Huawei 100W, no load, 2026-12-17: ~4.0 V while down pulses keep counting to 3.6 V):
    // the output never reads below out_floor_mv, and over out_knee_mv above it follows the setpoint compressed (0 = a hard floor).
    // noise_mv: a seeded +-noise on every reading (that output wanders +-10 mV at its floor).
    int out_floor_mv = 0, out_knee_mv = 0, noise_mv = 0, down_slew_mv_per_s = 0;   // down_slew: no load, the output only decays
    std::uint32_t noise_seed = 1;
    int shaped(int v) const {
        if (!out_floor_mv || v >= out_floor_mv + out_knee_mv) return v;
        if (!out_knee_mv || v <= 3600) return std::max(v, out_floor_mv);
        return out_floor_mv + (v - 3600) * out_knee_mv / (out_floor_mv + out_knee_mv - 3600);
    }
    int rest_mv = 5000;            // where the output sits with no handshake (a bank reads 5.1-5.2 V unloaded)
    bool hold_vbus = false;        // the watchdog never drops VBUS (the charger keeps its output though it stops answering)
    std::uint32_t apply_at = 0;
    // QC3+ model knobs: mV per 40/50 us pulse, delay before the output starts moving, slew (mV/s, 0 = jump)
    int plus_step_mv = 20, qc3_step_mv = 200, qc3_delay_ms = 20, slew_mv_per_s = 0;
    std::uint32_t slew_t = 0;
    // An unloaded output with no active discharge (OnePlus 120W USB-A, 2026-12-29): it falls towards the setpoint at
    // fall_mv_per_s whatever pulses keep arriving, and the charger cuts VBUS for 1.1 s (own_cuts) once it has stood more than
    // cut_lead_mv above the setpoint for cut_lead_ms. 0 = off (fall_mv_per_s), no cut (cut_lead_mv).
    int fall_mv_per_s = 0, cut_lead_mv = 0, own_cuts = 0;
    std::uint32_t cut_lead_ms = 800, fall_t = 0, lead_since = 0;
    // A QC3+ answer in QC3-sized output steps (Huawei 100W USB-C, hardware 2026-12-17; the Xiaomi 20K bank looks the same): a burst
    // of 40 us pulses (one play()) moves the output by whole plus_quantum_mv steps, one for a short burst and about one per
    // plus_burst_us of a longer one, whatever the pulse count. plus_seed != 0 adds a seeded +-1 step jitter on bursts of 2+ steps.
    int plus_quantum_mv = 0, plus_burst_us = 1500;
    std::uint32_t plus_seed = 0;
    // counters
    std::vector<std::uint8_t> sent;   // bytes passed to xfer
    std::vector<std::uint32_t> xfer_times;   // fake clock at every xfer call (one wire exchange each)
    int afc_fail_first = 0;           // the first N xfer calls get no slave ping, whatever afc_ok says
    struct AfcLine { int n; int tx; int rx; int vbus; };
    std::vector<AfcLine> afc_log;     // what log_afc() was handed, in order
    int resets = 0, set_calls = 0, pulses_up = 0, pulses_down = 0;
    bool resetting = false;
    std::uint32_t reset_until = 0;

    std::uint32_t now_ms() override { return now; }
    std::uint32_t cut_until = 0;   // the charger cuts its own output until then
    // An output that does not hold one level (CHARGER_QUIRKS pps-100mv-toggle-near-8v): while it sits at toggle_at_mv the reading
    // swings between that and toggle_mv under it, in irregular 80-120 ms phases, or toggle_half ms ones; toggle_t0 shifts the phase.
    int toggle_at_mv = 0, toggle_mv = 100;
    std::uint32_t toggle_half = 0, toggle_t0 = 0;
    int toggled(int v) const {
        if (!toggle_at_mv || v != toggle_at_mv) return v;
        const std::uint32_t t = now + toggle_t0;
        if (toggle_half) return v - (t / toggle_half % 2 ? toggle_mv : 0);
        const std::uint32_t at = t % 560;   // 80 low, 100 high, 80 low, 120 high, 100 low, 80 high
        const bool low = at < 80 || (at >= 180 && at < 260) || (at >= 380 && at < 480);
        return v - (low ? toggle_mv : 0);
    }
    int vbus_mv() override {
        if (!vbus_known) return -1;
        if (now < cut_until) return 0;
        if (fall_mv_per_s && continuous && vbus > vbus_pending) {
            const int d = static_cast<int>((now - fall_t) * fall_mv_per_s / 1000);
            if (d > 0) { fall_t = now; vbus -= std::min(d, vbus - vbus_pending); }
            if (cut_lead_mv && vbus - vbus_pending > cut_lead_mv) {
                if (!lead_since) lead_since = now;
                else if (now - lead_since >= cut_lead_ms) {
                    ++own_cuts;
                    cut_until = now + 1100;
                    vbus = vbus_pending = 5000;
                    continuous = open = false;
                    lead_since = 0;
                    return 0;
                }
            } else lead_since = 0;
        } else if ((fall_t = now, lead_since = 0), now >= apply_at) {
            const int rate = down_slew_mv_per_s > 0 && vbus > vbus_pending ? down_slew_mv_per_s : slew_mv_per_s;
            if (rate > 0 && (continuous || scp_on)) {
                const std::uint32_t t0 = slew_t > apply_at ? slew_t : apply_at;
                const int d = static_cast<int>((now - t0) * rate / 1000);
                if (d > 0) {
                    slew_t = now;
                    vbus += vbus_pending > vbus ? std::min(d, vbus_pending - vbus) : -std::min(d, vbus - vbus_pending);
                }
            } else vbus = vbus_pending;
        }
        if (scp_on && !hold_vbus && now - last_xfer > 500) { scp_on = false; vbus = vbus_pending = 5000; }   // watchdog
        if (!out_floor_mv && !noise_mv) return toggled(vbus);
        int v = shaped(vbus);
        if (noise_mv) { noise_seed = noise_seed * 1103515245u + 12345u; v += int((noise_seed >> 16) % unsigned(2 * noise_mv + 1)) - noise_mv; }
        return v;
    }
    int ceiling_mv() override { return ceiling; }
    k2::link::Reason inline_reason() override { return inline_now; }
    bool silent_caps_only() override { return silent_caps; }
    bool hv_locked() override { return hv_lock; }
    static int level(Drive d) {
        switch (d) {
        case Drive::V0p6: return 600;
        case Drive::V2p0: return 2000;
        case Drive::V3p3: return 3300;
        default: return 0;
        }
    }
    int dp_mv() override { return level(dp); }
    int dm_mv() override {
        if (dm != Drive::HiZ) return level(dm);
        if (dm_fixed_mv >= 0) return dm_fixed_mv;   // a divider (Apple style) or a bare pin, whatever D+ does
        if (!hvdcp || !open) return level(dp);   // D- follows D+ through the shorted switch
        return 0;                                // charger pull-down after it opened the switch
    }
    void update_open() {
        if (dp == Drive::V0p6 && dm == Drive::HiZ && hvdcp && !open && now - dp_since >= 1250) open = true;
    }
    void apply_levels() {
        if (!open || stuck_at_12v) {
            if (stuck_at_12v && open) vbus_pending = 12000;
            return;
        }
        const bool was_continuous = continuous;
        continuous = dp == Drive::V0p6 && dm == Drive::V3p3;
        if (continuous && !was_continuous && !continuous_at) continuous_at = now;
        if (dp == Drive::V0p6 && dm == Drive::V0 && !qc5v_at) qc5v_at = now;
        if (continuous) {
            if (!was_continuous && rest_mv != 5000) { vbus_pending = rest_mv; apply_at = now + qc3_delay_ms; }   // the bank settles at its own level
            return;
        }
        int mv = 0;
        if (dp == Drive::V0p6 && dm == Drive::V0) mv = 5000;
        else if (dp == Drive::V3p3 && dm == Drive::V0p6) mv = 9000;
        else if (dp == Drive::V0p6 && dm == Drive::V0p6) mv = 12000;
        else if (dp == Drive::V3p3 && dm == Drive::V3p3) mv = 20000;
        else return;
        vbus_pending = mv;
        apply_at = now + qc2_delay_ms;
    }
    void qc_only_rise() {
        if (dpdm_rise_mv > 0 && dp == Drive::V0p6 && dm == Drive::V0) { vbus_pending = dpdm_rise_mv; apply_at = now + 100; }
    }
    void set_dp(Drive d) override {
        set_calls++;
        if (d != dp) {
            if (d == Drive::V0p6 && dp == Drive::V0 && dm == Drive::HiZ && hvdcp && now - dp_since >= 80 && now - dp_since <= 95)
                open = hsb_open = true;   // strict handshake: the 87 ms low pulse of the wake-up sequence
            dp_since = now;
        }
        dp = d;
        if (d == Drive::V0 && dm == Drive::V0) { open = false; continuous = false; vbus_pending = rest_mv; apply_at = now + 100; }
        update_open();
        apply_levels();
        qc_only_rise();
    }
    std::vector<Drive> dm_log;   // every set_dm, in order
    void set_dm(Drive d) override {
        set_calls++;
        dm_log.push_back(d);
        dm = d;
        if (d == Drive::V0 && dp == Drive::V0) { open = false; continuous = false; vbus_pending = rest_mv; apply_at = now + 100; }
        apply_levels();
        qc_only_rise();
    }
    struct Qc3Batch { std::uint32_t t; int vbus, pending, step, n; };
    std::vector<Qc3Batch> qc3_batches;   // one entry per QC3 pulse batch the engine logged
    void log_qc3(int v, int pending, int step, int n) override { qc3_batches.push_back({now, v, pending, step, n}); }
    int coarse_logged = 0;   // log_qc3_coarse calls, with the measured step of the last one
    int coarse_step = 0;
    void log_qc3_coarse(int step) override { ++coarse_logged; coarse_step = step; }
    void log_afc(int n, std::uint8_t tx, int rx, int vbus_mv) override { afc_log.push_back({n, tx, rx, vbus_mv}); }
    std::size_t played_steps = 0; std::uint32_t played_us = 0;
    int wakes = 0, vooc_wake_needed = 1;   // the adapter clocks only from the Nth VOOC wake (train or burst) on
    std::vector<std::vector<k2::fc::Step>> vooc_wakes;   // every VOOC wake list played, in order
    std::uint32_t burst_us = 0;
    void play(std::span<const k2::fc::Step> steps) override {
        burst_us = 0;
        if (steps.size() == k2::fc::kVoocTrainSteps || steps.size() == k2::fc::kVoocBurstSteps) {
            ++wakes;
            vooc_wakes.emplace_back(steps.begin(), steps.end());
            vooc_wake_ms = now;
        }
        for (const auto& s : steps) {
            ++played_steps; played_us += s.us;
            if (continuous && open && !stuck_at_12v) {
                const int step = s.us >= 1000 ? qc3_step_mv : plus_step_mv;
                if (plus_quantum_mv && s.us < 1000 && s.dp == Drive::V3p3 && s.dm == Drive::V3p3) { pulses_up++; burst_us += s.us + 50; }
                else if (s.dp == Drive::V3p3 && s.dm == Drive::V3p3) { vbus_pending += step; pulses_up++; }
                else if (s.dp == Drive::V0p6 && s.dm == Drive::V0p6) {
                    pulses_down++;
                    if (!down_drop_every || pulses_down % down_drop_every) vbus_pending -= step;   // the charger misses every Nth one
                }
                if (vbus_pending < std::max(3600, floor_mv)) vbus_pending = std::max(3600, floor_mv);   // a floor clamps, pulses below it are lost
                if (vbus_pending > qc3_max_mv) vbus_pending = qc3_max_mv;
                apply_at = now + qc3_delay_ms;
            }
            us_rem += s.us;
            now += us_rem / 1000;
            us_rem %= 1000;
        }
        if (burst_us && continuous && open) {
            int q = std::max<int>(1, int((burst_us + plus_burst_us / 2) / std::uint32_t(plus_burst_us)));
            if (plus_seed && q >= 2) { plus_seed = plus_seed * 1103515245u + 12345u; q += int((plus_seed >> 16) % 3u) - 1; }
            vbus_pending = std::min(vbus_pending + q * plus_quantum_mv, qc3_max_mv);
            apply_at = now + qc3_delay_ms;
        }
    }
    bool accp_xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) {
        if (!afc_ok || !open || dm != Drive::V0) return false;
        if (scp_needs_hsb && !hsb_open && tx.size() == 3 && tx[1] >= accp::kRegScpType1) return false;
        last_xfer = now;
        if (tx.size() == 3 && tx[0] == accp::kCmdRead && tx[2] == accp::crc8(tx.first(2)) && rx.size() == 3) {
            std::uint8_t v = regs[tx[1]];
            if (scp_set_mv != rb_set) { rb_old = rb_set; rb_set = scp_set_mv; rb_at = now; }
            const int rb = rb_lag_ms && now - rb_at < rb_lag_ms && rb_old ? rb_old : scp_set_mv ? scp_set_mv : vbus;
            if (tx[1] == accp::kRegScpVread) v = accp::hi8(rb);
            if (tx[1] == accp::kRegScpVread + 1) v = accp::lo8(rb);
            rx[0] = accp::kAck;
            rx[1] = v;
            rx[2] = accp::crc8(rx.first(2));
            reads.push_back(tx[1]);
            return true;
        }
        if (tx.size() == 4 && tx[0] == accp::kCmdWrite && tx[3] == accp::crc8(tx.first(3)) && rx.size() == 2) {
            writes.push_back({tx[1], tx[2]});
            if (nack_write[tx[1]]) { const std::uint8_t n[1] = {0x03}; rx[0] = n[0]; rx[1] = accp::crc8(n); return true; }
            regs[tx[1]] = tx[2];
            if (tx[1] == accp::kRegFcpVoutEn && tx[2] == 1 && (!scp_charger || fcp_too)) { vbus_pending = regs[accp::kRegFcpVout] * 100; apply_at = now + 100; }
            if (tx[1] == accp::kRegScpCtrl1 && regs[accp::kRegScpCtrl0] == 0xC0) scp_on = true;
            if (tx[1] == accp::kRegScpVset + 1 && scp_on && !scp_set8_only) {
                scp_set_mv = vbus_pending = accp::be16(regs[accp::kRegScpVset], tx[2]);
                vbus_pending = std::max(vbus_pending, scp_out_floor_mv);   // the readback keeps the set
                apply_at = now + 50;
            }
            if (tx[1] == accp::kRegScpVset8 && scp_on && scp_set8_only) {
                scp_set_mv = vbus_pending = std::max(scp_floor_mv, tx[2] * 10 + 3000);
                apply_at = now + 50;
            }
            rx[0] = accp::kAck;
            rx[1] = accp::kSpecWriteAckCrc;
            return true;
        }
        if (tx.size() == 6 && tx[0] == 0x1B && tx[2] == 2 && tx[5] == accp::crc8(tx.first(5)) && rx.size() == 2) {
            mwrites.push_back({tx[1], accp::be16(tx[3], tx[4])});
            if (!scp_multi_set || multi_nack) { const std::uint8_t n[1] = {0x03}; rx[0] = n[0]; rx[1] = accp::crc8(n); return true; }
            regs[tx[1]] = tx[3];
            regs[tx[1] + 1] = tx[4];
            if (tx[1] == 0xB8 && scp_on && !multi_deaf) {
                scp_set_mv = vbus_pending = std::max(scp_floor_mv, accp::be16(tx[3], tx[4]));
                apply_at = now + 50;
            }
            rx[0] = accp::kAck;
            rx[1] = accp::kSpecWriteAckCrc;
            return true;
        }
        return false;
    }
    std::vector<std::pair<std::uint8_t, int>> mwrites;   // multi-byte writes: register, 16-bit value
    std::vector<std::uint8_t> reads;
    std::vector<std::pair<std::uint8_t, std::uint8_t>> writes;
    bool xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) override {
        for (auto b : tx) sent.push_back(b);
        xfer_times.push_back(now);
        now += 5;   // the exchange takes a few ms on the wire
        if (accp_charger) return accp_xfer(tx, rx);
        if (int(xfer_times.size()) <= afc_fail_first) return false;
        if (!afc_ok || dp != Drive::V0p6 || tx.size() != 1) return false;
        if (afc_needs_open && !open) return false;   // the short is still closed
        if (tx[0] == 0x46) { vbus_pending = 9000; apply_at = now + 100; }
        else if (tx[0] == 0x79) { vbus_pending = 12000; apply_at = now + 100; }
        if (!rx.empty()) rx[0] = 0x00;
        return true;
    }
    void reset_bus() override {
        resets++;
        resetting = true;
        reset_until = now + 500;
        dp = dm = Drive::V0;
        open = hsb_open = false;
        continuous = false;
        vbus_pending = rest_mv;
        apply_at = now + 100;
    }
    bool reset_busy() override { return now < reset_until; }   // the 500 ms hold of dpdm::start_reset
    // The ACCP timeout exit: the lines go passive without a 0 V step; one line per ACCP exit.
    int idles = 0;
    struct AccpExitLog { bool timeout; int vbus_mv; std::uint32_t ms; };
    std::vector<AccpExitLog> accp_exits;
    void idle_bus() override { idles++; }
    void log_accp_exit(bool timeout, int vbus_mv, std::uint32_t ms) override { accp_exits.push_back({timeout, vbus_mv, ms}); }

    // VOOC: the charger sends the queued command frames one per vooc_rx call (vooc_raw: whole 9-bit frames, first).
    std::vector<std::uint8_t> vooc_cmds;
    std::vector<int> vooc_raw;
    std::size_t vooc_i = 0, vooc_raw_i = 0;
    std::uint32_t vooc_last_rx_ms = 0;   // fake clock of the last frame handed out
    std::uint32_t vooc_wake_ms = 0, vooc_after_ms = 0;   // the last wake; the frames come this long after it
    std::uint32_t vooc_edge_ms = 0;                      // D+ moves once (no frame) this long after each wake (0 = never)
    std::uint32_t vooc_edged = UINT32_MAX;
    int vooc_rx(std::uint32_t) override {
        if (vooc_edge_ms && vooc_edged != vooc_wake_ms && now - vooc_wake_ms >= vooc_edge_ms) { vooc_edged = vooc_wake_ms; return k2::vooc::kEdges; }
        if (wakes < vooc_wake_needed || now - vooc_wake_ms < vooc_after_ms) return -1;
        if (vooc_raw_i < vooc_raw.size()) { vooc_last_rx_ms = now; return vooc_raw[vooc_raw_i++]; }
        if (vooc_i >= vooc_cmds.size()) return -1;
        vooc_last_rx_ms = now;
        return vooc_cmds[vooc_i++] << 1;   // adapter frame: 8 command bits + a trailing 0
    }

    // Advance the clock one millisecond at a time, polling the engine after each.
    void run(k2::fc::Engine& e, std::uint32_t ms) {
        for (std::uint32_t i = 0; i < ms; i++) {
            now++;
            update_open();
            e.poll();
        }
    }
};
