// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The e-marker scan as a wire sequence: the real src/drivers/fusb302.cpp runs against a fake FUSB302 (register
// file, TX/RX FIFOs, an ordered event log), a fake GPIO log (K2_HOST_PINS seam in k2/drivers/regs.hpp) and a
// fake cable that only answers when the physical conditions hold. The expected Vconn sequence is the
// one of the C implementation at b79ce3d (src/fusb302.c emarker_read / scan_orientation), with one
// deliberate difference: the later attempts ask again with the other variants of the attempt table
// (k2/pd/emk_variant.hpp: PD 3.x + SVDM 2.0, PD 3.x + SVDM 1.0, PD 2.0 + SVDM 1.0).
//
//   - Vconn mode (nothing attached): PC14/PC15/PC13 high, POWER 0x0F, SWITCHES0/1 per orientation,
//     40 ms of VCONN, then three Discover Identity attempts; afterwards PC13 low, Rd back on.
//   - Sniff mode (a source is attached): CC switches, VCONN and Rd are never touched.
#include <utility>
#include "test_util.h"
#include "k2/core/fmt.hpp"
#include "k2/core/rescan.hpp"
#include "k2/core/port_cable.hpp"
#include "k2/core/survey.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/drivers/i2c.hpp"
#include "k2/drivers/i2c_retry.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/fastcharge/pd_exit.hpp"
#include "k2/pd/cable_fact.hpp"
#include "k2/pd/pd_crc.hpp"
#include "k2/pd/pdtrace.hpp"
#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <deque>
#include <string>
#include <vector>

#include "../src/drivers/fusb302_internal.hpp"   // detail::g_st: the driver state the tests reset

using namespace k2;

namespace {

std::vector<std::string> g_log;        // ordered: GPIO and chip register events
std::vector<std::string> g_usb_fmt;    // the raw K2LOG format strings (usb::log_fmt), for fixed-text-in-format checks
std::uint32_t g_ms = 1000;
unsigned g_delay_ms_calls = 0;   // systick::delay_ms() calls (a blocking wait: a stepped state machine must not use it)
bool g_pin[3];                          // PC13, PC14, PC15
std::uint8_t g_reg[256];
int g_line_mv = 1600;   // level of the measured line when STATUS0.COMP is armed (a source Rp over a sink Rd)
int g_line_mv_cc[2] = {-1, -1};   // per-line override (index 0 = CC1, 1 = CC2, selected by SWITCHES0 MEAS); -1 = use g_line_mv
// A source that shows its Rp only to a sink (g_rd_model on): the level of each line depends on whether the K2's own Rd (SWITCHES0
// PDWN1 = CC1, PDWN2 = CC2) is on it. Overrides both of the above while on.
bool g_rd_model;
int g_lvl_rd[2] = {0, 0};     // line level with the K2's Rd on that line
int g_lvl_nord[2] = {0, 0};   // line level with no Rd on it (a floating or coupled net)
int g_lvl_ra1 = -1;           // CC1 level while PC13 holds the Ra on it and no Rd of ours is there (-1 = g_lvl_nord[0])
std::vector<std::uint8_t> g_txfifo;
std::deque<std::uint8_t> g_rx;
std::deque<std::uint8_t> g_ia_script;   // INTERRUPTA (0x3E) values handed out one per read (clear-on-read), then g_reg[0x3E]
bool g_auto_txsent;                    // every TX_START reports TXSENT once (a source that GoodCRCs everything)
bool g_retryfail;                      // a TX_START nothing answers reports RETRYFAIL (the chip's retries ran out), as on hardware
std::uint32_t g_vconn_since;           // ms when VCONN started flowing (0 = not)
std::vector<std::string> g_usb;
std::uint16_t g_mark;                  // the pin mark (backup register DR21): survives the "warm resets" the tests simulate
bool g_i2c_fail;                       // every chip register access fails (the bus is dead)
// The chip's error bits (k2/pd/fusb_err.hpp). g_vconn_fault_st1: STATUS1 bits (OCP 0x01, OVRTEMP 0x02) that read as set while the
// chip's VCONN switch is closed, and latch I_OCP_TEMP (INTERRUPTA bit 7) once. g_collide_tx: every TX_START raises I_COLLISION
// (INTERRUPT bit 1) and sends nothing. g_st1_extra: STATUS1 bits always set (RX_FULL 0x10). INTERRUPT's bits 1 and 3 clear on read.
std::uint8_t g_vconn_fault_st1;
bool g_collide_tx;
std::uint8_t g_st1_extra;
int g_crc_chk_clear_reads;   // the next N STATUS0 reads show CRC_CHK clear (the frame is still arriving), then it is set
std::deque<bool> g_crc_chk_script;   // per STATUS0 read, first: CRC_CHK set (true) or clear; then the knobs below
bool g_crc_chk_off;   // STATUS0 CRC_CHK reads clear (a frame still arriving, or one with a bad CRC); otherwise set (the frame in the FIFO is whole)
// The source's answer to an SOP frame (a PD message from transmit()) when the chip raises no TXSENT: its GoodCRC with the
// sent MessageID lands in the RX FIFO (hardware 2026-11-12, Get_Source_Cap_Extended), or `lead` lands there instead.
struct SrcAck { bool gcrc_rx = false; bool lead_only = false; std::uint16_t lead = 0; int acks = 0; } g_src;
// The source's PHY retry: an SOP message the K2 did not GoodCRC (SWITCHES1 Auto-CRC off when it landed) is sent again ~1 ms later
// (nRetryCount 2). The fake sends it once Auto-CRC is on and the FIFO has read empty once (the copy and the retry are two frames,
// never a backlog), within kPhyRetryMs of the original; a newer SOP message or a reset of the world cancels it.
struct PhyRetry { std::vector<std::uint8_t> bytes; std::uint32_t at_ms = 0; bool pending = false; bool seen_empty = false; int sent = 0; } g_phy;
constexpr std::uint32_t kPhyRetryMs = 4;
// A frame the chip is still receiving: its token is in the FIFO, STATUS0 shows the CRC_CHK of the frame before for `stale_looks` more
// reads, and what is read past the token is `under`, the bytes earlier frames left in the FIFO. Whole (`frame`) at `done_ms`, unless
// it was read into: then `rest` stays (three misreads in the soaks of 2026-12-24).
void (*g_before_crc_on)() = nullptr;   // called once before SWITCHES1 turns Auto-CRC on
struct Arriving { std::vector<std::uint8_t> frame, under, rest; std::uint32_t done_ms = 0; int stale_looks = 0; bool on = false, spoilt = false; } g_arr;
void arrive() {   // the last byte is in
    if (!g_arr.on || std::int32_t(g_ms - g_arr.done_ms) < 0) return;
    g_arr.on = false;
    const auto& b = g_arr.spoilt ? g_arr.rest : g_arr.frame;
    g_rx.insert(g_rx.end(), b.begin(), b.end());
}
int g_gcrc_late;   // > 0: I_GCRCSENT comes up after this many INTERRUPTB reads

// The CC nets as the ADC sees them (what adc::latest_cc returns): a physical model for the silent-cable-chip probe. The
// PLUS-coupling bias on CC2, the chip's VCONN switch (SWITCHES0 bit4 = CC1, bit5 = CC2) and a cable chip's Ra (~1 kohm)
// on one line. All levels are the 2026-11-11 hardware numbers: a bare CC1 reads ~2870 mV under VCONN, a bare CC2 ~3275 mV,
// a line with the cable's Ra ~2644 mV. Off by default: the stub then reports "no sweep" as before.
struct AdcWorld {
    bool on = false;
    int pulldown = 0;            // 0 none, 1 or 2: the cable's Ra on that line
    int idle1 = 6, bias2 = 1692; // idle levels (mV)
    int vconn_open1 = 2870, vconn_open2 = 3275, vconn_loaded = 2644;
    bool plus_held = false;      // PLUS clamps the CC2 net to ~2 mV and loads a VCONN source on it a little (assumed ~47 mV)
    int rp1 = -1, rp2 = -1;      // a source's Rp: the level of that line without VCONN (mV), -1 = none
};
AdcWorld g_adc;
std::uint16_t adc_raw(int mv) { return std::uint16_t((mv * 4096 + 1650) / 3300); }
int adc_line_mv(int line) {
    const bool vconn = (g_reg[0x02] & (line == 1 ? 0x10 : 0x20)) != 0;
    const bool pd = g_adc.pulldown == line;
    if (vconn) return pd ? g_adc.vconn_loaded : line == 1 ? g_adc.vconn_open1 : g_adc.plus_held ? g_adc.vconn_open2 - 47 : g_adc.vconn_open2;
    if (line == 1) return g_adc.rp1 >= 0 ? g_adc.rp1 : pd ? 0 : g_adc.idle1;
    if (g_adc.rp2 >= 0) return g_adc.rp2;
    return g_adc.plus_held ? 2 : pd ? 0 : g_adc.bias2;
}

// The cable under test.
struct Cable {
    int cc = 1;                         // wire the e-marker sits on (1 or 2); VCONN must go on the other
    bool answers_pd3 = true;
    bool answers_pd2 = true;
    int tx_seen = 0;
    int answered = 0;
    bool vendor = false;                // also GoodCRCs other SOP' VDMs; the vendor command 22D9:31 gets an ACK with two VDOs
    std::vector<unsigned> vendor_ids;   // MessageID of every such request
    int vendor_vconn_ms = -1;           // VCONN age at the last such request
    bool vendor_drop = false;           // ... but then no GoodCRC at all: RETRYFAIL
    bool ack_only = false;              // GoodCRCs every Discover Identity (a powered chip) but never answers it
    bool only_pd3_svdm1 = false;        // a real cable (hardware 2026-11-11): acknowledges only a PD 3.x header with SVDM 1.0 (VDM 0xFF008001)
    int drop_di = 0;                    // the first N Discover Identity requests a powered cable sees get no GoodCRC (a flaky e-marker)
    bool real_vdos = false;             // answers as a 240 W USB4 cable (hardware 2026-11-25), cable VDO in the layout of the SVDM asked
    int last_id = -1;                   // MessageID of the last answered Discover Identity; a repeat is GoodCRC'd and dropped
    std::vector<unsigned> req_hdr;      // PD header (low 16 bits) of every later request of a session
    std::vector<std::uint32_t> req_vdm; // VDM header of every such request
    // The full read (cable_scan_full): a plug per SOP, answering structured requests after the scan's identity.
    bool full = false;
    bool active = false;                // the SOP' identity is an active cable (ID header type 4, VDO 2 follows)
    std::uint32_t vdo2 = 0x46553000u;   // 70 C max, 85 C shutdown, U3 power code 3
    struct Plug {
        bool answers = true;            // GoodCRCs at all; false: RETRYFAIL (a passive cable has no SOP'')
        int svids = 0;                  // Discover SVIDs: 0 ACK, 1 NAK, 2 GoodCRC and nothing else
        std::vector<std::uint32_t> svid_vdos;                   // the ACK's objects, two SVIDs each
        std::vector<std::pair<unsigned, std::uint32_t>> modes;  // svid, first mode VDO; an SVID not listed gets a NAK
    } plug[2];
    struct Req { bool pp; unsigned cmd, id, svid; };
    std::vector<Req> reqs;
} g_cable;

std::string hex(unsigned v) { char b[16]; std::snprintf(b, sizeof b, "%02X", v); return b; }

void log(const std::string& s) { g_log.push_back(s); }

void update_vconn() {
    const bool on = g_pin[1] && g_pin[2] && (g_reg[0x02] & 0x30) != 0;   // PC13 is an Ra, not a VCONN switch (emk_ra.hpp)
    if (on && !g_vconn_since) g_vconn_since = g_ms;
    if (!on) { g_vconn_since = 0; g_cable.last_id = -1; }                // unpowered, the e-marker forgets its MessageID
}

void push_frame(std::uint8_t token, std::uint16_t header, const std::vector<std::uint32_t>& dos) {
    g_rx.push_back(token);
    g_rx.push_back(std::uint8_t(header));
    g_rx.push_back(std::uint8_t(header >> 8));
    for (std::uint32_t d : dos)
        for (int i = 0; i < 4; i++) g_rx.push_back(std::uint8_t(d >> (8 * i)));
    std::uint32_t crc = 0xFFFFFFFFu;   // the real frame check sequence: the driver drops a frame that fails it
    for (std::size_t i = g_rx.size() - 2 - 4 * dos.size(); i < g_rx.size(); i++) crc = k2::pd::crc32_step(crc, g_rx[i]);
    crc = ~crc;
    for (int i = 0; i < 4; i++) g_rx.push_back(std::uint8_t(crc >> (8 * i)));
    const bool good_crc = dos.empty() && (header & 0x801Fu) == 0x0001u;
    if ((token & 0xE0) == 0xE0 && !good_crc) {   // an SOP message from the far end: the K2's chip GoodCRCs it only with Auto-CRC on
        g_phy.pending = !(g_reg[0x03] & 0x04);
        g_phy.seen_empty = false;
        g_phy.at_ms = g_ms;
        if (g_phy.pending) g_phy.bytes.assign(g_rx.end() - std::ptrdiff_t(3 + 4 * dos.size() + 4), g_rx.end());
        else g_reg[0x3F] |= 0x01;   // I_GCRCSENT
    }
}

// A structured request of the full read, SOP' (12 12 1B 1B) or SOP'' (12 1B 12 1B). The SOP' Discover Identity is the scan's own
// and stays with the code in tx_start; SOP'' answers identity too (an active cable's second plug).
bool full_reply() {
    if (g_txfifo.size() < 11) return false;
    const bool pp = g_txfifo[1] == 0x1B;
    const unsigned cmd = g_txfifo[7] & 0x1F;
    if (!pp && cmd == 1) return false;
    const unsigned svid = g_txfifo[9] | (unsigned(g_txfifo[10]) << 8);
    g_cable.reqs.push_back({pp, cmd, unsigned((g_txfifo[6] >> 1) & 7u), svid});
    const Cable::Plug& p = g_cable.plug[pp ? 1 : 0];
    if (!p.answers) { g_ia_script.push_back(0x10); return true; }   // RETRYFAIL
    g_ia_script.push_back(0x04);                                    // TXSENT
    const std::uint8_t token = pp ? 0xA0 : 0xC0;
    push_frame(token, 0x0101, {});                                  // GoodCRC
    const unsigned rev = (g_txfifo[5] >> 6) & 3u;
    const unsigned svdm = (g_txfifo[8] & 0x20) ? 0xA000u : 0x8000u;
    auto reply = [&](unsigned vdm_svid, unsigned type, const std::vector<std::uint32_t>& dos) {   // type 1 ACK, 2 NAK
        std::vector<std::uint32_t> w{(vdm_svid << 16) | svdm | (type << 6) | cmd};
        w.insert(w.end(), dos.begin(), dos.end());
        push_frame(token, std::uint16_t(0x0F | 0x100 | (rev << 6) | (unsigned(w.size()) << 12)), w);
    };
    if (cmd == 1) {
        std::vector<std::uint32_t> id{((g_cable.active ? 4u : 3u) << 27) | 0x05ACu, 0, 0x12340005u, (3u << 9) | (2u << 5) | 2u};
        if (g_cable.active) id.push_back(g_cable.vdo2);
        reply(0xFF00, 1, id);
    } else if (cmd == 2) {
        if (p.svids == 0) reply(0xFF00, 1, p.svid_vdos);
        else if (p.svids == 1) reply(0xFF00, 2, {});
    } else if (cmd == 3) {
        for (const auto& m : p.modes)
            if (m.first == svid) { reply(svid, 1, {m.second}); return true; }
        reply(svid, 2, {});
    }
    return true;
}

// Every message the K2 starts, for the cases that look at a whole attach's traffic.
struct Rec { bool on = false; std::vector<std::pair<std::uint32_t, std::vector<std::uint8_t>>> tx; } g_rec;
void (*g_on_air)() = nullptr;   // called once while the next SOP message of the K2's is on the wire
bool g_before_ack = false;      // ... and what it sends lands before the GoodCRC of that message
// What the cable does when TX_START is written.
void tx_start() {
    if (g_rec.on) g_rec.tx.emplace_back(g_ms, g_txfifo);
    if ((g_src.gcrc_rx || g_src.lead_only) && g_txfifo.size() >= 7 && g_txfifo[0] == 0x12 && g_txfifo[3] == 0x13) {
        const unsigned id = (g_txfifo[6] >> 1) & 7u;   // header bits 11..9
        if (g_before_ack && g_on_air) std::exchange(g_on_air, nullptr)();
        if (g_src.lead_only) push_frame(0xE0, g_src.lead, {});
        else push_frame(0xE0, std::uint16_t(0x0001 | (2u << 6) | (id << 9)), {});   // GoodCRC, src/dfp
        ++g_src.acks;
        if (g_on_air) std::exchange(g_on_air, nullptr)();
        return;
    }
    ++g_cable.tx_seen;
    const bool is_di = g_txfifo.size() == 14 && g_txfifo[10] == 0xFF && g_txfifo[9] == 0x00 && (g_txfifo[8] & 0x1F) == 0 &&
                       g_txfifo[7] == 0x01;   // the VDM header 0xFF00xx01: Discover Identity
    const bool pd3 = is_di && g_txfifo[5] == 0x8F;
    const bool pd2 = is_di && g_txfifo[5] == 0x4F;
    const bool svdm1 = g_txfifo.size() > 8 && !(g_txfifo[8] & 0x20);   // VDM header bit 13 clear: structured VDM version 1.0
    const bool recognised = !g_cable.only_pd3_svdm1 || (g_txfifo.size() > 8 && g_txfifo[5] == 0x8F && svdm1);
    const unsigned vconn_line = g_cable.cc == 1 ? 0x20 : 0x10;       // VCONN on the other CC
    const unsigned tx_line = g_cable.cc == 1 ? 0x01 : 0x02;          // BMC to the cable's wire
    const bool powered = g_vconn_since && g_ms - g_vconn_since >= 25;
    const bool routed = (g_reg[0x02] & 0x30) == vconn_line && (g_reg[0x03] & 0x03) == tx_line;
    if (!powered || !routed) return;
    if (g_cable.full && full_reply()) return;
    if (!pd3 && !pd2 && g_cable.vendor && g_txfifo.size() >= 11) {   // a later request of a cable session
        const std::uint32_t vdm = g_txfifo[7] | (g_txfifo[8] << 8) | (g_txfifo[9] << 16) | (std::uint32_t(g_txfifo[10]) << 24);
        g_cable.vendor_ids.push_back((g_txfifo[6] >> 1) & 7u);
        g_cable.req_hdr.push_back(g_txfifo[5] | (g_txfifo[6] << 8));
        g_cable.req_vdm.push_back(vdm);
        g_cable.vendor_vconn_ms = int(g_ms - g_vconn_since);
        if (g_cable.vendor_drop || !recognised) {                                  // nothing comes back: the chip's retries run out
            g_ia_script.push_back(0x10);                              // INTERRUPTA RETRYFAIL
            return;
        }
        ++g_cable.answered;
        g_ia_script.push_back(0x04);                                  // INTERRUPTA TXSENT: the chip saw the GoodCRC
        push_frame(0xC0, 0x0101, {});                                 // GoodCRC
        if ((vdm >> 16) == 0x22D9 && (vdm & 0x1F) == 31)
            push_frame(0xC0, std::uint16_t(0x0F | 0x100 | (2u << 6) | (3u << 12)),
                       {(vdm & ~(3u << 6)) | (1u << 6), 0xAB01CD02u, 7u});
        return;
    }
    if (g_cable.ack_only && is_di) {                                  // acknowledged, never answered
        g_ia_script.push_back(0x04);                                  // INTERRUPTA TXSENT: the chip saw the GoodCRC
        push_frame(0xC0, 0x0101, {});
        return;
    }
    if ((pd3 && !g_cable.answers_pd3) || (pd2 && !g_cable.answers_pd2) || !(pd3 || pd2) || !recognised) return;
    if (g_cable.drop_di > 0) { --g_cable.drop_di; return; }
    const int msg_id = (g_txfifo[6] >> 1) & 7;
    if (msg_id == g_cable.last_id) { push_frame(0xC0, 0x0101, {}); return; }   // a retransmission: GoodCRC, then dropped
    g_cable.last_id = msg_id;
    ++g_cable.answered;
    push_frame(0xC0, 0x0101, {});                                     // GoodCRC from the cable
    const std::uint16_t rev = pd3 ? (2u << 6) : (1u << 6);
    std::vector<std::uint32_t> id{svdm1 ? 0xFF008041u : 0xFF00A041u, ((g_cable.active ? 4u : 3u) << 27) | 0x05ACu, 0, 0x12340005u,
                                  (3u << 9) | (2u << 5) | 2u};
    if (g_cable.real_vdos) id = {svdm1 ? 0xFF008041u : 0xFF00A841u, 0x1C600000u, 0, 0, svdm1 ? 0x00082652u : 0x000A2644u};
    if (g_cable.active) id.push_back(g_cable.vdo2);
    push_frame(0xC0, std::uint16_t(0x0F | 0x100 | rev | (unsigned(id.size()) << 12)), id);   // Discover Identity ACK, the version of the question
}

}  // namespace

namespace k2 {

namespace reg {
bool host_pin(Port p, std::uint8_t n, HostPin op, unsigned) {
    if (p != Port::C || n < 13 || n > 15) {
        log(std::string("PIN other ") + std::to_string(unsigned(p)) + "." + std::to_string(n));
        return false;
    }
    const char* name = n == 13 ? "PC13" : n == 14 ? "PC14" : "PC15";
    bool& v = g_pin[n - 13];
    switch (op) {
        case HostPin::Set: v = true; log(std::string(name) + "=1"); break;
        case HostPin::Clear: v = false; log(std::string(name) + "=0"); break;
        case HostPin::Read: return v;
        case HostPin::Mode: break;
    }
    update_vconn();
    return v;
}
}  // namespace reg

namespace i2c {
FusbSpeed g_speed = FusbSpeed::Fast;   // reset_world() marks the boot bus check done; the bus-check tests clear it
int g_slow_only_fail;                   // 1: every access fails or reads back wrong while the timing is Fast (the fast timing does not work on this board)
unsigned g_recover_calls;
unsigned g_read_calls;
FusbSpeed g_speed_at_recover = FusbSpeed::Unchecked;
bool g_recover_clears_fail;
int g_fail_reg = -1;                  // a register whose reads NACK while the rest of the bus answers
void recover(Bus) {
    g_recover_calls++;
    g_speed_at_recover = g_speed;
    if (g_recover_clears_fail) g_i2c_fail = false;
}
void set_fusb_speed(FusbSpeed s) { g_speed = s; }
FusbSpeed fusb_speed() { return g_speed; }
Stats stats(Bus) { return {}; }
int g_fifo_naks;                       // the next FIFO writes that NAK on a data byte (the chip took part of the frame)
bool write(Bus, std::uint8_t, std::uint8_t reg, std::span<const std::uint8_t> d) {
    if (g_i2c_fail) return false;
    if (reg == 0x43 && g_fifo_naks > 0) {
        g_fifo_naks--;
        g_txfifo.assign(d.begin(), d.begin() + std::ptrdiff_t(d.size() / 2));   // half a frame in the FIFO
        log("FIFO NAK");
        return false;
    }
    if (g_slow_only_fail && g_speed != FusbSpeed::Slow) return false;
    if (reg == 0x03 && (d[0] & 0x04) && !(g_reg[0x03] & 0x04) && g_before_crc_on) std::exchange(g_before_crc_on, nullptr)();
    if (reg == 0x43) {
        g_txfifo.assign(d.begin(), d.end());
        std::string s = "FIFO";
        for (std::uint8_t b : d) s += " " + hex(b);
        log(s);
        return true;
    }
    const std::uint8_t v = d.empty() ? 0 : d[0];
    log("W " + hex(reg) + "=" + hex(v));
    g_reg[reg] = v;
    if (reg == 0x0C && (v & 0x01)) g_reg[0x02] = 0x03;   // SW_RES: the chip is back at its power-on SWITCHES0, Rd on both lines
    if (reg == 0x06 && (v & 0x01) && g_collide_tx) {   // CC busy: I_COLLISION, nothing sent
        g_reg[0x42] |= 0x02;
        if (g_on_air) std::exchange(g_on_air, nullptr)();
    }
    else if (reg == 0x06 && (v & 0x01)) {
        const int answered = g_cable.answered;
        const std::size_t rx = g_rx.size();
        tx_start();
        if (g_auto_txsent) g_reg[0x3E] |= 0x04;
        else if (g_retryfail && g_cable.answered == answered && g_rx.size() == rx && g_ia_script.empty()) g_ia_script.push_back(0x10);
    }
    if (reg == 0x02 && (v & 0x30) && g_vconn_fault_st1) g_reg[0x3E] |= 0x80;   // the switch trips: I_OCP_TEMP
    if (reg == 0x07 && (v & 0x04)) g_rx.clear();
    update_vconn();
    return true;
}
bool read(Bus, std::uint8_t, std::uint8_t reg, std::span<std::uint8_t> out) {
    g_read_calls++;
    if (g_i2c_fail || int(reg) == g_fail_reg) return false;
    if (g_slow_only_fail && g_speed != FusbSpeed::Slow) {
        if (g_slow_only_fail == 1) return false;
        log("R " + hex(reg));
        for (auto& b : out) b = std::uint8_t(g_reg[reg] ^ 0x10);   // 2: a bit read wrong
        return true;
    }
    arrive();
    if (reg == 0x43 && g_arr.on && g_rx.empty()) {
        g_arr.spoilt = true;
        for (auto& b : out) {
            b = g_arr.under.empty() ? 0 : g_arr.under.front();
            if (!g_arr.under.empty()) g_arr.under.erase(g_arr.under.begin());
        }
        return true;
    }
    if (reg == 0x43) {
        for (auto& b : out) {
            b = g_rx.empty() ? 0 : g_rx.front();
            if (!g_rx.empty()) g_rx.pop_front();
        }
        return true;
    }
    if (reg == 0x41 && g_rx.empty() && g_phy.pending && (g_reg[0x03] & 0x04)) {   // the PHY retry, after one empty look with Auto-CRC on
        if (g_ms - g_phy.at_ms > kPhyRetryMs) g_phy.pending = false;   // too late: the source's retries ran out
        else if (!g_phy.seen_empty) g_phy.seen_empty = true;
        else {
            g_phy.pending = false;
            ++g_phy.sent;
            log("PHY RETRY");
            g_reg[0x3F] |= 0x01;   // the chip GoodCRCs it
            g_rx.insert(g_rx.end(), g_phy.bytes.begin(), g_phy.bytes.end());
        }
    }
    if (reg == 0x41) {   // RX_EMPTY, and the error bits the tests set
        out[0] = std::uint8_t((g_rx.empty() && !g_arr.on ? 0x20 : 0x00) | g_st1_extra | ((g_reg[0x02] & 0x30) ? g_vconn_fault_st1 : 0));
        return true;
    }
    log("R " + hex(reg));
    for (auto& b : out) b = g_reg[reg];
    if (reg == 0x40 && g_arr.on) {
        if (g_arr.stale_looks > 0) { --g_arr.stale_looks; out[0] |= 0x10; }
    } else if (reg == 0x40 && !g_crc_chk_script.empty()) {
        if (g_crc_chk_script.front()) out[0] |= 0x10;
        g_crc_chk_script.pop_front();
    } else if (reg == 0x40 && g_crc_chk_clear_reads > 0) --g_crc_chk_clear_reads;
    else if (reg == 0x40 && !g_crc_chk_off) out[0] |= 0x10;   // CRC_CHK
    if (reg == 0x3F) {   // clear on read; g_gcrc_late: the chip's GoodCRC goes out after that many more reads
        g_reg[0x3F] = 0;
        if (g_gcrc_late > 0 && --g_gcrc_late == 0) g_reg[0x3F] = 0x01;
    }
    if (reg == 0x3E && !g_ia_script.empty()) { out[0] = g_ia_script.front(); g_ia_script.pop_front(); }
    if (reg == 0x3E && g_auto_txsent) g_reg[0x3E] = 0;   // clear-on-read
    if (reg == 0x3E) g_reg[0x3E] &= std::uint8_t(~0x90);   // I_OCP_TEMP and I_RETRYFAIL clear on read
    if (reg == 0x42) g_reg[0x42] &= std::uint8_t(~0x0A);   // I_COLLISION and I_ALERT clear on read
    if (reg == 0x40 && (g_reg[0x40] & 0x20)) {   // COMP: the measured line is above the MDAC threshold (MEASURE[5:0] x 42 mV)
        const int thr = (g_reg[0x04] & 0x3F) * 42;
        const int meas = (g_reg[0x02] & 0x0C) == 0x08 ? 1 : (g_reg[0x02] & 0x0C) == 0x04 ? 0 : -1;   // MEAS_CC2 / MEAS_CC1 (SWITCHES0 bits 3:2)
        int mv = meas == 0 && g_line_mv_cc[0] >= 0 ? g_line_mv_cc[0]
               : meas == 1 && g_line_mv_cc[1] >= 0 ? g_line_mv_cc[1] : g_line_mv;
        if (g_rd_model && meas >= 0) mv = (g_reg[0x02] & (1u << meas)) ? g_lvl_rd[meas] : g_lvl_nord[meas];
        if (g_rd_model && meas == 0 && g_pin[0] && g_lvl_ra1 >= 0 && !(g_reg[0x02] & 1u)) mv = g_lvl_ra1;
        if (mv <= thr) for (auto& b : out) b &= std::uint8_t(~0x23);   // no Rp: COMP and BC_LVL both read 0
    }
    return true;
}
}  // namespace i2c

namespace systick {
std::uint32_t millis() { return g_ms; }
std::uint32_t micros() { return g_ms * 1000u; }
void delay_ms(std::uint32_t ms) { g_delay_ms_calls++; g_ms += ms; }
void delay_us(std::uint32_t us) { g_ms += (us + 999u) / 1000u; }
}  // namespace systick

bool g_bus_powered = false;   // no USB host, VBUS on the measured port feeds the K2
namespace power_source {
bool decided() { return true; }
bool bus_powered() { return g_bus_powered; }
}  // namespace power_source

namespace usb {
void log(std::string_view m) { k2::strpack::expect_plain(m); g_usb.emplace_back(m); }
void log_fmt(const char* fmt, ...) {
    char b[160];
    std::va_list ap;
    va_start(ap, fmt);
    k2::fmt::vformat(b, fmt, ap);   // as on the device: packed %s arguments decode
    va_end(ap);
    g_usb.emplace_back(b);
    g_usb_fmt.emplace_back(fmt);
}
}  // namespace usb

namespace adc {
bool latest_cc(std::uint16_t& cc1, std::uint16_t& cc2) {   // the CC nets; no sweep unless a test turns the AdcWorld model on
    if (!g_adc.on) return false;
    cc1 = adc_raw(adc_line_mv(1));
    cc2 = adc_raw(adc_line_mv(2));
    return true;
}
}  // namespace adc

namespace pinmark {   // the backup register that survives a warm reset
std::uint16_t read() { return g_mark; }
void write(std::uint16_t raw) { g_mark = raw; log("MARK " + hex(raw >> 8) + hex(raw & 0xFF)); }
}  // namespace pinmark

}  // namespace k2

namespace {

void reset_world() {
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear(); g_rx.clear(); g_txfifo.clear(); g_ia_script.clear(); g_auto_txsent = false;
    g_retryfail = false;
    for (auto& r : g_reg) r = 0;
    g_pin[0] = false; g_pin[1] = true; g_pin[2] = true;      // idle: PC13 low, PC14/PC15 high
    g_vconn_since = 0;
    g_ms = 1000;
    g_line_mv = 1600;
    g_line_mv_cc[0] = g_line_mv_cc[1] = -1;
    g_rd_model = false;
    g_lvl_rd[0] = g_lvl_rd[1] = g_lvl_nord[0] = g_lvl_nord[1] = 0;
    g_lvl_ra1 = -1;
    g_cable = Cable{};
    g_adc = AdcWorld{};
    g_i2c_fail = false;
    i2c::g_speed = i2c::FusbSpeed::Fast; i2c::g_slow_only_fail = 0;
    i2c::g_recover_calls = 0; i2c::g_read_calls = 0;
    i2c::g_speed_at_recover = i2c::FusbSpeed::Unchecked;
    i2c::g_recover_clears_fail = false;
    i2c::g_fail_reg = -1;
    i2c::g_fifo_naks = 0;
    k2::fusb302::detail::g_st.bus_guard.reset();
    g_vconn_fault_st1 = 0;
    g_collide_tx = false;
    g_st1_extra = 0;
    g_crc_chk_off = false;
    g_crc_chk_clear_reads = 0;
    g_crc_chk_script.clear();
    k2::fusb302::detail::g_st.rx_crc_bad = k2::fusb302::detail::g_st.rx_aged = 0;   // the log lines are one per power of two
    k2::fusb302::detail::g_st.rx_wait_on = false;
    k2::fusb302::detail::g_st.cc_open = false;                  // a detach gap an earlier test left open (a boot never has one)
    g_src = SrcAck{};
    g_arr = Arriving{};
    g_on_air = nullptr;
    g_before_ack = false;
    g_phy = PhyRetry{};
    g_gcrc_late = 0;
    g_reg[0x02] = 0x03;                                      // PDWN1|PDWN2 (Rd), nothing measured
    g_reg[0x03] = 0x20;                                      // passive: SPECREV=01, Auto-CRC off
}

bool usb_has(const char* needle) {
    for (const auto& s : g_usb) if (s.find(needle) != std::string::npos) return true;
    return false;
}

// Row B item 6: a K2LOG format string carries its fixed text itself (a %s is cut at 12 bytes on the device).
bool usb_fmt_has(const char* needle) {
    for (const auto& s : g_usb_fmt) if (s == needle) return true;
    return false;
}

// Position of `s` in the log at or after `from`, or -1.
int find_from(const std::string& s, std::size_t from = 0) {
    for (std::size_t i = from; i < g_log.size(); i++) if (g_log[i] == s) return int(i);
    return -1;
}

// The sequence of one orientation as b79ce3d wrote it, up to the first TX_START.
const char* kDi3 = "FIFO 12 12 1B 1B 86 8F 10 01 A0 00 FF FF 14 FE";
const char* kDi2 = "FIFO 12 12 1B 1B 86 4F 10 01 80 00 FF FF 14 FE";
const char* kDi3Svdm1 = "FIFO 12 12 1B 1B 86 8F 10 01 80 00 FF FF 14 FE";   // PD 3.x header, SVDM 1.0 VDM header 0xFF008001

std::vector<std::string> orientation_prefix(const char* sw0, const char* sw1) {
    // read_emarker() closes the CC switches and starts VCONN (old: one BSRR), then each orientation
    // repeats it (old: the BSRR at the top of scan_orientation) before POWER and the two SWITCHES.
    // Before any of that the pre-scan POWER / SWITCHES0 / SWITCHES1 are read back for the restore.
    return {"R 0B", "R 02", "R 03", "PC14=1", "PC15=1", "PC13=0", "PC14=1", "PC15=1", "PC13=0", "W 0B=0F", sw0, sw1};
}

bool starts_with(const std::vector<std::string>& hay, std::size_t at, const std::vector<std::string>& seq) {
    if (at + seq.size() > hay.size()) return false;
    for (std::size_t i = 0; i < seq.size(); i++) if (hay[at + i] != seq[i]) return false;
    return true;
}

// Attempt: TX_FLUSH, RX_FLUSH with the passive CONTROL1 (0x67), three interrupt reads, FIFO write, TX_START.
std::vector<std::string> attempt(const char* di) {
    return {"W 06=40", "W 07=67", "R 42", "R 3E", "R 3F", di, "W 06=01"};
}

void test_cable_on_cc1_orientation_a() {
    reset_world();
    g_cable.cc = 1;                                          // VCONN on CC2, BMC on CC1: orientation A
    const bool found = fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
    CHECK_EQ(found, true);
    CHECK_EQ(g_cable.answered, 1);                           // the PD 3.0 attempt of A already works
    std::vector<std::string> want = orientation_prefix("W 02=24", "W 03=25");
    for (const auto& s : attempt(kDi3)) want.push_back(s);
    CHECK_EQ(starts_with(g_log, 0, want), true);
    // Restore: PC13 low, Rd on both lines (no active CC: nothing measured), Auto-CRC off (passive), FIFOs flushed.
    CHECK_EQ(find_from("PC13=1"), -1);
    const int tx_at = find_from(kDi3);
    const int restore_sw0 = find_from("W 02=03", tx_at);
    CHECK_EQ(restore_sw0 > 0, true);
    CHECK_EQ(find_from("W 03=20", restore_sw0) > 0, true);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(g_pin[1], true);
    CHECK_EQ(g_pin[2], true);
    CHECK_EQ(usb_has("Response on Orientation A"), true);
    CHECK_EQ(usb_has("E-Marker detected: VID=0x05AC"), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
}

void test_cable_on_cc2_orientation_b() {
    reset_world();
    g_cable.cc = 2;                                          // A fails (no answer), B works
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    // A: both attempts, nobody answered.
    std::vector<std::string> a = orientation_prefix("W 02=24", "W 03=25");
    CHECK_EQ(starts_with(g_log, 0, a), true);
    const int a1 = find_from(kDi3);
    const int a2 = find_from(kDi2, a1 + 1);                  // the PD 2.0 retry (deliberate change)
    CHECK_EQ(a1 > 0, true);
    CHECK_EQ(a2 > a1, true);
    // B follows A with its own switches, still with PC13 high.
    const int b = find_from("W 02=18", a2);
    CHECK_EQ(b > a2, true);
    CHECK_STR(g_log[b + 1].c_str(), "W 03=26");
    CHECK_STR(g_log[b - 1].c_str(), "W 0B=0F");
    CHECK_EQ(g_cable.answered >= 1, true);
    CHECK_EQ(usb_has("Response on Orientation B"), true);
}

void test_pd2_only_cable_answers_the_retry() {
    reset_world();
    g_cable.cc = 1;
    g_cable.answers_pd3 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 5);                            // PD 3.x + SVDM 2.0 and 1.0 unanswered, PD 2.0 + SVDM 1.0 answered, 2 re-asks
    CHECK_EQ(find_from(kDi2) > find_from(kDi3Svdm1), true);
    CHECK_EQ(find_from(kDi3Svdm1) > find_from(kDi3), true);
}

// A real cable (a Baseus 100 W C-to-C, hardware 2026-11-11) acknowledges only a PD 3.x message header with a structured VDM
// version 1.0 header (0xFF008001): it is the second variant, found on the second attempt, and PD 2.0 is never sent.
void test_svdm1_only_cable_answers_the_second_variant() {
    reset_world();
    g_cable.cc = 1;
    g_cable.only_pd3_svdm1 = true;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 4);                            // SVDM 2.0 unanswered, SVDM 1.0 answered, SVDM 2.0 asked twice more
    CHECK_EQ(g_cable.answered, 1);
    const int a1 = find_from(kDi3);
    const int a2 = find_from(kDi3Svdm1);
    CHECK_EQ(a1 > 0, true);
    CHECK_EQ(a2 > a1, true);
    CHECK_EQ(find_from(kDi2), -1);                           // answered before the PD 2.0 variant
    CHECK_EQ(usb_has("Response on Orientation A"), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
}

// The same cable on the other orientation: A spends all three variants, B answers its second.
void test_svdm1_only_cable_on_orientation_b() {
    reset_world();
    g_cable.cc = 2;
    g_cable.only_pd3_svdm1 = true;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 7);                            // 3 silent on A, 2 on B, 2 re-asks of the first variant on B
    CHECK_EQ(usb_has("Response on Orientation B"), true);
}

// A cable that answers the first variant sees exactly what it saw before the table grew: one message, nothing after it.
void test_first_variant_cable_sees_one_request() {
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 1);
    CHECK_EQ(find_from(kDi3Svdm1), -1);
    CHECK_EQ(find_from(kDi2), -1);
}

// The log line names the whole combination of the attempt (the chip's TXSENT is reported for every attempt here).
void test_attempt_log_names_header_revision_and_svdm_version() {
    reset_world();
    g_auto_txsent = true;
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(usb_has("sw0=0x24 attempt 0 (PD 3.0, SVDM 2.0): SOP' GoodCRC"), true);
    CHECK_EQ(usb_has("sw0=0x24 attempt 1 (PD 3.0, SVDM 1.0): SOP' GoodCRC"), true);
    CHECK_EQ(usb_has("sw0=0x24 attempt 2 (PD 2.0, SVDM 1.0): SOP' GoodCRC"), true);
    CHECK_EQ(usb_has("sw0=0x18 attempt 2 (PD 2.0, SVDM 1.0): SOP' GoodCRC"), true);
}

void test_no_cable_scans_both_orientations_and_restores() {
    reset_world();
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(g_cable.tx_seen, 6);                            // 2 orientations x 3 variants
    CHECK_EQ(usb_has("No E-Marker detected"), true);
    CHECK_EQ(g_pin[0], false);                               // VCONN off again
    CHECK_EQ(g_reg[0x02], 0x03);
    CHECK_EQ(g_reg[0x03], 0x20);
    // Two orientations, each at least 40 ms plus three 80 ms windows of polling.
    CHECK_EQ(g_ms - 1000 >= 2 * (40 + 3 * 80), true);
}

void test_vconn_needs_pc13_and_the_far_line() {
    // Mutation guards for the fake itself: a cable does not answer without VCONN on the right line.
    reset_world();
    g_cable.cc = 1;
    g_pin[0] = true; g_pin[1] = true; g_pin[2] = true;
    g_reg[0x02] = 0x18;                                      // VCONN on CC1 = the cable's own wire
    g_reg[0x03] = 0x25;
    g_vconn_since = 1;
    g_txfifo = {0x12, 0x12, 0x1B, 0x1B, 0x86, 0x8F, 0x10, 0x01, 0xA0, 0x00, 0xFF, 0xFF, 0x14, 0xFE};
    i2c::write_reg(i2c::Bus::Fusb, 0x22, 0x06, 0x01);
    CHECK_EQ(g_cable.answered, 0);
}

void test_inline_gate_refuses_unconfirmed_vconn() {
    reset_world();
    fusb302::set_inline(true);
    g_log.clear();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(g_cable.tx_seen, 0);
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(usb_has("Refused"), true);
    fusb302::set_inline(false);
}

void test_sniff_never_touches_cc_or_vconn() {
    reset_world();
    g_cable.cc = 1;
    g_log.clear();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Sniff), false);   // nothing heard yet
    CHECK_EQ(g_cable.tx_seen, 0);                            // never transmits
    CHECK_EQ(g_pin[0], false);                               // PC13 (VCONN) stays low
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(find_from("PC14=0"), -1);
    CHECK_EQ(find_from("PC15=0"), -1);
    CHECK_EQ(g_reg[0x02], 0x03);                             // Rd still on
    for (const auto& s : g_log) {
        CHECK_EQ(s.rfind("W 02", 0) == 0 || s.rfind("W 03", 0) == 0 || s.rfind("W 0B", 0) == 0 ||
                 s.rfind("W 06", 0) == 0 || s.rfind("FIFO", 0) == 0, false);
    }
    CHECK_EQ(g_log.size(), 0u);                              // passive CONTROL1 already receives SOP': no write at all
    CHECK_EQ(usb_has("no VCONN injection"), true);
}


}  // namespace

// A failed scan leaves the chip exactly as it found it: the SWITCHES0 value of an attached sink
// (Rd on both lines, CC1 measured) and BMC routing come back, not a reconstruction from a guess.
void test_failed_scan_restores_the_pre_scan_state() {
    reset_world();
    g_reg[0x02] = 0x07;                                      // PDWN1|PDWN2|MEAS_CC1: attached on CC1
    g_reg[0x03] = 0x21;                                      // SPECREV=01 | TX on CC1, Auto-CRC off
    g_reg[0x0B] = 0x0F;                                      // all blocks powered
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(g_reg[0x02]), 0x07);
    CHECK_EQ(int(g_reg[0x03]), 0x21);
    CHECK_EQ(int(g_reg[0x0B]), 0x0F);
    CHECK_EQ(g_pin[0], false);                               // VCONN off
    // And a second scan after the failed one still works.
    g_cable.answers_pd3 = true;
    g_cable.answers_pd2 = true;
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(g_reg[0x02]), 0x07);
    CHECK_EQ(int(g_reg[0x03]), 0x21);                        // TX back on CC1, not left on the scan's VCONN pin
    CHECK_EQ(int(g_reg[0x0B]), 0x0F);
    CHECK_EQ(g_pin[0], false);                               // VCONN off after a successful scan too
}

// START asks the driver whether an awake source's Rp is on the wire before it talks on CC: the C135 hard-reset
// 180 ms after Rd when the VCONN scan had put SOP' traffic on its CC mid Rp cycle (hardware 2026-11-03).
void test_rp_on_line_sees_a_source_and_leaves_the_chip_alone() {
    reset_world();
    fusb302::init();
    g_line_mv = 0;                                           // nothing drives either line
    g_reg[0x40] = 0x20;
    const std::uint8_t sw0 = g_reg[0x02], mdac = g_reg[0x04];
    CHECK_EQ(fusb302::rp_on_line(), false);
    CHECK_EQ(int(g_reg[0x02]), int(sw0));                    // measure switch and threshold back as they were
    CHECK_EQ(int(g_reg[0x04]), int(mdac));
    g_line_mv = 3300;                                        // an unloaded source Rp (the C135 before Rd)
    CHECK_EQ(fusb302::rp_on_line(), true);
    CHECK_EQ(int(g_reg[0x02]), int(sw0));
    CHECK_EQ(int(g_reg[0x04]), int(mdac));
    CHECK_EQ(g_pin[0], false);                               // never any VCONN or TX from this check
    CHECK_EQ(find_from("W 06=01"), -1);
}

// Passive detach: no Rp for 500 ms, or VBUS below 3.0 V for 1 s. The order on the wire is
// RESET=0x03, SWITCHES0=0, then the passive profile again.
void attach_on_cc1() {
    reset_world();
    g_reg[0x40] = 0x20;                                      // STATUS0.COMP: Rp on the measured line
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }  // 2 Hz detect
}

void test_detach_on_cc_loss_after_500ms() {
    attach_on_cc1();
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    g_reg[0x40] = 0x00;
    g_log.clear();
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }      // 400 ms: still attached
    CHECK_EQ(find_from("W 0C=02"), -1);
    for (int i = 0; i < 6; i++) { g_ms += 20; fusb302::poll(); }       // past 500 ms
    const int rst = find_from("W 0C=02");
    CHECK_EQ(rst >= 0, true);
    const int sw0 = find_from("W 02=00", std::size_t(rst));
    CHECK_EQ(sw0 > rst, true);
    CHECK_EQ(find_from("W 07=67", std::size_t(sw0)) > sw0, true);      // passive CONTROL1 again
    CHECK_EQ(usb_has("Detach"), true);
}

void test_detach_on_low_vbus_after_1s() {
    attach_on_cc1();
    fusb302::sink_vbus(5000); fusb302::poll();   // VBUS was there: only then does losing it mean a detach
    g_log.clear();
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(2000); fusb302::poll(); }   // 800 ms
    CHECK_EQ(find_from("W 0C=02"), -1);
    for (int i = 0; i < 15; i++) { g_ms += 20; fusb302::sink_vbus(2000); fusb302::poll(); }   // > 1 s
    CHECK_EQ(find_from("W 0C=02") >= 0, true);
}

void test_vbus_zero_throughout_is_no_detach() {
    // QA: a charger on the top port, VBUS read 0 mV the whole time, flapped attach/detach. With Rp on
    // the line and VBUS never seen, nothing may detach.
    attach_on_cc1();
    g_log.clear();
    for (int i = 0; i < 400; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }   // 8 s
    CHECK_EQ(find_from("W 0C=02"), -1);
    CHECK_EQ(usb_has("Detach"), false);
}

// loop.txt: laptop (Type-C current only) -> K2 -> Pixel. Inline starts, the line never reads in the sink
// band (Rd not visible, BC_LVL=3): no detach, the Pixel keeps charging.
void test_inline_never_seeing_a_sink_is_not_a_detach() {
    attach_on_cc1();
    g_log.clear();
    fusb302::set_inline(true);
    g_reg[0x40] = 0x23;                                  // COMP + BC_LVL=3
    for (int i = 0; i < 250; i++) { g_ms += 20; fusb302::sink_vbus(4850); fusb302::sink_cc(3300, 100); fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=02"), -1);
    CHECK_EQ(fusb302::inline_mode(), true);
}

// No PD caps 1 s after attach: a plain Type-C source, current from the Rp level (BC_LVL).
void test_typec_only_source_after_one_second_without_caps() {
    reset_world();
    fusb302::init();                                     // earlier tests leave Passive latched; only a detach/init clears it
    fusb302::set_inline(false);
    g_reg[0x40] = 0x22;                                  // COMP + BC_LVL=2 (our Rd on, Pixel's Rd in parallel)
    std::uint32_t t0 = 0, found = 0;
    for (int i = 0; i < 200 && !found; i++) {
        g_ms += 20;
        if (i == 30) g_reg[0x40] = 0x23;                 // Rd off inline: the divider reads BC_LVL=3
        fusb302::sink_vbus(4850);
        fusb302::poll();
        if (!t0 && fusb302::active_cc()) t0 = g_ms;
        if (fusb302::typec_ma()) found = g_ms;
        else if (t0) CHECK_EQ(g_ms - t0 < 3100, true);   // decided within about 3 s of attach
    }
    CHECK_EQ(t0 != 0, true);
    CHECK_EQ(int(fusb302::typec_ma()), 3000);            // highest level since attach
}

// The laptop sent its caps before the K2 listened and a Pixel is behind it: PD traffic or inline means a PD
// source, never "Type-C only", however long the caps stay unseen.
void test_no_typec_only_with_pd_traffic_or_inline() {
    for (int mode = 1; mode >= 0; mode--) {   // 1: inline, nothing seen; 0: a PS_RDY seen, no caps (the attach carries over)
        reset_world();
        fusb302::set_inline(false);
        g_reg[0x40] = 0x23;
        std::uint32_t t0 = 0;
        for (int i = 0; i < 400; i++) {
            g_ms += 20;
            fusb302::sink_vbus(4850);
            fusb302::poll();
            if (!t0 && fusb302::active_cc()) {
                t0 = g_ms;
                if (mode == 0) { const std::uint8_t none[1] = {0}; fusb302::feed(0, 0x0006 | (2 << 6), std::span<const std::uint8_t>(none, 0)); }
                else fusb302::set_inline(true);
            }
        }
        CHECK_EQ(t0 != 0, true);
        CHECK_EQ(int(fusb302::typec_ma()), 0);
        CHECK_EQ(fusb302::pd_traffic(), mode == 0);
    }
}

void test_inline_drops_rd_and_detects_the_sink_leaving() {
    attach_on_cc1();
    g_log.clear();
    fusb302::set_inline(true);
    CHECK_EQ(find_from("W 02=04") >= 0, true);          // measure only: no Rd of ours on the line
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(1500, 100); fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=02"), -1);                  // the sink's Rd is there: attached
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(3300, 100); fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=02"), -1);                  // 400 ms without a sink: still waiting
    for (int i = 0; i < 8; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(3300, 100); fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=02") >= 0, true);           // past 500 ms: detach
    CHECK_EQ(usb_has("the sink left"), true);
    CHECK_EQ(fusb302::inline_mode(), true);              // the latch is the Link's (held kInlineHoldMs): a detach does not clear it
    fusb302::set_inline(false);
}

// OnePlus 15 on SuperVOOC through the K2, an A-to-C cable whose Rp hangs on VBUS (hardware 2026-12-31): CC1 at 799 and 788 mV under 9.4 and
// 7.1 A read as "the sink left". While the load flows it did not; once it stops, an open line is a detach after 500 ms as before.
void test_inline_load_holds_the_attach_and_an_unplug_ends_it() {
    attach_on_cc1();
    const auto ticks = [](int n, int vbus, int cc1, bool load) {
        for (int i = 0; i < n; i++) { g_ms += 20; fusb302::set_inline(true, load); fusb302::sink_vbus(vbus); fusb302::sink_cc(cc1, 80); fusb302::poll(); }
    };
    ticks(5, 8727, 815, true);
    g_log.clear();
    ticks(200, 8695, 799, true);
    ticks(500, 8666, 788, true);
    CHECK_EQ(usb_has("Detach"), false);
    CHECK_EQ(int(fusb302::active_cc()), 1);
    for (const auto& s : g_log) {
        CHECK_COND(s != "W 06=01");                      // nothing sent
        if (s.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoul(s.substr(5), nullptr, 16) & 0x33ul, 0ul);   // no Rd, no VCONN
    }
    ticks(24, 5280, 3085, false);                        // the phone is pulled: 480 ms
    CHECK_EQ(usb_has("the sink left"), false);
    ticks(3, 5280, 3085, false);
    CHECK_EQ(usb_has("the sink left"), true);
    fusb302::set_inline(false);
}

// The inline listen hunt (pd::RxHunt): the scan latched CC2 by its levels, the BMC runs on CC1. VBUS is up (a PPS contract) and
// nothing decodes on CC2: the receiver moves to CC1 (MEAS only: no Rd, no VCONN, nothing sent) and stays once frames decode.
// Inline, the far end plugs in after the attach: the scan took the cable's Ra net (CC1) while CC2 read open Rp. The sink's Rd
// pulls CC2 into the window next to the Ra level: the Ra rule re-picks CC2 well before the caps (hardware 2026-11-24).
void test_inline_ra_net_repicked_when_the_sink_appears() {
    reset_world();
    fusb302::init();
    fusb302::set_inline(true);
    fusb302::sink_cc(558, 3300);
    g_reg[0x40] = 0x23;
    g_line_mv_cc[1] = 100;                               // at scan time the comparator sees CC1 only
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::sink_cc(558, 3300); fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    g_line_mv_cc[1] = 1702;
    int at = -1;
    for (int i = 0; i < 10 && at < 0; i++) {
        g_ms += 10;
        fusb302::sink_cc(558, 1702);
        fusb302::poll();
        if (fusb302::active_cc() == 2) at = (i + 1) * 10;
    }
    CHECK_EQ(at > 0 && at <= 60, true);
    fusb302::set_inline(false);
}

void test_inline_listen_moves_to_the_line_that_carries_bmc() {
    reset_world();
    fusb302::init();
    fusb302::set_inline(false);
    fusb302::sink_cc(1600, 1600);
    g_reg[0x40] = 0x23;
    g_line_mv_cc[0] = 100;                               // at scan time the comparator sees CC2 only
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    fusb302::set_inline(true);
    g_line_mv_cc[0] = 1600;
    g_log.clear(); g_usb.clear();
    unsigned id = 0;
    for (int i = 0; i < 200; i++) {                      // 4 s
        g_ms += 20;
        fusb302::sink_vbus(9000);
        fusb302::sink_cc(1600, 1600);
        if ((g_reg[0x02] & 0x0C) == 0x04 && i % 5 == 0)  // the source's PS_RDY, heard on CC1 only
            push_frame(0xE0, std::uint16_t(0x0006 | 2u << 6 | 1u << 8 | (id++ & 7u) << 9), {});
        fusb302::poll();
    }
    CHECK_EQ(usb_has("[PD] Listen CC2 -> CC1"), true);
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(fusb302::pd_traffic(), true);
    int moves = 0;
    for (const auto& s : g_usb) moves += s.find("[PD] Listen") != std::string::npos;
    CHECK_EQ(moves, 1);
    for (const auto& s : g_log) {
        CHECK_COND(s != "W 06=01");                      // nothing sent
        if (s.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoul(s.substr(5), nullptr, 16) & 0x33ul, 0ul);   // no Rd, no VCONN
    }
    fusb302::set_inline(false);
}

// The hunt never pulls a right pick off before its first frame: the caps arrive 900 ms after VBUS on the scanned line.
void test_inline_listen_keeps_a_right_line_with_slow_caps() {
    reset_world();
    fusb302::init();
    fusb302::set_inline(false);
    fusb302::sink_cc(1600, 1600);
    g_reg[0x40] = 0x23;
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    fusb302::set_inline(true);
    g_usb.clear();
    unsigned id = 0;
    for (int i = 0; i < 300; i++) {                      // 6 s, VBUS at vSafe5V from the first tick
        g_ms += 20;
        fusb302::sink_vbus(5000);
        fusb302::sink_cc(1600, 1600);
        if ((g_reg[0x02] & 0x0C) == 0x04 && i >= 45 && i % 25 == 20)   // heard on CC1 only, the first at 900 ms
            push_frame(0xE0, std::uint16_t(0x0006 | 2u << 6 | 1u << 8 | (id++ & 7u) << 9), {});
        fusb302::poll();
    }
    CHECK_EQ(usb_has("[PD] Listen"), false);
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(fusb302::pd_traffic(), true);
    fusb302::set_inline(false);
}

// Inline (a real sink on the other port): after the sink left, the line stays at SWITCHES0 = 0 (no Rd in
// plain boot) and a charger that shows up is found by the next scan, with no hold delaying it.
void test_inline_rd_stays_off_after_a_detach_then_comes_back() {
    attach_on_cc1();
    fusb302::set_inline(true);
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(1500, 100); fusb302::poll(); }
    g_log.clear();
    g_reg[0x40] = 0x00;                                  // the charger side goes quiet with the sink
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(3300, 100); fusb302::poll(); }
    const int rst = find_from("W 0C=02");
    CHECK_EQ(rst >= 0, true);
    CHECK_EQ(find_from("W 0C=03"), -1);                                 // never SW_RES
    CHECK_EQ(find_from("W 02=03"), -1);                                 // no Rd
    g_reg[0x40] = 0x20;                                  // a charger shows up right away
    g_log.clear(); g_usb.clear();
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    CHECK_EQ(find_from("W 02=03"), -1);
    fusb302::set_inline(false);
}

// The hand-back's silence (k2/core/handback.hpp, user decision 2026-12-13): after its Hard Reset a pinned K2 keeps the Rd
// off when the inline latch clears with the far sink still there, through a detach inside the reset's gap; only a detach
// pd::kHandbackQuietMs after the reset ends it.
void power_cycle_forget_pin();
void test_handback_silence_keeps_the_pin_off_until_a_real_detach() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::init();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);                       // the pin's Rd
    fusb302::set_inline(true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(g_reg[0x02] & 3), 0);                       // the latch drops it
    fusb302::handback_silence();
    fusb302::set_inline(false);                              // the latch clears, the far sink still there
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(g_reg[0x02] & 3), 0);                       // no Rd back, so no self-hold Request
    CHECK_EQ(fusb302::sink_downstream(), true);
    g_reg[0x40] = 0x00;                                      // a CC loss inside the reset's gap: a detach, silence kept
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::handback_silent(), true);
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(g_reg[0x02] & 3), 0);                       // back on the line, still silent
    g_ms += pd::kHandbackQuietMs;
    g_reg[0x40] = 0x00;                                      // the charger side really goes: the silence ends with it
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::handback_silent(), false);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);                       // the pin is back for the next attach
    power_cycle_forget_pin();
}

void test_inline_hold_ends_with_rd_back_even_when_nothing_is_there() {
    attach_on_cc1();
    fusb302::set_inline(true);
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(3300, 100); fusb302::poll(); }
    g_reg[0x40] = 0x00;                                  // nothing on the line at all
    g_log.clear();
    for (int i = 0; i < 85; i++) { g_ms += 20; fusb302::poll(); }      // 1.7 s: the hold is over
    CHECK_EQ(find_from("W 02=03"), -1);                  // plain boot: Rd never comes back (passive)
    fusb302::set_inline(false);                          // the Link's latch outlives the detach: this test ends it
}

// Plain boot is the passive state: after a detach SWITCHES0 is left at 0 (no Rd); a cheap charger
// that needs Rd is served by the sink boot modes (PLUS / OK held at power-up).
void test_source_alone_gets_rd_back_after_a_detach() {
    attach_on_cc1();
    CHECK_EQ(fusb302::inline_mode(), false);
    g_reg[0x40] = 0x00;                                  // charger unplugged
    g_log.clear();
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    const int rst = find_from("W 0C=02");
    CHECK_EQ(rst >= 0, true);
    std::string last_sw0;                                // what the line is left at after the detach
    for (std::size_t i = std::size_t(rst); i < g_log.size(); i++)
        if (g_log[i].rfind("W 02=", 0) == 0) last_sw0 = g_log[i];
    CHECK_STR(last_sw0.c_str(), "W 02=00");              // plain boot: no Rd after a detach either, listen only
    g_reg[0x40] = 0x20;                                  // charger plugged in again
    g_usb.clear();
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }      // 0.8 s: the scan finds it, no hold
    CHECK_EQ(usb_has("Active CC detected"), true);
}

void test_good_vbus_and_rp_keep_the_attach() {
    attach_on_cc1();
    g_log.clear();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=02"), -1);
}

// ---- Rd-window re-check on fresh ADC levels (the cold-boot case) ----
// The attach scan runs ~1 s after reset, before the UI has fed sink_cc() any ADC levels, so its
// cross-check saw -1/-1 and latched whatever the comparator saw. Attach on CC2 with unknown levels.
void attach_cc2_unknown_levels() {
    reset_world();
    fusb302::sink_cc(-1, -1);                        // cold boot: no ADC levels yet
    g_line_mv_cc[0] = 100; g_line_mv_cc[1] = 1600;   // the comparator sees Rp only on CC2 at scan time
    g_reg[0x40] = 0x23;                               // COMP + BC_LVL=3
    fusb302::init();
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    // the driver's re-check rate-limit timestamp survives this reset_world (g_ms restarts at 1000): jump past it, further each
    // time, so a later case is never inside the window an earlier one left behind
    static std::uint32_t jump = 100000;
    g_ms = jump;
    jump += 20000;
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(usb_has("CC override"), false);          // unknown levels: the scan could not cross-check
    g_log.clear(); g_usb.clear();
}

void detach_and_forget_levels() {
    g_line_mv_cc[0] = g_line_mv_cc[1] = 100;
    g_reg[0x40] = 0x00;                               // no Rp anywhere: the 500 ms rule detaches
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::sink_cc(-1, -1);
}

// Fresh ADC levels arrive while CC2 is attached and no PD message was decoded on it yet: the Rd window
// names CC1 (1678 mV against an open 3307 mV), so the attach moves to CC1, applied like a fresh attach
// (switches, SWITCHES0 measure bit, SWITCHES1 routing, a new session), and the override is logged.
void test_rd_window_recheck_moves_a_wrongly_latched_line_on_fresh_levels() {
    attach_cc2_unknown_levels();
    const auto session0 = fusb302::session();
    g_line_mv_cc[0] = 1600; g_line_mv_cc[1] = 3300;   // the comparator agrees now: CC1 live, CC2 open Rp
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_cc(1678, 3307); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(usb_has("[FUSB302] CC override"), true);
    CHECK_EQ(int(g_reg[0x02]), 0x04);                 // SWITCHES0: MEAS_CC1, no Rd (plain passive boot)
    CHECK_EQ(int(g_reg[0x03] & 0x03), 0x01);          // SWITCHES1: BMC/TX routed to CC1 (phy::sw1)
    CHECK_EQ(fusb302::session() != session0, true);   // a new attach session: the PD state was reset
    // stable: the same levels no longer name another line, the override fired once
    g_usb.clear();
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_cc(1678, 3307); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(usb_has("CC override"), false);
    CHECK_EQ(usb_has("Detach"), false);               // Rp on the new line keeps the attach
    detach_and_forget_levels();
}

// Negative: levels (408, 1) on an attached CC2 name CC1 now (the attached line reads low), but the comparator sees no Rp
// on CC1 here (g_line_mv_cc[0] 100 mV), so nothing moves; a forced debug line is an explicit choice.
void test_rd_window_recheck_ignores_ambiguous_levels_and_a_forced_line() {
    attach_cc2_unknown_levels();
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_cc(408, 1); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(usb_has("CC override"), false);
    fusb302::set_force_line(2);                       // pd-reread --line 2: never overridden
    g_line_mv_cc[0] = 1600; g_line_mv_cc[1] = 3300;
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_cc(1678, 3307); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(usb_has("CC override"), false);
    fusb302::set_force_line(0);
    detach_and_forget_levels();
}

// Negative: once a PD message was decoded on the attached line, CC is never touched again.
void test_rd_window_recheck_never_runs_after_pd_traffic() {
    attach_cc2_unknown_levels();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0801912Cu});   // Source_Capabilities: 5 V 3 A
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::pd_traffic(), true);
    g_line_mv_cc[0] = 1600; g_line_mv_cc[1] = 3300;
    g_usb.clear();
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_cc(1678, 3307); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(int(g_reg[0x02] & 0x0C), 0x08);          // still measuring CC2
    CHECK_EQ(usb_has("CC override"), false);
    detach_and_forget_levels();
}

// The late attach (NOVOO -> K2 -> Legion side port): attached on CC2, which
// reads 0 mV (the inline sink's second Rd grounds it), while CC1 reads 1678 mV (Rp over the sink's Rd). The plain Rd-window
// rule calls a low other net ambiguous, so the K2 sat on CC2 for 630 ms until the no-Rp detach. The override now moves a
// line that itself reads low to the live net next to it, the comparator confirming.
void test_rd_window_recheck_moves_a_low_attached_line_to_the_live_net() {
    attach_cc2_unknown_levels();
    g_line_mv_cc[0] = 1600; g_line_mv_cc[1] = 0;      // the comparator: Rp on CC1, nothing on CC2
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::sink_cc(1678, 0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(usb_has("[FUSB302] CC override"), true);
    CHECK_EQ(usb_has("Detach"), false);               // moved before the 500 ms no-Rp rule
    detach_and_forget_levels();
}

// main_loop's passes over `ms` milliseconds: each takes the next step of a CC scan in flight.
void pass_ms(unsigned ms) {
    while (ms--) { ++g_ms; fusb302::scan_continue(); }
}

// `pd attach` on the line the passive scan picked: our Rd on it and no Rp answers (Xiaomi 120W USB-A in a receptacle with one CC
// line, 2026-12-19). The other line gets the Rd once before the port is called gone; with the Rp there, the attach stays.
void test_pd_attach_tries_the_other_line_once() {
    for (const bool other_has_rp : {true, false}) {
        attach_cc2_unknown_levels();
        fusb302::sink_vbus(5000);                         // VBUS still up: the Rd seek (VBUS dark only) stays out of it
        fusb302::unit_attach(false);
        fusb302::try_other_line_once();
        g_line_mv_cc[1] = 0;
        g_line_mv_cc[0] = other_has_rp ? 1600 : 0;
        g_usb.clear();
        for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::poll(); fusb302::service(); if (usb_has("Detach")) break; }
        CHECK_EQ(usb_has("Rd tries CC1"), true);
        CHECK_EQ(usb_has("Detach"), !other_has_rp);
        if (other_has_rp) CHECK_EQ(int(fusb302::active_cc()), 1);
        fusb302::rd_for_run(false);
        fusb302::sink_vbus(-1);
        detach_and_forget_levels();
    }
    // Without the ask the plain rule stands.
    attach_cc2_unknown_levels();
    fusb302::sink_vbus(5000);
    fusb302::unit_attach(false);
    g_line_mv_cc[1] = 0;
    g_line_mv_cc[0] = 1600;
    g_usb.clear();
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::poll(); fusb302::service(); if (usb_has("Detach")) break; }
    CHECK_EQ(usb_has("Detach: no Rp on the active line"), true);
    CHECK_EQ(usb_has("Rd tries"), false);
    fusb302::rd_for_run(false);
    fusb302::sink_vbus(-1);
    detach_and_forget_levels();
}

// The second half of the late attach: after a no-Rp detach the scan used to wait for the 25-poll tick (up to 500 ms; 350 ms
// in the capture, past Source_Caps / Request / Accept). Now the line is scanned on the next poll at least kScanKickMinMs
// after the last scan. The levels are unknown here, so only the detach + scan path can find the other line.
void test_a_no_rp_detach_rescans_on_the_next_poll() {
    attach_cc2_unknown_levels();
    g_line_mv_cc[0] = 1600; g_line_mv_cc[1] = 0;      // the partner's Rp moved to CC1; no ADC levels to name it
    int polls = 0;
    for (; polls < 60 && !usb_has("Detach"); polls++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Detach: no Rp on the active line"), true);
    g_usb.clear();
    int after = 0;
    for (; after < 30 && !usb_has("Active CC detected"); after++) { pass_ms(20); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    CHECK_EQ(after <= 4, true);                       // 60 ms min gap + the 20 ms poll: never the old 500 ms tick
    detach_and_forget_levels();
}

// A VBUS-low detach leaves the Rp where it was: the period restarts, so the same line is not latched again on the next poll.
void test_a_vbus_low_detach_keeps_the_plain_scan_period() {
    attach_cc2_unknown_levels();
    fusb302::sink_vbus(5000); fusb302::poll();
    for (int i = 0; i < 70 && !usb_has("Detach"); i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Detach: VBUS low"), true);
    CHECK_EQ(int(fusb302::active_cc()), 0);
    g_usb.clear();
    int after = 0;
    for (; after < 40 && !usb_has("Active CC detected"); after++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(after >= 20, true);                      // ~kScanPeriodMs (25 polls), not the next poll
    CHECK_EQ(usb_has("Active CC detected"), true);    // the steady Rp is latched again on the period
    fusb302::sink_vbus(-1);
    detach_and_forget_levels();
}

// A long redraw stops poll(): the LCD idle hook's scan_service() alone must catch a VBUS rise and attach before the source's
// offers (hardware 2026-11-11: a ~150 ms Home repaint as VBUS appeared, the first frame decoded was a PS_RDY).
void test_scan_service_attaches_on_a_vbus_rise_without_poll() {
    attach_cc2_unknown_levels();
    fusb302::sink_vbus(5000); fusb302::poll();
    for (int i = 0; i < 70 && !usb_has("Detach"); i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Detach: VBUS low"), true);
    g_usb.clear();
    fusb302::scan_service(0);                         // the redraw starts: VBUS still off, the period just restarted
    pass_ms(10); fusb302::scan_service(0);
    CHECK_EQ(usb_has("Active CC detected"), false);
    int ms = 0;
    for (; ms < 200 && !usb_has("Active CC detected"); ms += 10) { pass_ms(10); fusb302::scan_service(5100); }
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(ms <= 70, true);                         // kScanKickMinMs after the last scan, never the 500 ms period
    fusb302::scan_service(5100);                      // attached: a no-op
    CHECK_EQ(int(fusb302::active_cc()), 2);
    fusb302::sink_vbus(-1);
    detach_and_forget_levels();
}

void test_rescan_is_only_the_cc_switch_cycle() {
    attach_on_cc1();
    g_log.clear();
    fusb302::rescan();
    fusb302::rescan_finish();
    int chip = 0;                            // PCxx = the CC switches; anything else is a chip access
    for (const auto& e : g_log) if (e[0] != 'P') chip++;
    CHECK_EQ(chip, 0);
    CHECK_EQ(find_from("PC14=0") >= 0 && find_from("PC14=1") > find_from("PC14=0"), true);
    CHECK_EQ(usb_has("Rescan requested"), true);
}

void test_service_drains_the_fifo_past_the_four_packet_pass() {
    reset_world();
    for (int i = 0; i < 6; i++) push_frame(0xE0, 0x1041, {0x0001912C});   // 6 x Source_Capabilities (5 V 3 A)
    fusb302::on_int_n();
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);   // 4 per pass, a second pass because the FIFO was not empty
}

// A late main loop keeps the frame's INT_N edge (UGREEN 65W, 2026-12-10: a 42 ms remote read in the loop turned 4 ms Accepts into
// 46 ms ones once the 20 ms age limit dropped the stamp); an edge the FIFO was seen empty after stamps nothing.
void test_late_service_keeps_the_edge_stamp() {
    reset_world();
    fusb302::service();                                   // the FIFO seen empty
    const std::uint32_t edge_ms = g_ms;
    push_frame(0xE0, 0x1041, {0x0001912C});
    fusb302::on_int_n();
    g_ms += 42;                                           // the loop is stalled
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(pdtrace::rx_time_us(), edge_ms * 1000u);    // the edge, not the read
    // A stray edge (a GoodCRC the chip consumed), the FIFO seen empty, then a frame whose edge INT_N never made: no stamp.
    g_ms += 10;
    fusb302::on_int_n();
    g_ms += 1;
    fusb302::service();
    g_ms += 5;
    push_frame(0xE0, 0x1041, {0x0001912C});
    fusb302::service();
    CHECK_EQ(pdtrace::rx_time_us(), g_ms * 1000u);       // read time: no edge of its own
}

// A frame the poll finds still arriving (UGREEN Nexode Air, 2026-11-28: the 1 ms poll read a 6-object Source_Capabilities half way, 0 V
// APDO, 40.9 V fixed object) stays in the FIFO until the chip says its CRC was good, or kRxWaitMs passed.
void test_service_leaves_a_frame_still_arriving() {
    reset_world();
    push_frame(0xE0, 0x61A1, {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x0005A12C, 0x0006912C});
    const std::size_t n = g_rx.size();
    g_crc_chk_off = true;
    fusb302::service();
    CHECK_EQ(g_rx.size(), n);   // not read
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(g_rx.size(), n);   // still young
    g_crc_chk_off = false;      // the last byte arrived, CRC good
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(usb_has("CRC bad"), false);
    CHECK_EQ(usb_has("CRC_CHK clear"), false);
}

// CRC_CHK never reading set while the frame is whole and good: read after kRxWaitMs, and said so once.
void test_service_reads_a_good_frame_after_the_wait() {
    reset_world();
    push_frame(0xE0, 0x1041, {0x0001912C});
    g_crc_chk_off = true;
    fusb302::service();
    CHECK_EQ(g_rx.empty(), false);
    g_ms += 4;
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(usb_has("CRC_CHK clear"), true);
}

// A frame whose CRC fails is dropped with the FIFO and one line says so, whether CRC_CHK is clear (a cut-short read, a noisy
// line) or stale-set.
void test_service_drops_a_frame_with_a_bad_crc() {
    reset_world();
    push_frame(0xE0, 0x1041, {0x0001912C});
    g_rx.back() ^= 0x40;   // a bit of the CRC flipped
    fusb302::service();    // CRC_CHK reads set (stale): read, checked, dropped
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(usb_has("rx CRC bad, frame dropped: header 0x1041"), true);
    reset_world();
    push_frame(0xE0, 0x1041, {0x0001912C});
    g_rx.back() ^= 0x40;
    g_crc_chk_off = true;
    fusb302::service();
    CHECK_EQ(g_rx.empty(), false);   // waits first
    g_ms += 4;
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(usb_has("CRC_CHK never set"), true);
    reset_world();
    push_frame(0xE0, 0x1041, {0x0001912C});   // cut short: the misaligned remainder is not a frame either
    g_rx.resize(g_rx.size() - 3);
    fusb302::service();
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(usb_has("rx CRC bad"), true);
}

// A sink Request goes to the source: SOP is Sync-1 Sync-1 Sync-1 Sync-2 (0x12 0x12 0x12 0x13). The
// Sync-1 Sync-1 Sync-3 Sync-3 the driver used is SOP', the cable's address, so a source never ACKed it.
void test_sink_request_goes_out_as_sop_not_sop_prime() {
    reset_world();
    fusb302::init();
    attach_on_cc1();
    const std::uint8_t pdo5v3a[4] = {0x2C, 0x91, 0x01, 0x08};                  // fixed 5 V 3 A
    const std::uint16_t caps_hdr = std::uint16_t(0x1001 | (2u << 6));
    fusb302::feed(0, caps_hdr, pdo5v3a);
    for (int i = 0; i < 5; i++) { g_ms += 2; fusb302::poll(); }
    g_txfifo.clear();
    const pd::Err e = fusb302::sink_request({.pos = 1}, true);
    CHECK_EQ(int(e), int(pd::Err::Ok));
    bool refed = false;
    for (int i = 0; i < 120 && g_txfifo.empty(); i++) {
        g_ms += 5;
        fusb302::poll();
        if (!refed && usb_has("CC closed")) { refed = true; fusb302::feed(0, caps_hdr, pdo5v3a); }   // the source re-announces
    }
    CHECK_EQ(g_txfifo.size() > 8, true);
    if (g_txfifo.size() > 8) {
        CHECK_EQ(int(g_txfifo[0]), 0x12);
        CHECK_EQ(int(g_txfifo[1]), 0x12);
        CHECK_EQ(int(g_txfifo[2]), 0x12);
        CHECK_EQ(int(g_txfifo[3]), 0x13);
    }
}

// The source already has a contract with a device on the other port: its Request was sniffed, but the
// link has not latched inline yet. A trigger must not put a Request on the wire (a hard reset follows).
void test_trigger_refused_after_a_foreign_request_without_inline() {
    reset_world();
    fusb302::init();
    attach_on_cc1();
    const std::uint8_t pdo5v3a[4] = {0x2C, 0x91, 0x01, 0x08};
    fusb302::feed(0, std::uint16_t(0x1001 | (2u << 6)), pdo5v3a);
    const std::uint8_t rdo[4] = {0x2C, 0x91, 0x01, 0x10};                      // pos 1, someone else's Request
    fusb302::feed(0, std::uint16_t(0x1002 | (2u << 6)), rdo);
    for (int i = 0; i < 5; i++) { g_ms += 2; fusb302::poll(); }
    CHECK_EQ(fusb302::inline_mode(), false);
    g_txfifo.clear();
    g_log.clear();
    CHECK_EQ(int(fusb302::sink_request({.pos = 1}, true)), int(pd::Err::Inline));
    for (int i = 0; i < 120; i++) { g_ms += 5; fusb302::poll(); }
    CHECK_EQ(g_txfifo.empty(), true);                                           // no TX at all
    CHECK_EQ(usb_has("[PD] trigger refused: inline (request from another sink)"), true);
    CHECK_EQ(int(fusb302::trigger_refusal()), int(pd::TriggerRefusal::ForeignRequest));
    // A fresh attach is a new session: the old Request no longer counts.
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(fusb302::trigger_refusal()), int(pd::TriggerRefusal::None));
}

void test_passive_30v_physical_identity() {
    reset_world();
    CHECK_EQ(fusb302::init(), true);
    attach_on_cc1();
    const std::vector<std::uint32_t> identity{
        0xff00a041, 0x180022d9, 0, 0x11960000, 0x60082a40
    };
    std::vector<std::uint8_t> body;
    for (auto word : identity) for (unsigned n = 0; n < 4; ++n) body.push_back(word >> (n * 8));
    fusb302::feed(1, 0x518F, body);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    push_frame(0xC0, 0x518F, identity);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_mv, 20000);   // Max VBUS 01b (the old 30 V) is deprecated: 20 V
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
    fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
    auto other = identity;
    other[4] |= 2u << 9;
    push_frame(0xC0, 0x518F, other);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().max_mv, 20000);
    fusb302::set_sop_prime_hook(nullptr);
    g_reg[0x40] = 0;
    for (unsigned i = 0; i < 40; ++i) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::physical_cable().observed, false);
    CHECK_EQ(fusb302::physical_cable().max_mv, 20000);
}

void test_passive_physical_identity_and_source_revision_provenance() {
    reset_world();
    CHECK_EQ(fusb302::init(), true);
    attach_on_cc1();
    push_frame(0xE0, 0x1181, {0x0001912C});
    fusb302::service();
    CHECK_EQ(fusb302::caps().spec_rev, 2);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    const std::vector<std::uint32_t> identity{
        0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (1u << 17) | (3u << 9) | (2u << 5)   // EPR: bit 17, 50 V, 5 A
    };
    std::vector<std::uint8_t> body;
    for (auto word : identity) for (unsigned n = 0; n < 4; ++n) body.push_back(word >> (n * 8));
    fusb302::feed(1, 0x518F, body);
    CHECK_EQ(fusb302::emarker().spec_rev, 2);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    CHECK_EQ(fusb302::physical_cable().max_mv, 20000);
    CHECK_EQ(fusb302::physical_cable().max_ma, 3000);
    push_frame(0xC0, 0x518F, identity);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_mv, 50000);
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);

    const auto revision = pd::make_header(pd::kDataRevision, 1, 2);
    push_frame(0xE0, revision, {0x32170000});
    fusb302::service();
    CHECK_EQ(fusb302::source_revision().valid, false);
    push_frame(0xC0, revision | (1u << 8), {0x32170000});
    fusb302::service();
    CHECK_EQ(fusb302::source_revision().valid, false);
    push_frame(0xE0, revision | (1u << 8), {0x32170000});
    fusb302::service();
    const auto& report = fusb302::source_revision();
    CHECK_EQ(report.valid, true); CHECK_EQ(report.rev_major, 3); CHECK_EQ(report.rev_minor, 2);
    CHECK_EQ(report.ver_major, 1); CHECK_EQ(report.ver_minor, 7);
    CHECK_EQ(g_cable.tx_seen, 0); CHECK_EQ(g_pin[0], false);

    const auto session = fusb302::session();
    g_reg[0x40] = 0;
    for (unsigned i = 0; i < 40; ++i) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::session() != session, true);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    CHECK_EQ(fusb302::source_revision().valid, false);
    attach_on_cc1();
    fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
    push_frame(0xC0, 0x518F, identity);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().observed, false);
    fusb302::set_sop_prime_hook(nullptr);
    CHECK_EQ(fusb302::physical_cable().observed, false); // disarm cannot promote cached spoof-era data
    push_frame(0xC0, 0x51CF, identity);
    fusb302::service();
    CHECK_EQ(fusb302::emarker().spec_rev, 3);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    push_frame(0xC0, 0x518F, identity);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(g_cable.tx_seen, 0); CHECK_EQ(g_pin[0], false);

    reset_world();
    CHECK_EQ(fusb302::init(), true);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    CHECK_EQ(fusb302::physical_cable().max_mv, 20000);
    CHECK_EQ(fusb302::physical_cable().max_ma, 3000);
}

void test_vconn_level_line_is_not_an_active_cc_and_detach_never_soft_resets() {
    reset_world();
    fusb302::init();                                     // forget the previous test's attach
    g_log.clear(); g_usb.clear();
    g_line_mv = 3300;                                    // VCONN / unloaded Rp level, above 2.6 V
    g_reg[0x40] = 0x20;
    g_usb.clear();
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), false);
    g_line_mv = 1595;                                    // a real Rp
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_reg[0x40] = 0x00;                                  // detach
    g_log.clear();
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(find_from("W 0C=03"), -1);                  // SW_RES would put Rd back on both lines
    CHECK_EQ(find_from("W 0C=01"), -1);
}

// A run start presents Rd itself (plain boot has none): on the line that sees Rp, one line at a time while no partner
// is detected, never while a sink is inline; off again when the run ends.
void test_run_start_presents_rd() {
    attach_on_cc1();
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(find_from("W 02=05"), 0);                   // PDWN1 + MEAS_CC1: Rd on the Rp line only
    CHECK_EQ(fusb302::rd_for_run_on(), true);
    g_log.clear();
    fusb302::rd_for_run(false);
    CHECK_EQ(find_from("W 02=04"), 0);                   // measure only again
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    fusb302::set_inline(true);
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), false);          // a sink downstream: refused, nothing written
    CHECK_EQ(find_from("W 02="), -1);
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    fusb302::set_inline(false);
    // nothing attached yet: one line, the one the last attach was on
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(find_from("W 02=01"), 0);
    fusb302::rd_for_run(false);
    CHECK_EQ(find_from("W 02=00") >= 0, true);
}

// A source on one line of the run's scan, modelled per line with and without our Rd (g_rd_model). Returns the ms until the driver
// attaches, -1 past `limit`; no write may ever present Rd on both lines. `sleep_ms` > 0: a sleeping port, silent under Rd until the Rd
// has been on its line that long without a break.
int run_attach_ms(int line, int open_mv, int rd_mv, int limit, int sleep_ms = 0) {
    reset_world();
    fusb302::init();
    g_rd_model = true;
    g_reg[0x40] = 0x22;                                  // STATUS0: COMP (cleared by the model on a silent line), BC_LVL 2
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); }   // the run waits with nothing there
    const int at = line - 1;
    g_lvl_nord[at] = open_mv;
    g_lvl_rd[at] = sleep_ms ? 0 : rd_mv;
    const std::uint32_t from = g_ms;
    std::uint32_t held = 0;                              // since when our Rd has been on the line (0 = it is not)
    int ms = -1;
    while (ms < 0 && int(g_ms - from) <= limit) {
        g_ms += 20; g_reg[0x40] = 0x22; fusb302::poll();
        if (!(g_reg[0x02] & (1 << at))) held = 0;
        else if (!held) held = g_ms;
        if (sleep_ms && held && int(g_ms - held) >= sleep_ms) g_lvl_rd[at] = rd_mv;
        if (usb_has("Active CC detected")) ms = int(g_ms - from);
    }
    if (ms >= 0) {
        CHECK_EQ(usb_has(line == 1 ? "Active CC detected: CC1" : "Active CC detected: CC2"), true);
        CHECK_EQ(int(g_reg[0x02] & 3), line);
    }
    for (const std::string& e : g_log)
        if (e.rfind("W 02=", 0) == 0 && (std::stoi(e.substr(5), nullptr, 16) & 3) == 3) { CHECK_EQ(3, 1); break; }   // never Rd on both
    fusb302::rd_for_run(false);
    g_rd_model = false;
    return ms;
}

// A run start with no line known presents Rd on one line at a time, never both (quirk rd-rd-debug-accessory-latch), and still asks
// both: a source's open Rp on the other line moves the Rd there at once, and a silent wire is asked on each line in turn.
void test_run_rd_is_on_one_line_and_finds_either() {
    for (const int line : {1, 2}) {
        const int plain = run_attach_ms(line, 3300, 900, 2000);      // a cable: the source's one wire
        const int splitter = run_attach_ms(line, 0, 900, 5000);      // no Rp at all until it sees an Rd (rp-after-rd-on-cc1)
        const int asleep = run_attach_ms(line, 3100, 900, 5000, 1700);   // standby pull-up, wakes under a steady Rd (slow-rp-wake)
        std::printf("[run rd] CC%d: plain %d ms, rp-after-rd %d ms, sleeping %d ms\n", line, plain, splitter, asleep);
        CHECK_EQ(plain >= 0 && plain <= 700, true);                  // one scan period, and the pass after the Rd moved
        CHECK_EQ(splitter >= 0 && splitter <= 2600, true);
        CHECK_EQ(asleep >= 0 && asleep <= 4500, true);
    }
}

// With VBUS up the other line is not probed: a floating or coupled level there is no source (our Rd is not on it), and an open Rp
// there (an A-to-C cable's 56k to VBUS) reads the VCONN level and moves the Rd.
void test_run_rd_other_line_with_vbus_up() {
    for (const bool cable : {false, true}) {
        reset_world();
        fusb302::init();
        g_rd_model = true;
        g_reg[0x40] = 0x22;
        for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
        g_usb.clear();
        CHECK_EQ(fusb302::rd_for_run(true), true);
        g_lvl_nord[1] = cable ? 3300 : 1700;                 // CC2, with the run's Rd on CC1
        g_lvl_rd[1] = cable ? 420 : 0;
        for (int i = 0; i < 150; i++) { g_ms += 20; g_reg[0x40] = 0x22; fusb302::sink_vbus(5000); fusb302::poll(); }
        CHECK_EQ(usb_has("Active CC detected: CC2"), cable);
        CHECK_EQ(usb_has("Active CC detected: CC1"), false);
        fusb302::rd_for_run(false);
        g_rd_model = false;
    }
}

// The line a run already attached on is the line its Rd goes back to after a detach (the NOVOO 2C1A cut loop presented both).
void test_run_rd_stays_on_the_known_line_after_a_detach() {
    reset_world();
    fusb302::init();
    g_rd_model = true;
    g_reg[0x40] = 0x22;
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_lvl_nord[1] = 3300; g_lvl_rd[1] = 900;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; g_reg[0x40] = 0x22; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    g_lvl_nord[1] = g_lvl_rd[1] = 0;                     // the source is gone
    g_log.clear(); g_usb.clear();
    for (int i = 0; i < 70; i++) { g_ms += 20; g_reg[0x40] = 0x22; fusb302::poll(); }   // 500 ms no-Rp detach, then the scan
    for (const std::string& e : g_log)
        if (e.rfind("W 02=", 0) == 0 && e != "W 02=00") CHECK_EQ(int(std::stoi(e.substr(5), nullptr, 16) & 3), 2);
    fusb302::rd_for_run(false);
    g_rd_model = false;
}

// Plain boot, nothing attached, the passive scan running at 2 Hz: START presents Rd and no scan write may wipe it.
void test_run_rd_survives_the_passive_scan() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(find_from("W 02=01"), 0);
    g_line_mv = 3300;                                    // a lone charger's open Rp: scan rejects it (VCONN filter)
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); }
    for (const std::string& e : g_log)
        if (e.rfind("W 02=", 0) == 0) {
            const int rd = std::stoi(e.substr(5), nullptr, 16) & 3;
            CHECK_EQ(rd == 1 || rd == 2, true);          // our Rd on every SWITCHES0 write, on one line
        }
    g_line_mv = 1600;                                    // Rp over our Rd: below 2.6 V, the scan finds it
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; g_reg[0x40] = 0x20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::rd_for_run(false);
}

// The cable read in one session comes back after the K2's own re-attach (a charger-test unit cycle) within pd::kEmarkKeepMs; a detach the
// K2 did not make or a re-attach past the bound drops it (hardware 2026-12-09: the Baseus run's 5 A EPR cable read as 3 A / 20 V).
static const std::vector<std::uint32_t> kKeepIdentity{0xff00a041, 0x180022d9, 0, 0x11960000, 0x60082a40};   // 20 V 5 A
static void keep_attach_with_cable() {
    attach_on_cc1();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); }
    push_frame(0xC0, 0x518F, kKeepIdentity);
    fusb302::service();
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
}
static void keep_reattach() {
    g_usb.clear();
    g_reg[0x40] = 0x20;
    fusb302::unit_attach(false);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
}
void test_emarker_reading_kept_across_k2_reattach() {
    { // a unit cycle: kept, adopted by the new session
        keep_attach_with_cable();
        const std::uint32_t s0 = fusb302::session();
        fusb302::unit_detach();
        g_reg[0x40] = 0x00;
        for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
        CHECK_EQ(fusb302::physical_cable().observed, true);   // the K2's own gap: the reading stands in
        CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
        keep_reattach();
        CHECK_EQ(fusb302::session() != s0, true);
        CHECK_EQ(usb_has("[EMARK] kept across K2 re-attach"), true);
        CHECK_EQ(fusb302::physical_cable().observed, true);
        CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
        CHECK_EQ(fusb302::physical_cable().max_mv, 20000);
        fusb302::rd_for_run(false);
    }
    { // the charger test's release at Done, then the chained PD Spec's settle gap and its Rd: kept, adopted by the chain's session
        keep_attach_with_cable();
        fusb302::rd_for_run(false);                 // ChargerTestSession::release_run
        g_reg[0x40] = 0x00;
        for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
        fusb302::rd_for_run_pause();                // PdSpecSession::wait_start's settle
        g_ms += pd::kRdOffGapMs;
        CHECK_EQ(fusb302::physical_cable().observed, true);
        g_usb.clear();
        g_reg[0x40] = 0x20;
        CHECK_EQ(fusb302::rd_for_run(true), true);  // the gap is over
        for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
        CHECK_EQ(usb_has("[EMARK] kept across K2 re-attach"), true);
        CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
        fusb302::rd_for_run(false);
    }
    { // a detach the K2 did not make (the charger unplugged under the Rd): dropped
        keep_attach_with_cable();
        g_usb.clear();
        g_reg[0x40] = 0x00;
        for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
        CHECK_EQ(usb_has("[EMARK] reading dropped: detach the K2 did not make"), true);
        CHECK_EQ(fusb302::physical_cable().observed, false);
        keep_reattach();
        CHECK_EQ(usb_has("[EMARK] kept across K2 re-attach"), false);
        CHECK_EQ(fusb302::physical_cable().observed, false);
        fusb302::rd_for_run(false);
    }
    { // the K2's gap outlives the bound: dropped at the re-attach
        keep_attach_with_cable();
        fusb302::unit_detach();
        g_reg[0x40] = 0x00;
        for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); }
        g_ms += pd::kEmarkKeepMs;
        CHECK_EQ(fusb302::physical_cable().observed, false);
        keep_reattach();
        CHECK_EQ(usb_has("[EMARK] reading dropped: re-attach too late"), true);
        CHECK_EQ(usb_has("[EMARK] kept across K2 re-attach"), false);
        CHECK_EQ(fusb302::physical_cable().observed, false);
        fusb302::rd_for_run(false);
    }
}

// The START path scans the cable (VCONN from us) before Rd goes on. A charger that stays silent gets Rd off for a
// second and on again (the C135 after its hard reset): that pause must not forget the scan, the same cable is still
// plugged in. Only a run ending (rd_for_run(false)) drops it. Hardware 2026-11-03: the result said "20 V/3 A
// (assumed, no e-marker)" although the C135's own cable is a 5 A e-marker.
void test_run_start_rd_pause_keeps_the_scanned_cable() {
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
    fusb302::rd_for_run_pause();
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
    fusb302::rd_for_run(false);                              // the run is over: the K2's own release (a chained tool follows)
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(fusb302::physical_cable().observed, true);      // kept within pd::kEmarkKeepMs of the release
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
    fusb302::rd_for_run(false);
    g_ms += pd::kEmarkKeepMs + 1;                            // nothing re-attached in time: gone
    CHECK_EQ(fusb302::rd_for_run(true), true);
    CHECK_EQ(fusb302::physical_cable().observed, false);
    fusb302::rd_for_run(false);
}

// The charger attaches once Rd is on (a new session, its own SOP' traffic may or may not follow): the scan made before Rd went on
// is still the cable the run is judged on.
void test_scanned_cable_survives_the_attach_after_rd() {
    reset_world();
    fusb302::init();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    const auto session = fusb302::session();
    g_reg[0x40] = 0x20;                                      // Rp on the measured line: the charger is there
    for (int i = 0; i < 100 && fusb302::session() == session; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::session() != session, true);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::physical_cable().observed, true);
    CHECK_EQ(fusb302::physical_cable().max_ma, 5000);
    fusb302::rd_for_run(false);
}

// Lenovo C135 (hardware 2026-11-03): while START holds Rd, the source's Source_Capabilities must be answered with a
// Request for PDO 1 straight from the PD engine, a few ms after the caps and with no VBUS reading in the way. The
// source's SenderResponseTimer (~30 ms, the C135 allows ~57) ends in a Hard Reset otherwise.
bool request_on_the_wire() {
    for (std::size_t i = 0; i + 1 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12) return g_txfifo.size() > 8;   // SOP token run, then the Request frame
    return false;
}

// The charger leaves: the sink engine forgets this attach (its release Request and retries would reach the next test).
void end_start_test() {
    fusb302::rd_for_run(false);
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 80; i++) { g_ms += 20; fusb302::poll(); }
}

void send_caps_5v3a() {
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0801912Cu});      // Source_Capabilities: fixed 5 V 3 A
}

// The attach happens in the main loop's poll(); the caps follow 27 ms later (trace c135_trace4). VBUS is not read at all.
void test_start_requests_pdo1_a_few_ms_after_the_caps_when_poll_attached() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    int passes = 0;                                          // service() passes, 1 ms apart, until the Request is on the wire
    while (passes < 10 && !request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(passes <= 5, true);
    end_start_test();
}

// START blocks the main loop in its VBUS wait (it only calls service()): the wait loop itself has to notice the
// source's Rp, or the attach waits for the next 2 Hz scan after the wait.
void test_start_wait_loop_attaches_and_requests_without_poll() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;                                      // the charger's Rp shows up under our Rd
    for (int i = 0; i < 5 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::attach_scan(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    int passes = 0;                                          // service() passes, 1 ms apart, until the Request is on the wire
    while (passes < 10 && !request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(passes <= 5, true);
    end_start_test();
}

void test_attach_sniff_window_decodes_cable_before_caps_and_spoof_keeps_autocrc() {
    // 1. Non-spoof attach: CONTROL1 keeps ENSOP1 on (0x67) until SOP' Discover Identity ACK arrives, then turns Auto-CRC on.
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // Auto-CRC off during pre-caps sniff window
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 on to receive cable's SOP' reply
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC turned on immediately for Source_Capabilities
    fusb302::arm_attach_sniff();
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // arm_attach_sniff re-arms Auto-CRC hold even after wire SOP' on this attach
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 stays on
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC returns once the fresh SOP' ACK arrives
    g_txfifo.clear();
    send_caps_5v3a();
    int passes = 0;
    while (passes < 10 && !request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(request_on_the_wire(), true);
    end_start_test();

    // 2. Spoof armed: Auto-CRC + ENSOP1 stay on immediately on attach (no sniff hold).
    reset_world();
    fusb302::init();
    fusb302::set_sop_prime_hook([](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC on immediately when spoof armed
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 on for spoof
    fusb302::set_sop_prime_hook(nullptr);
    end_start_test();

    // 3. Caps first, during the hold (a + boot that took a saved e-marker read, armed late): that copy had no GoodCRC, so the
    // K2 must not answer it (a Request to a source still resending capabilities: Hard Reset, VBUS cut). Auto-CRC comes on
    // and the source's PHY retry gets the Request.
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::arm_attach_sniff();
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // held off
    g_txfifo.clear();
    g_log.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(usb_has("caps during the attach sniff had no GoodCRC"), true);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC on for the resend
    CHECK_EQ(g_phy.sent, 1);
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(find_from("PHY RETRY") >= 0 && find_from("PHY RETRY") < find_from("W 06=01"), true);   // the Request answers the retry
    CHECK_EQ(fusb302::caps_count() - caps0, 1u);             // the dropped copy is not counted
    end_start_test();
}

void test_reread_attach_sniffs_cable_even_after_prior_vconn_scan() {
    reset_world();
    fusb302::init();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // Auto-CRC stays off for SOP' even though engine.cable was already valid
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 stays on
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC turns on once SOP' is answered on this attach
    end_start_test();
}

void test_sop_prime_end_attach_sniff_does_not_flush_back_to_back_caps() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // Auto-CRC off during pre-caps sniff window
    g_txfifo.clear();
    // Queue SOP' Discover_Identity ACK and SOP Source_Capabilities back-to-back in the FIFO (NOVOO 100W timing):
    // end_attach_sniff() -> write_sw1() must not write RX_FLUSH and discard Source_Capabilities.
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    send_caps_5v3a();
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC armed right after SOP' ACK
    // The caps copy queued behind the SOP' ACK landed with Auto-CRC off: dropped, and the Request answers the PHY retry.
    CHECK_EQ(usb_has("caps during the attach sniff had no GoodCRC"), true);
    CHECK_EQ(g_phy.sent, 1);
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(find_from("PHY RETRY") >= 0 && find_from("PHY RETRY") < find_from("W 06=01"), true);
    end_start_test();
}

void attach_for_start();

// NOVOO timing with the caps still arriving when the SOP' ACK turns Auto-CRC on: the chip GoodCRCs it at its end, so it is answered
// (hardware 2026-12-14 on 63268994: no Hard Reset), not dropped as backlog, and no retry comes.
void test_caps_still_arriving_at_the_sniff_end_is_answered() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    send_caps_5v3a();
    g_phy.pending = false;                                   // it ends after the flip: the chip acked it, the source sends no retry
    g_crc_chk_script = {true, true, false};                  // SOP' ACK whole (two looks); at the flip the caps still arrive, whole by the next look
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(usb_has("caps during the attach sniff had no GoodCRC"), false);
    CHECK_EQ(fusb302::caps_count() - caps0, 1u);
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(g_phy.sent, 0);
    end_start_test();
}

// The source's GoodCRC to the cable sits in the FIFO as Auto-CRC comes on, and its caps land right behind it, before the K2 looks again:
// the chip GoodCRC'd them, so there is no resend, and a drop ends in the source's Hard Reset (Thunderbolt 3 dock, 2026-12-22). late: how
// many INTERRUPTB reads pass before I_GCRCSENT shows (the read next to the caps can be too early).
void test_caps_acked_behind_the_backlog_are_answered(int late) {
    attach_for_start();
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    push_frame(0xC0, std::uint16_t(0x0001 | (2u << 6)), {});   // the source's GoodCRC to the cable
    send_caps_5v3a();
    g_phy.pending = false;
    g_reg[0x3F] = 0;
    g_gcrc_late = late;
    for (int i = 0; i < 6; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(usb_has("the chip did send those caps a GoodCRC"), true);
    CHECK_EQ(fusb302::caps_count() - caps0, 1u);
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(g_phy.sent, 0);
    end_start_test();
}

// The source's Rp says SinkTxNG while it runs its own sequence, and its caps are part of that: the Request goes out all the same.
void test_first_request_does_not_wait_for_the_sources_rp() {
    attach_for_start();
    g_reg[0x40] = 0x23;                                      // 3 A, SinkTxOK
    for (int i = 0; i < 3; i++) { g_ms += 20; fusb302::poll(); }
    g_ms += 1200;                                            // the attach sniff is over: Auto-CRC is on
    fusb302::service();
    g_reg[0x40] = 0x22;                                      // 1.5 A, SinkTxNG
    g_ms += 20;
    fusb302::poll();
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 4; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    g_reg[0x40] = 0x20;
    end_start_test();
}

// I_GCRCSENT after dropped caps is no proof when another message came in, or a spoof answers SOP': the Baseus 140W Hard Resets on a
// Request to caps nobody GoodCRC'd. spoof: the hook goes on right after the drop; else an SOP' question lands behind the caps.
void test_a_goodcrc_to_something_else_never_answers_dropped_caps(bool spoof) {
    attach_for_start();
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    send_caps_5v3a();
    if (!spoof) push_frame(0xC0, std::uint16_t(0x100F | (2u << 6)), {0xFF00A001u});
    g_phy.pending = false;                                   // no resend: the copy alone decides
    g_gcrc_late = spoof ? 4 : 3;                             // the chip's GoodCRC, to the SOP' question
    fusb302::service();
    if (spoof) fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
    for (int i = 0; i < 12; i++) { g_ms += 1; fusb302::service(); }
    fusb302::set_sop_prime_hook(nullptr);
    CHECK_EQ(usb_has("caps during the attach sniff had no GoodCRC"), true);
    CHECK_EQ(usb_has("the chip did send those caps a GoodCRC"), false);
    CHECK_EQ(fusb302::caps_count() - caps0, 0u);
    CHECK_EQ(request_on_the_wire(), false);
    end_start_test();
}

// The caps of a sniffed attach (the ordinary 1000 ms window, no forced sniff) got no GoodCRC: answered, the Request met the source's
// PHY retry and the source sent a Hard Reset ~35 ms later (Baseus 140W, 2026-12-15: Link "Reset & re-read" 3 of 3). The copy is dropped
// uncounted, the retry gets the one Request, nothing sends or provokes a Hard Reset.
void check_caps_answered_only_on_the_retry(std::uint32_t caps0) {
    CHECK_EQ(usb_has("caps during the attach sniff had no GoodCRC"), true);
    CHECK_EQ(g_phy.sent, 1);
    CHECK_EQ(request_on_the_wire(), true);
    const int retry = find_from("PHY RETRY"), tx = find_from("W 06=01");
    CHECK_EQ(retry >= 0 && tx > retry, true);                // nothing went on the wire before the retry
    CHECK_EQ(fusb302::caps_count() - caps0, 1u);             // one Source_Capabilities, not two
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(usb_has("Hard reset sent"), false);
    CHECK_EQ(find_from("W 0C=02") < 0 || find_from("W 0C=02") < retry, true);   // no PD reset after it
    CHECK_EQ(int(fusb302::sink_status().state) != int(pd::SinkState::Failed), true);
}

void test_reread_attach_on_a_dark_line_answers_only_the_caps_retry() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::reread_start(pd::kRereadDefault), true);   // Link "Reset & re-read" after its CC cycle: no CC yet, Rd presented
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // the attach sniff holds Auto-CRC off
    g_ms += 250;                                             // the caps come ~256 ms after CC detect, inside the 1000 ms window
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    check_caps_answered_only_on_the_retry(caps0);
    end_start_test();
}

void test_run_start_attach_answers_only_the_caps_retry() {
    attach_for_start();                                      // rd_for_run: a charger-test unit attach
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);
    g_ms += 100;
    fusb302::service();
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    check_caps_answered_only_on_the_retry(caps0);
    CHECK_EQ(usb_has("run start: request PDO 1"), true);
    end_start_test();
}

// A late main loop: the copy and the source's first retry both sit whole in the FIFO, both with no GoodCRC. Both are dropped (the
// backlog the sniff's Auto-CRC switch found), and the Request answers the next retry, the one the chip acknowledged.
void test_run_start_drops_a_queued_unacked_retry_too() {
    attach_for_start();
    fusb302::service();
    g_ms += 100;
    fusb302::service();
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    const std::uint32_t caps0 = fusb302::caps_count();
    send_caps_5v3a();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    int drops = 0;
    for (const std::string& u : g_usb) drops += u.find("caps during the attach sniff had no GoodCRC") != std::string::npos;
    CHECK_EQ(drops, 2);
    check_caps_answered_only_on_the_retry(caps0);
    end_start_test();
}

void test_live_hard_reset_preserves_emarker_when_source_skips_sop_prime() {
    reset_world();
    fusb302::init();
    g_auto_txsent = true;
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::sink_hard_reset(false), true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    g_auto_txsent = false;
    end_start_test();
}

void test_reread_attach_on_passive_dark_line_sniffs_sop_prime_before_caps() {
    reset_world();
    fusb302::init();
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    g_reg[0x40] = 0x20;                                      // passive Rp detected while port is still dark (no caps)
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_ms += 8000;                                            // attach_at_ms is stale 8 s later
    fusb302::poll();
    fusb302::service();
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), true);
    CHECK_EQ((g_reg[0x02] & 0x03u) != 0, true);              // reread presented Rd even though active_cc != 0
    for (int i = 0; i < 25; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // 500 ms VBUS/VCONN ramp
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // Auto-CRC stays off for SOP'
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 stays on
    g_txfifo.clear();
    // Queue SOP' Discover_Identity ACK and back-to-back SOP Source_Capabilities (NOVOO 100W timing).
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    send_caps_5v3a();
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC turns on after SOP'/caps
    CHECK_EQ(request_on_the_wire(), true);
    end_start_test();
}

void test_wake_sniff_tries_passive_rd_on_rp_line_then_falls_back_to_vconn() {
    // 1. Sleeping source with Rp on CC2 (cc2=2728 mV, BC_LVL=2, VBUS=0): tries passive Rd on CC2 (0x0A), Auto-CRC off (0x22), ENSOP1/2 on (0x67) for full 700 ms, then falls back to VCONN scan.
    reset_world();
    fusb302::init();
    fusb302::sink_cc(6, 2728);
    g_reg[0x40] = 0x02;
    g_cable.cc = 1;
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const int wake_sw0 = find_from("W 02=0A");
    CHECK_EQ(wake_sw0 > 0, true);
    CHECK_EQ(find_from("W 03=22", wake_sw0) > 0, true);
    CHECK_EQ(find_from("W 07=67", wake_sw0) > 0, true);
    CHECK_EQ(find_from("W 02=24", wake_sw0) > 0, true);
    CHECK_EQ(usb_has("no Rp under Rd"), false);
    CHECK_EQ(g_ms - t0 >= emk_attached::kWakeSniffMs, true);

    // 2. Floating CC2 (cc2=1680 mV, BC_LVL=0 under Rd): bails out of wake_sniff early (~100 ms) and falls back to VCONN scan.
    reset_world();
    fusb302::init();
    fusb302::sink_cc(6, 1680);
    g_reg[0x40] = 0x00;
    g_cable.cc = 1;
    const std::uint32_t t1 = g_ms;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(find_from("W 02=0A") > 0, true);
    CHECK_EQ(usb_has("no Rp under Rd on CC2, falling back"), true);
    CHECK_EQ(g_ms - t1 < emk_attached::kWakeSniffMs, true);
    CHECK_EQ(find_from("W 02=24") > 0, true);

    // 3. Truly bare cable (cc1=6, cc2=0): skips wake_sniff and goes straight to VCONN scan.
    reset_world();
    fusb302::init();
    fusb302::sink_cc(6, 0);
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(find_from("W 02=0A"), -1);
}

// Attach through poll() like the first START test and leave the chip ready for the caps.
void attach_for_start() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    g_log.clear();
}

int count_log(const std::string& s, std::size_t from) {
    int n = 0;
    for (std::size_t i = from; i < g_log.size(); i++) n += g_log[i] == s;
    return n;
}

// Baseus 140W (hardware 2026-11-04, Black Box): the source's Hard Reset was latched in INTERRUPTA by the read that
// clear_irqs() makes right after the caps were pulled from the FIFO. The bit is clear-on-read, so the next service()
// pass did not see it: no PD_RESET, no engine reset, and the Request for the (stale) caps went out on a link the source
// had already torn down. The Hard Reset must survive that read.
void test_hard_reset_latched_by_the_post_packet_read_is_handled() {
    attach_for_start();
    send_caps_5v3a();
    g_ia_script = {0x00, 0x01};                              // pass-top read clean, the clear_irqs() after the packet reads I_HARDRST
    for (int i = 0; i < 6; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(find_from("W 0C=02") >= 0, true);               // PD_RESET: the Hard Reset was acted on
    CHECK_EQ(request_on_the_wire(), false);                  // no Request for the caps that the Hard Reset made stale
    end_start_test();
}

// The same bit read inside transmit()'s wait for TXSENT: the wait ends at once (no 40 x 1.9 ms of blind polling while
// the source power-cycles) and the next pass resets the PD engine.
void test_hard_reset_seen_while_waiting_for_txsent_ends_the_wait() {
    attach_for_start();
    send_caps_5v3a();
    // service(): pass-top, after-packet clear_irqs(), transmit's clear_irqs(), then the wait reads; the 3rd wait read has I_HARDRST.
    // The caps landed in the attach sniff (no GoodCRC): two reads come first, the dropped copy's clear_irqs() and the pass-top that
    // finds the PHY retry.
    g_ia_script = {0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01};
    g_ms += 1; fusb302::service();
    const int tx = find_from("W 06=01");
    CHECK_EQ(tx >= 0, true);
    CHECK_EQ(count_log("R 3E", std::size_t(tx)) < 10, true); // the wait stopped at the Hard Reset, not after 40 reads
    g_ms += 1; fusb302::service();
    CHECK_EQ(find_from("W 0C=02", std::size_t(tx)) >= 0, true);
    end_start_test();
}

// The charger test's handover leaves the source with no PD contract: its QC / AFC pins stay dead while one exists (the
// Lenovo C135, hardware 2026-11-03: legacy failed at 4.9 V with the sink answering its caps again and again). After
// legacy_only(true) the K2 is PD-silent: no Request for re-announced caps, none after a Hard Reset, no GoodCRC.
void test_legacy_only_is_pd_silent() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                   // the run start's Request: a contract at 5 V
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    g_reg[0x03] |= 0x04;                                     // Auto-CRC is on while the start holds Rd
    fusb302::legacy_only(true);
    // 1: caps re-announced after the detach
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6) | (2u << 9)), {0x0801912Cu});
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), false);
    // 2: a Hard Reset, then caps again: the "ask PDO 1 after a hard reset" shortcut stays off
    g_reg[0x3E] = 0x01;                                      // I_HARDRST
    g_ms += 1; fusb302::service();
    g_reg[0x3E] = 0x00;
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6) | (3u << 9)), {0x0801912Cu});
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), false);
    // 3: no GoodCRC: Auto-CRC drops once the run start's demand is gone
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(g_reg[0x03] & 0x04), 0);
    fusb302::legacy_only(false);
    end_start_test();
}

// Anker A120M (hardware 2026-12-21, Black Box): the run start's Request was Accepted, no PS_RDY came, our PS_RDY timeout sent a Hard Reset,
// the source re-sent its caps 1 s later (GoodCRC sent) and got no Request - the sink sat in Failed with the start's "already requested"
// latch still set - so the source Hard Reset 30 ms later. A Hard Reset the K2 sends while it owns the negotiation is answered like the
// source's own: the next Source_Capabilities get the Request for PDO 1.
void test_the_caps_after_the_sinks_own_hard_reset_get_a_request() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_auto_txsent = true;                                                     // the source GoodCRCs everything the K2 sends
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                                    // the start's Request
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});                  // Accept, then no PS_RDY
    const std::uint32_t hr0 = fusb302::sink_status().hard_resets;
    for (int i = 0; i < int(pd::kPsRdyMs) + 300 && fusb302::sink_status().hard_resets == hr0; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().hard_resets), int(hr0 + 1));         // the PS_RDY timeout's Hard Reset
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Failed));
    for (int i = 0; i < 1000; i++) { g_ms += 1; fusb302::service(); }         // the source's recovery
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0801912Cu});       // its caps again, message id 0
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    g_auto_txsent = false;
    end_start_test();
}

// The re-read's own attach (no CC yet: Rd presented, Request for PDO 1) must end clean: after the run, or at once on an
// abort, the sink goes back to PDO 1 and the contract is dropped, Rd and Auto-CRC return to the boot state. Hardware
// 2026-11-03: the X865 contract and Rd stayed on until a reboot, because a Ready sink keeps Auto-CRC and the sink demand.
struct AttachState { unsigned sw0; unsigned ctl3; };

AttachState reread_attach_to_ready(bool fresh_world = true) {
    if (fresh_world) reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);   // the reread runs its own SVIDs step; keep these tests deterministic
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    const AttachState boot{g_reg[0x02], g_reg[0x03]};
    CHECK_EQ(fusb302::reread_start(1), true);                // attach: no CC, so Rd goes up
    g_reg[0x40] = 0x20;                                      // the charger's Rp answers
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    return boot;
}

std::vector<unsigned> tx_headers();   // defined with the inline interrogation tests below
unsigned ctl_count(unsigned type) {   // SOP control messages of the K2's since the last g_log.clear()
    unsigned n = 0;
    for (const unsigned h : tx_headers()) n += (h & 0x1F) == type && !((h >> 12) & 7);
    return n;
}
void run_ms(unsigned ms) { for (unsigned i = 0; i < ms; i++) { g_ms += 1; if (i % 20 == 0) fusb302::poll(); fusb302::service(); } }
void push_alert(unsigned id) { push_frame(0xE0, std::uint16_t(0x1106 | (2u << 6) | (id << 9)), {0x10000000u}); }

// Source_Info and Status behind the re-read's own step, once per attach; an Alert's Get_Status goes only on the K2's own link with
// no run on it: with a run (charger test, PD Spec, stress, twin) or an inline sink the Alert is only logged.
void test_the_attach_questions_and_an_alert_on_the_wire() {
    reread_attach_to_ready();
    g_auto_txsent = true;
    run_ms(4000);                       // silent: every question ends on its own
    CHECK_EQ(int(fusb302::reread_status().state), int(pd::RereadState::Done));
    CHECK_EQ(int(fusb302::reread_status().asked), 3);
    CHECK_EQ(ctl_count(pd::kCtlGetSourceInfo), 1u);
    CHECK_EQ(ctl_count(pd::kCtlGetStatus), 1u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));   // the silence ended nothing
    CHECK_EQ(int(fusb302::source_readout().ask[pd::kAskStatus]), int(pd::Asked::NoAnswer));
    CHECK_EQ(int(fusb302::source_readout().ask[pd::kAskCountryCodes]), int(pd::Asked::No));
    g_log.clear();
    push_alert(2);
    run_ms(300);
    CHECK_EQ(int(fusb302::source_readout().alerts), 1);
    CHECK_EQ(ctl_count(pd::kCtlGetStatus), 1u);
    run_ms(1000);
    g_log.clear();
    fusb302::set_run_owner(true);
    push_alert(3);
    run_ms(300);
    fusb302::set_run_owner(false);
    run_ms(300);
    CHECK_EQ(int(fusb302::source_readout().alerts), 2);
    CHECK_EQ(ctl_count(pd::kCtlGetStatus), 0u);
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::reread_start(1, true), false);
    CHECK_EQ(fusb302::probe_start(false, pd::kAskCount), false);
    g_log.clear();
    push_alert(4);
    run_ms(1500);
    CHECK_EQ(ctl_count(pd::kCtlGetStatus) + ctl_count(pd::kCtlGetSourceInfo), 0u);
    fusb302::set_inline(false);
    g_auto_txsent = false;
    end_start_test();
}

void check_back_to_boot(const AttachState& boot) {
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));   // no contract held
    CHECK_EQ(int(g_reg[0x03] & 0x04), 0);                    // Auto-CRC off again
    CHECK_EQ(usb_fmt_has("[PD] Auto-CRC off (passive)\n"), true);   // row B item 6 (red): fixed text in the format, not a %s
    CHECK_EQ(int(g_reg[0x02] & 0x03), int(boot.sw0 & 0x03)); // Rd as at boot
    CHECK_EQ(int(g_reg[0x03] & ~0x03), int(boot.ctl3 & ~0x03u));   // SPECREV / Auto-CRC / retries as at boot (the TX line select stays)
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
}

// Scan START on the Anker A120M (hardware 2026-12-20, 5 of 6 Medium STARTs): the source lists 0x2717 and runs the chain, then
// re-announces its list ~205 ms after the last exchange. The re-read's Get_Source_Cap_Extended / Discover Identity sent in that
// slot drew the source's Hard Reset 26 ms later; PD Spec was fine because it waits out Env::settle_busy (the chain). The re-read
// now waits for the chain too (RereadLink::hold), so the re-announce meets a silent K2 that only answers it.
// With the list behind the chain answered up to PS_RDY the settle is over: the first message leaves pd::kChainSettleMs later (and
// never inside the chain's own quiet window), not a full second after the contract. Without that PS_RDY (or any list, above) nothing gets shorter.
void test_reread_goes_on_right_behind_an_answered_reannounce() {
    reread_attach_to_ready();
    unsigned id = 0;
    auto from_source = [&](unsigned type, std::vector<std::uint32_t> d) {
        push_frame(0xE0, std::uint16_t(type | 0x100 | (2u << 6) | ((id++ & 7u) << 9) | (unsigned(d.size()) << 12)), d);
    };
    auto run = [&](unsigned ms) { for (unsigned i = 0; i < ms / 5; i++) { g_ms += 5; fusb302::poll(); fusb302::service(); } };
    run(50);
    from_source(0x0F, {0xFF00A042u, 0x27170000u}); run(50);
    from_source(0x0F, {0x27170201u});
    const std::uint32_t cmd_at = g_ms;
    run(200);
    CHECK_EQ(fusb302::chain_settled(), false);                 // the list is still owed
    from_source(0x01, {0x0801912Cu});
    bool asked = false;
    for (unsigned i = 0; i < 300 && !asked; i++) {
        g_txfifo.clear();
        g_ms += 5; fusb302::poll(); fusb302::service();
        asked = g_txfifo.size() >= 7 && g_txfifo[0] == 0x12 && (g_txfifo[5] & 0x1F) == 2;
    }
    CHECK_EQ(asked, true);
    run(20);
    from_source(0x03, {}); run(20);                            // Accept
    CHECK_EQ(fusb302::chain_settled(), false);
    from_source(0x06, {});                                     // PS_RDY
    const std::uint32_t t0 = g_ms;
    unsigned first_ext = 0;
    for (unsigned i = 0; i < 300 && !first_ext; i++) {
        g_txfifo.clear();
        g_ms += 5; fusb302::poll(); fusb302::service();
        if (g_txfifo.size() >= 7 && g_txfifo[0] == 0x12 && g_txfifo[3] == 0x13 && (g_txfifo[5] & 0x1F) == 0x11 && (g_txfifo[6] & 0xF1) == 0) first_ext = g_ms - t0;
    }
    std::printf("[reread] first message %u ms after the re-announce's PS_RDY, %u ms after the chain's last command\n", first_ext, unsigned(t0 + first_ext - cmd_at));
    CHECK_EQ(first_ext >= pd::kChainSettleMs, true);
    const std::uint32_t after_cmd = t0 + first_ext - cmd_at;   // the chain itself counts as over kXiaomiChainQuietMs after its last command
    CHECK_EQ(after_cmd >= pd::kXiaomiChainQuietMs && after_cmd <= pd::kXiaomiChainQuietMs + 200, true);   // + our own answer to it
    end_start_test();
}

void test_reread_waits_out_the_xiaomi_chain_before_its_first_message() {
    reread_attach_to_ready();                                  // Ready; the re-read is in its 1 s settle
    unsigned id = 0;
    auto vdm_from_source = [&](std::uint32_t h, std::vector<std::uint32_t> more) {
        std::vector<std::uint32_t> d{h};
        d.insert(d.end(), more.begin(), more.end());
        push_frame(0xE0, std::uint16_t(0x0F | 0x100 | (2u << 6) | ((id++ & 7u) << 9) | (unsigned(d.size()) << 12)), d);
    };
    auto run = [&](unsigned ms) { for (unsigned i = 0; i < ms / 5; i++) { g_ms += 5; fusb302::poll(); fusb302::service(); } };
    run(100);
    vdm_from_source(0xFF00A042u, {0x27170000u});               // Discover SVIDs ACK: SVID 0x2717 listed
    run(500);
    vdm_from_source(0x27170201u, {});                          // the chain's step 1 (id 0 here is a fresh message)
    unsigned first_ext_at = 0, chain_last_at = 0, request_at = 0;
    const std::uint32_t t0 = g_ms;
    bool sent_while_held = false;
    for (unsigned i = 0; i < 600; i++) {                       // 3 s in 5 ms steps
        g_txfifo.clear();
        if (i == 40) push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6) | ((id++ & 7u) << 9)), {0x0801912Cu});   // the re-announce, ~200 ms on
        g_ms += 5; fusb302::poll(); fusb302::service();
        const bool chain = fusb302::vdm_chain_active();
        if (g_txfifo.size() >= 7 && g_txfifo[0] == 0x12 && (g_txfifo[5] & 0x1F) == 2 && !request_at) request_at = g_ms - t0;   // Request
        if (chain) chain_last_at = g_ms - t0;
        const bool ext = g_txfifo.size() >= 7 && g_txfifo[0] == 0x12 && g_txfifo[3] == 0x13 && (g_txfifo[5] & 0x1F) == 0x11 && (g_txfifo[6] & 0xF1) == 0;   // type 17, no data objects (the id bits vary)
        if (ext && !first_ext_at) { first_ext_at = g_ms - t0; sent_while_held = chain; }
    }
    CHECK_EQ(chain_last_at > 300, true);                       // the premise: the chain really held the line for a while after step 1
    CHECK_EQ(first_ext_at > 0, true);                          // the re-read goes on once the chain is quiet
    CHECK_EQ(sent_while_held, false);
    CHECK_EQ(first_ext_at > chain_last_at, true);
    CHECK_EQ(request_at > 0 && request_at < first_ext_at, true);   // the re-announce is answered with a Request, before any message of the re-read
    end_start_test();
}

void test_reread_abort_drops_the_contract_and_rd() {
    const AttachState boot = reread_attach_to_ready();
    fusb302::reread_abort();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    check_back_to_boot(boot);
    end_start_test();
}

void test_reread_end_drops_the_contract_and_rd_after_the_linger() {
    const AttachState boot = reread_attach_to_ready();
    for (int i = 0; i < 400 && fusb302::reread_status().state == pd::RereadState::Running; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::reread_status().state) != int(pd::RereadState::Running), true);
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }      // inside the linger: the contract stays readable
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    for (int i = 0; i < 2000; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }    // 40 s: past the 30 s linger
    check_back_to_boot(boot);
    end_start_test();
}

// HW 2026-12-03 (Baseus 140W, Reset & re-read after a spoofed attach): the survey's wire run on a woken attach was stopped
// (a source Soft_Reset made the link busy) and the abort ended the re-read's linger at once: the attach was released and the
// page went dark (LAST). The survey never made that attach: stopping its questions must not release it.
void test_survey_wire_abort_keeps_the_woken_attach() {
    reread_attach_to_ready();
    for (int i = 0; i < 400 && fusb302::reread_status().state == pd::RereadState::Running; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::survey_wire_start(pd::kRereadIdentity), true);
    g_ms += 5; fusb302::service();
    fusb302::survey_wire_abort();
    CHECK_EQ(int(fusb302::reread_status().state), int(pd::RereadState::Aborted));
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // 2 s
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    end_start_test();
}

// `pd-reread --abort` must give the Rd and the contract back from every step (k2/hwfix-1111; hardware 2026-11-11 said it
// did not always). Three places an abort can land: the attach still waiting for a source that never shows, the attach with
// its Request on the wire and no Accept yet, and a finished run inside its linger (the contract stays readable for 30 s,
// an abort must end it at once).
unsigned sw0_rd();                // defined with the Rd-lifetime helpers below
void settle_ms(unsigned ms);
void test_reread_abort_while_waiting_for_a_source_releases_rd() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    const AttachState boot{g_reg[0x02], g_reg[0x03]};
    CHECK_EQ(fusb302::reread_start(1), true);                // no CC yet: Rd goes up, the run waits for a source
    CHECK_EQ(sw0_rd() != 0, true);
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // 1 s: still waiting, nobody answered
    CHECK_EQ(int(fusb302::reread_status().state), int(pd::RereadState::Running));
    fusb302::reread_abort();
    settle_ms(4000);
    CHECK_EQ(int(fusb302::reread_status().state), int(pd::RereadState::Aborted));
    CHECK_EQ(sw0_rd(), boot.sw0 & 3u);                       // Rd back as at boot
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    end_start_test();
}

void test_reread_abort_with_the_request_in_flight_releases_rd() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    const AttachState boot{g_reg[0x02], g_reg[0x03]};
    CHECK_EQ(fusb302::reread_start(1), true);
    g_reg[0x40] = 0x20;                                      // the charger's Rp answers
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                   // the Request is out; the source has not accepted yet
    CHECK_EQ(int(fusb302::sink_status().state) != int(pd::SinkState::Ready), true);
    fusb302::reread_abort();
    settle_ms(8000);                                         // the unanswered Request runs out, then the attach is released
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(sw0_rd(), boot.sw0 & 3u);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    end_start_test();
}

void test_reread_abort_inside_the_linger_releases_at_once() {
    const AttachState boot = reread_attach_to_ready();
    for (int i = 0; i < 400 && fusb302::reread_status().state == pd::RereadState::Running; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::reread_status().state) != int(pd::RereadState::Running), true);
    for (int i = 0; i < 25; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // 0.5 s into the 30 s linger
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::reread_abort();
    settle_ms(4000);                                         // far inside the linger
    check_back_to_boot(boot);
    end_start_test();
}

// The Charger overview's wake (Ui::wake_source -> reread_start) must present Rd on the two dark ports it is aimed at, or the bank is
// never woken: a bank that dropped its rail and its Rp after the K2's own Hard Reset (pd::HrRecovery asks kHrBackMs later), and the
// empty port. A source that keeps its Rp through the reset leaves the attach held, so reread_start refuses (the wake then falls back to
// the Refresh's rescan); such a charger recovers its rail by itself, which is why the recovery only fires on a dark rail.
void start_attach_to_ready(int cc = 1);
void test_reread_wakes_a_bank_that_slept_after_a_hard_reset() {
    start_attach_to_ready();
    fusb302::sink_vbus(5000);
    CHECK_EQ(fusb302::sink_hard_reset(false), true);
    const std::uint32_t t0 = g_ms;
    g_reg[0x40] = 0x00;                                      // the bank sleeps: its Rp goes with its rail
    while (std::uint32_t(g_ms - t0) < pd::kHrBackMs) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 0);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(fusb302::reread_start(pd::kRereadDefault), true);
    CHECK_EQ(usb_has("attach: no CC yet, Rd presented"), true);
    fusb302::reread_abort();                                 // the run must not leak into the next test
    settle_ms(4000);
    end_start_test();
}

// A wake on a port with nothing on it presents Rd, hears nothing, and ends by itself: the run is bounded and Rd goes back to the boot
// state, so an overview left open on an empty port never holds Rd.
void test_reread_on_an_empty_port_ends_and_releases_rd() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    const AttachState boot{g_reg[0x02], g_reg[0x03]};
    CHECK_EQ(fusb302::reread_start(pd::kRereadDefault), true);
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(fusb302::rd_for_run_on(), true);                // the Charger overview reads this as "our own wake": no replug edge
    settle_ms(120000);
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    CHECK_EQ(int(fusb302::reread_status().state) != int(pd::RereadState::Running), true);
    CHECK_EQ(sw0_rd(), boot.sw0 & 3u);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    end_start_test();
}

// A user trigger that took the sink over during the linger keeps its contract: the re-read never releases it.
void test_reread_release_leaves_a_held_contract_alone() {
    (void)reread_attach_to_ready();
    fusb302::reread_abort();
    CHECK_EQ(fusb302::rd_for_run(true), true);               // a START takes the Rd over
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    end_start_test();
}

// UGREEN X865 (hardware 2026-11-04, Black Box): its GoodCRC for our Get_Source_Cap_Extended came 118 ms after the TX_START,
// just past transmit()'s loop (40 iterations of 1 ms delay plus the ~1.9 ms bit-banged read = 117 ms), and its
// Source_Capabilities_Extended 3 ms after that. A TX timeout is ambiguous (the message may be delivered): the step keeps
// waiting for its answer. The fake chip never reports TXSENT, so every TX here ends in that timeout.
void test_reread_step_survives_a_tx_timeout_when_the_answer_arrives() {
    (void)reread_attach_to_ready();
    g_txfifo.clear();
    for (int i = 0; i < 600 && !request_on_the_wire(); i++) { g_ms += 5; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                   // Get_Source_Cap_Extended is out (and its TX timed out)
    CHECK_EQ(int(fusb302::reread_status().skipped_mask & pd::kRereadCapsExt), 0);
    push_frame(0xE0, std::uint16_t(0x8000 | (7u << 12) | (2u << 6) | 1u), {0x00000019u, 0, 0, 0, 0, 0, 0});   // ext header: 25 B, chunk 0
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::reread_status().ok_mask & pd::kRereadCapsExt), int(pd::kRereadCapsExt));
    CHECK_EQ(int(fusb302::reread_status().skipped_mask & pd::kRereadCapsExt), 0);
    fusb302::reread_abort();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_start_test();
}

// Hardware 2026-11-12: Get_Source_Cap_Extended came back GoodCRC'd on every charger (the GoodCRC in the RX FIFO with our
// MessageID) while the FUSB302 raised neither TXSENT nor RETRYFAIL, and the Diag row called it "K2 send failed". transmit()
// takes that GoodCRC as the acknowledgement: sent, no timeout.
bool tx_logged(const char* type, const char* result) {
    for (const auto& u : g_usb)
        if (u.find(type) != std::string::npos && u.find(result) != std::string::npos) return true;
    return false;
}
void test_tx_takes_the_goodcrc_in_the_rx_fifo_as_sent() {
    (void)reread_attach_to_ready();
    g_txfifo.clear();
    g_usb.clear();
    g_src.gcrc_rx = true;
    for (int i = 0; i < 600 && !request_on_the_wire(); i++) { g_ms += 5; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                   // Get_Source_Cap_Extended is out
    CHECK_EQ(g_src.acks, 1);
    CHECK_EQ(g_rx.empty(), true);                            // transmit() read the GoodCRC itself
    CHECK_EQ(tx_logged("TX type 17 ", ": GoodCRC"), true);
    CHECK_EQ(tx_logged("TX type 17 ", "no GoodCRC"), false);
    g_src.gcrc_rx = false;
    push_frame(0xE0, std::uint16_t(0x8000 | (7u << 12) | (2u << 6) | 1u), {0x00000019u, 0, 0, 0, 0, 0, 0});   // ext header: 25 B, chunk 0
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::reread_status().ok_mask & pd::kRereadCapsExt), int(pd::kRereadCapsExt));
    fusb302::reread_abort();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_start_test();
}

// The same GoodCRC still arriving when transmit() first looks (CRC_CHK clear): left in the FIFO, the peek stays armed, and the next pass takes it.
void test_tx_takes_a_goodcrc_that_was_still_arriving() {
    (void)reread_attach_to_ready();
    g_txfifo.clear();
    g_usb.clear();
    g_src.gcrc_rx = true;
    g_crc_chk_clear_reads = 1;
    for (int i = 0; i < 600 && !request_on_the_wire(); i++) { g_ms += 5; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(g_crc_chk_clear_reads, 0);                      // the first look met the clear bit
    CHECK_EQ(g_rx.empty(), true);                            // and a later pass of transmit() still read the GoodCRC itself
    CHECK_EQ(tx_logged("TX type 17 ", ": GoodCRC"), true);
    CHECK_EQ(tx_logged("TX type 17 ", "no GoodCRC"), false);
    g_src.gcrc_rx = false;
    fusb302::reread_abort();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_start_test();
}

// The frame transmit() finds in the RX FIFO is not its GoodCRC (here the source's Not_Supported, the GoodCRC lost): it is held
// and service() hands it on once, in order, and the TX stays a timeout.
void test_tx_holds_another_frame_from_the_rx_fifo_for_service() {
    (void)reread_attach_to_ready();
    g_txfifo.clear();
    g_usb.clear();
    g_src.lead_only = true;
    g_src.lead = std::uint16_t(0x0010 | (2u << 6) | (4u << 9));   // Not_Supported, id 4
    for (int i = 0; i < 600 && !request_on_the_wire(); i++) {
        g_ms += 5; fusb302::poll(); fusb302::service();
        if (g_src.acks) g_src.lead_only = false;                 // one frame, for the first TX only
    }
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(g_src.acks, 1);
    CHECK_EQ(tx_logged("TX type 17 ", "no GoodCRC"), true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::reread_status().notsup_mask & pd::kRereadCapsExt), int(pd::kRereadCapsExt));
    fusb302::reread_abort();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_start_test();
}

// Ra mode (hardware 2026-11-06: PC13 high is an Ra on CC1): PC13 goes high before Rd appears, Rd sits on CC2 alone, PC13 is never
// driven low while the mode is on, and the mode ends with the run (or ra_set(false)) with PC13 low and Rd back to the idle rule.
void test_ra_mode_holds_pc13_high_with_rd_on_cc2_only() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    g_log.clear();
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);                                // PC13 high: the Ra on CC1
    CHECK_EQ(find_from("PC13=1") >= 0, true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    const int pc13 = find_from("PC13=1");
    const int rd = find_from("W 02=02");                     // PDWN2: Rd on CC2 alone
    CHECK_EQ(rd > pc13, true);                               // the Ra is there before Rd is
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(find_from("PC13=0"), -1);                       // never low while on: no attach, scan, detach or poll path drops it
    for (std::size_t i = std::size_t(rd); i < g_log.size(); i++) {   // from the run's Rd on
        const std::string& e = g_log[i];
        if (e.rfind("W 02=", 0) != 0) continue;
        const int v = std::stoi(e.substr(5), nullptr, 16);
        CHECK_EQ(v & 3, 2);                                 // PDWN2 only, never PDWN1
        CHECK_EQ(v & 0x30, 0);                               // the VCONN switches stay open
    }
    CHECK_EQ(g_pin[0], true);
    fusb302::rd_for_run(false);                              // the run owns the mode: it ends with it
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(find_from("PC13=0") >= 0, true);
}

// A twin live proof started with the Ra mode on owns it (ra_run_own) so its Hard Reset / detach keeps the spoofed cable
// (hardware 2026-11-26: without it the re-attach saw no cable, 3 A). The end releases ownership only: Ra stays as the user
// set it, and a later real unplug drops it as always.
void test_ra_run_release_keeps_ra_until_a_real_detach() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::ra_set(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::ra_run_own();
    fusb302::unit_detach();                                  // the run's own detach: the Ra mode stays armed, its pin is off with the path
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], false);
    fusb302::unit_attach(false);
    CHECK_EQ(g_pin[0], true);                                // the path and the Ra are back with the attach
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::ra_run_release();                               // the run ends
    CHECK_EQ(fusb302::ra_active(), true);                    // Ra stays on
    CHECK_EQ(g_pin[0], true);
    g_reg[0x40] = 0x00;                                      // a real unplug
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
}

// A PD Spec warm START that gives up on a source the Ra blink left dark (hardware 2026-11-28, both CCs at the source's Rp): the
// give-up's calls (the run's Rd and Ra go, the forced line is freed, then the plain attach `pd attach` presents) leave PC13 low,
// the Ra mode off and a plain Rd on, and the attach scan free: the source's Rp on the line the Ra mode had forced out attaches.
void test_dark_source_giveup_restores_the_plain_sink() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::ra_set(true), true);                   // the warm re-attach: Ra on, forced to CC2
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // the source stays dark: nothing attaches
    CHECK_EQ(g_pin[0], true);
    g_log.clear();
    fusb302::set_run_owner(false);                           // the give-up, as PdSpecSession::wait_poll does it
    fusb302::rd_for_run(false);
    fusb302::ra_set(false);
    fusb302::set_force_line(0);
    fusb302::unit_attach(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(fusb302::rd_for_run_on(), true);
    int last_rd = -1;
    for (const std::string& e : g_log) if (e.rfind("W 02=", 0) == 0) last_rd = std::stoi(e.substr(5), nullptr, 16) & 3;
    CHECK_EQ(last_rd > 0, true);                             // a plain Rd on, never a floating line
    g_reg[0x40] = 0x20;                                      // the woken source's Rp on CC1: the forced line would have ignored it
    g_rd_model = true;                                       // open Rp with no Rd on the line, loaded under ours; CC2 bare
    g_lvl_nord[0] = 3300; g_lvl_rd[0] = 900;
    for (int i = 0; i < 100 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), 1);
    g_rd_model = false;
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::rd_for_run(false);
}

// pattern ra-on-the-cable-cc (Xiaomi 120W USB-A port + its A-to-C cable in the bottom receptacle, 2026-12-17, run 3 and 5): the
// cable's one CC wire lands on CC1, under the Ra. Every scan read "sw=3:1/- -> none": the source's 3 A Rp over the ~1 kohm Ra on CC1
// (~330 mV, BC_LVL 1), nothing over our Rd on CC2, and the source never offered. The driver names it once (the run decides what to
// do) and changes nothing on the lines itself. VBUS stays up: the A port latched on at an earlier attach.
bool never_rd_on_both_lines(std::size_t from, std::size_t to);   // defined with the line-fallback helpers below
struct UnderRaWorld { bool cc1 = true, cc2 = false; };
std::int32_t g_ura_adc1 = -1;   // the ADC's CC1 reading fed each step (-1 = none fed)
void under_ra_world(const UnderRaWorld& w) {
    reset_world();
    g_ura_adc1 = -1;
    fusb302::init();
    g_rd_model = true;
    g_lvl_nord[0] = w.cc1 ? 3300 : 6;  g_lvl_rd[0] = w.cc1 ? 1640 : 0;  g_lvl_ra1 = w.cc1 ? 330 : 0;
    g_lvl_nord[1] = w.cc2 ? 3300 : 1692; g_lvl_rd[1] = w.cc2 ? 1640 : 0;   // CC2 alone: the PLUS-coupled bias, nothing under an Rd
    g_reg[0x40] = 0x21;                                       // COMP, BC_LVL 1 (the model clears both where a line is under the MDAC)
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::sink_vbus(5140); fusb302::poll(); }
}
void under_ra_step(unsigned ms) {
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20;
        fusb302::sink_vbus(5140);
        if (g_ura_adc1 >= 0) fusb302::sink_cc(g_ura_adc1, 1640);
        fusb302::poll();
        fusb302::attach_scan();   // the run's attach wait scans every tick (it is a no-op while attached)
        fusb302::service();
    }
}
void under_ra_end() {
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
    fusb302::ra_set(false);
    under_ra_step(100);
    reset_world();
}

void test_a_one_cc_cable_on_the_ra_line_is_named_once_and_nothing_moves() {
    under_ra_world({});
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_log.clear();
    g_usb.clear();
    under_ra_step(300);
    CHECK_EQ(fusb302::ra_one_wire(), 0);          // not before the hold (two scans kUnderRaMs apart; the idle pace is 500 ms)
    under_ra_step(1000);
    CHECK_EQ(fusb302::ra_one_wire(), 1);
    CHECK_EQ(int(fusb302::active_cc()), 0);                   // nothing attached: the forced CC2 has no Rp
    CHECK_EQ(usb_has("[EMKRA] source on CC1 under the Ra"), true);
    under_ra_step(2000);
    int n = 0;
    for (const auto& s : g_usb) if (s.find("[EMKRA] source on CC1 under the Ra") != std::string::npos) ++n;
    CHECK_EQ(n, 1);                                           // named once per arming
    CHECK_EQ(g_pin[0], true);                                 // the driver changes nothing: the Ra stays, the Rd stays on CC2
    CHECK_EQ(int(sw0_rd()), 2);
    CHECK_EQ(never_rd_on_both_lines(0, std::size_t(-1)), true);
    CHECK_EQ(fusb302::ra_set(false), true);                   // the mode off forgets it
    CHECK_EQ(fusb302::ra_one_wire(), 0);
    CHECK_EQ(fusb302::ra_set(true), true);                    // armed again: a fresh hold
    under_ra_step(200);
    CHECK_EQ(fusb302::ra_one_wire(), 0);
    under_ra_end();
}

// The run's answer (user 2026-12-17, Q1): the identity off (the Ra mode and the forced line), the run's Rd left on. The next scans find
// the source's Rp on CC1 under our Rd and attach there, with no Rd-off gap: the A port never stopped offering VBUS.
void test_a_one_cc_cable_attaches_on_cc1_once_the_identity_is_off() {
    under_ra_world({});
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    under_ra_step(1300);
    CHECK_EQ(fusb302::ra_one_wire(), 1);
    g_usb.clear();
    CHECK_EQ(fusb302::ra_set(false), true);
    fusb302::set_force_line(0);
    CHECK_EQ(g_pin[0], false);                                // PC13 low: no Ra on the wire
    CHECK_EQ(fusb302::rd_for_run_on(), true);                 // the run's Rd stays
    int t = 0;
    while (fusb302::active_cc() == 0 && t < 2000) { under_ra_step(20); t += 20; }
    CHECK_EQ(int(fusb302::active_cc()), 1);
    CHECK_EQ(t <= 600, true);                                 // the next paced scan, not a timeout
    CHECK_EQ(int(sw0_rd()) & 1, 1);                           // our Rd on CC1, the source's wire (plain mode: a sink's Rd on both)
    under_ra_end();
}

// A direct plug (the top port in a charger's receptacle) shows the source's Rp over the Ra on CC1 (~330 mV at 3 A): never one-wire,
// on the comparator nor on the ADC, and an ADC that has not read CC1 yet decides nothing.
void test_a_direct_plug_is_never_a_one_wire_cable() {
    for (const std::int32_t adc1 : {330, -1}) {
        UnderRaWorld w;
        w.cc2 = true;
        under_ra_world(w);
        g_ura_adc1 = adc1;
        CHECK_EQ(fusb302::ra_set(true), true);
        fusb302::set_run_owner(true);
        CHECK_EQ(fusb302::rd_for_run(true), true);
        g_usb.clear();
        under_ra_step(3000);
        CHECK_EQ(int(fusb302::active_cc()), 2);
        CHECK_EQ(fusb302::ra_one_wire(), 0);
        CHECK_EQ(usb_has("[EMKRA] source on"), false);
        under_ra_end();
    }
}

// The other orientation (user 2026-12-17, Q2): the cable's wire on CC2 attaches on our Rd, CC1 reads dead under the Ra (ADC ~3 mV,
// the Ra pulls the open net to ground), so the source can never see the Ra: named as a one-wire cable on CC2 after kUnderRaMs.
void test_a_one_cc_cable_on_the_rd_line_is_named_on_cc2() {
    UnderRaWorld w;
    w.cc1 = false;
    w.cc2 = true;
    under_ra_world(w);
    g_ura_adc1 = 3;
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_usb.clear();
    under_ra_step(1000);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    int t = 0;
    while (fusb302::ra_one_wire() == 0 && t < 3000) { under_ra_step(20); t += 20; }
    CHECK_EQ(fusb302::ra_one_wire(), 2);
    CHECK_EQ(usb_has("[EMKRA] source on CC2"), true);
    CHECK_EQ(int(fusb302::active_cc()), 2);                   // the driver changes nothing: still attached on CC2, the Ra stays
    CHECK_EQ(g_pin[0], true);
    under_ra_step(2000);
    int n = 0;
    for (const auto& s : g_usb) if (s.find("[EMKRA] source on CC2") != std::string::npos) ++n;
    CHECK_EQ(n, 1);
    CHECK_EQ(fusb302::ra_set(false), true);
    CHECK_EQ(fusb302::ra_one_wire(), 0);
    under_ra_end();
}

// A level stored before the arming (CC1 open at ~0.6 V with no Ra) is never the plug's: only readings that arrive while attached under
// the Ra count, so the stale one cannot veto the CC2 case.
void test_a_level_from_before_the_arming_does_not_veto_cc2() {
    UnderRaWorld w;
    w.cc1 = false;
    w.cc2 = true;
    under_ra_world(w);
    fusb302::sink_cc(600, 1640);                              // the last ADC feed before PC13 went high
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    under_ra_step(600);                                       // attached on CC2 with no fresh feed yet
    CHECK_EQ(int(fusb302::active_cc()), 2);
    g_ura_adc1 = 3;
    under_ra_step(1000);
    CHECK_EQ(fusb302::ra_one_wire(), 2);
    under_ra_end();
}

// The run's answer on CC2 (user 2026-12-17, Q2): the identity goes while the source is attached on CC2 with a contract. PC13 low on a
// dead CC1 changes nothing for the source: the attach, its line and our Rd on CC2 stay, nothing detaches.
void test_the_identity_off_on_cc2_keeps_the_attach() {
    UnderRaWorld w;
    w.cc1 = false;
    w.cc2 = true;
    under_ra_world(w);
    g_ura_adc1 = 3;
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    under_ra_step(400);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                    // a Request in flight when the cable is named
    under_ra_step(1000);
    CHECK_EQ(fusb302::ra_one_wire(), 2);
    g_usb.clear();
    CHECK_EQ(fusb302::ra_set(false), true);
    fusb302::set_force_line(0);
    under_ra_step(2000);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(int(sw0_rd()) & 2, 2);
    CHECK_EQ(usb_has("detach"), false);
    CHECK_EQ(usb_has("Detach"), false);
    CHECK_EQ(usb_has("CC1 -> CC2") || usb_has("CC2 -> CC1"), false);
    under_ra_end();
}

// A plug whose CC1 goes quiet after the attach (VCONN cycled at a Hard Reset or an EPR entry): read alive once under this arming, it
// is never judged one-wire, however long CC1 stays dark after.
void test_a_plug_whose_cc1_goes_quiet_is_not_a_one_wire_cable() {
    UnderRaWorld w;
    w.cc2 = true;
    under_ra_world(w);
    g_ura_adc1 = 552;                                         // Baseus 140W top plug under the Ra, 2026-12-17
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    under_ra_step(1000);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    g_ura_adc1 = 2;
    g_usb.clear();
    under_ra_step(3000);
    CHECK_EQ(fusb302::ra_one_wire(), 0);
    CHECK_EQ(usb_has("[EMKRA] source on"), false);
    under_ra_end();
}

void test_ra_mode_refusals_and_explicit_off() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); }
    fusb302::set_inline(true);
    g_log.clear();
    CHECK_EQ(fusb302::ra_set(true), false);                  // a sink may be downstream: nothing driven
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(find_from("PC13=1"), -1);
    fusb302::set_inline(false);
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(fusb302::ra_set(true), true);                   // idempotent
    CHECK_EQ(fusb302::ra_set(false), true);
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(fusb302::ra_set(false), true);                  // off again is a no-op
}

// A charger-test unit detach is Rd off, whatever keeps Auto-CRC demanded: the armed e-marker spoof holds Auto-CRC (and with it the
// active-operation Rd) for as long as it is armed, so the unit's detach left Rd on and the charger never saw it (hardware 2026-11-06,
// charger test with the spoof armed: every unit "no PD after re-attach", VBUS 5.12 V throughout).
void test_unit_detach_drops_rd_with_the_spoof_armed() {
    reset_world();
    fusb302::init();
    fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    for (int i = 0; i < 400; i++) { g_ms += 1; fusb302::service(); }   // the contract settles, Auto-CRC is on
    g_log.clear();
    fusb302::unit_detach();
    for (int i = 0; i < 400; i++) { g_ms += 5; fusb302::service(); }   // the passive linger is long over
    int last = -1;
    for (std::size_t i = 0; i < g_log.size(); i++)
        if (g_log[i].rfind("W 02=", 0) == 0) last = std::stoi(g_log[i].substr(5), nullptr, 16);
    CHECK_EQ(last >= 0, true);
    CHECK_EQ(last & 3, 0);                                   // no Rd on either line
    fusb302::set_sop_prime_hook(nullptr);
    end_start_test();
}

// The spoof's SOP' reply survives NAKs on its FIFO write (hardware 2026-12-15, Baseus 140W: the identity reply at an EPR entry was
// lost on one NAK and the charger answered Enter_Failed "cable not EPR capable"; on 2e3c03a9 a second write 0.1 ms after the first
// NAKed too, right after the chip flagged I_SOFTRST): back off, flush the partial frame, write it again, up to three writes; then
// TX_START. Three NAKs give up (false, no TX_START: half a frame never goes out).
void test_sop_prime_reply_retries_after_a_fifo_nak() {
    for (const int naks : {1, 2, 3}) {
        reset_world();
        fusb302::init();
        fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
        CHECK_EQ(fusb302::rd_for_run(true), true);
        g_reg[0x40] = 0x20;
        for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
        CHECK_EQ(usb_has("Active CC detected"), true);
        // An SOP' Accept as the spoof builds it: sync (SOP'), PACKSYM, header, JAM_CRC, EOP, TXOFF.
        const std::array<std::uint8_t, 10> frame = {0x12, 0x12, 0x13, 0x13, 0x82, 0x83, 0x01, 0xFF, 0x14, 0xFE};
        g_log.clear(); g_usb.clear(); g_txfifo.clear();
        i2c::g_fifo_naks = naks;
        const std::uint32_t t0 = g_ms;
        const bool ok = fusb302::send_sop_prime_frame(frame);
        CHECK_EQ(ok, naks < 3);
        int nak_n = 0, flush_n = 0, last_nak = -1, start = -1;
        bool flush_after_each_nak = true;
        for (std::size_t i = 0; i < g_log.size(); i++) {
            if (g_log[i] == "FIFO NAK") {
                if (last_nak >= 0) {
                    const int f = find_from("W 06=40", std::size_t(last_nak));
                    if (f < 0 || f > int(i)) flush_after_each_nak = false;
                }
                nak_n++; last_nak = int(i);
            }
            if (g_log[i] == "W 06=40") flush_n++;
            if (g_log[i] == "W 06=01") start = int(i);
        }
        CHECK_EQ(nak_n, naks);
        CHECK_EQ(flush_after_each_nak, true);                             // every rewrite starts from an empty FIFO
        CHECK_EQ(flush_n, naks < 3 ? naks : 3);                           // one flush per retry (two at most), one on give-up
        CHECK_EQ(g_ms > t0, true);                                         // the retries wait (host delay_us rounds up to 1 ms)
        CHECK_EQ(g_ms - t0 <= 2u, true);
        if (naks < 3) {
            CHECK_EQ(start > last_nak, true);                              // the whole frame, then TX_START
            CHECK_EQ(g_txfifo.size(), frame.size());
            CHECK_EQ(usb_has(naks == 1 ? "write NAK: 2 tries, 300 us of back-off, sent" : "write NAK: 3 tries, 900 us of back-off, sent"), true);
        } else {
            CHECK_EQ(start, -1);                                           // half a frame never goes out
            CHECK_EQ(find_from("W 06=40", std::size_t(last_nak)) > last_nak, true);   // nor waits in the FIFO for the next TX_START
            CHECK_EQ(usb_has("write NAK: 3 tries, 900 us of back-off, given up"), true);
        }
        fusb302::set_sop_prime_hook(nullptr);
        end_start_test();
    }
}

// A Legacy unit under a selected cable identity must behave exactly like Cable OFF: the page (charger_test Env::identity(false))
// drops the spoof and the Ra mode at the unit's attach, right before unit_attach(legacy). The spoof's Auto-CRC demand used to end
// only there, and the 300 ms Auto-CRC linger then ran on into the attach: the Baseus 70 W ACKed its first caps, kept PD and
// ignored every D+/D- handshake (hardware 2026-11-07, runs 3 and 4). With the spoof gone at the detach, Auto-CRC is already off
// when the unit attaches. Cable OFF is the reference: both cases must show the same GoodCRC state at the first caps.
void legacy_attach_after_a_run(bool spoofed) {
    reset_world();
    fusb302::init();
    const auto hook = +[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {};
    if (spoofed) { CHECK_EQ(fusb302::ra_set(true), true); fusb302::set_sop_prime_hook(hook); }
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 400; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    // The unit boundary, as the runner drives the page: detach (the identity still armed), a dark wait, then the attach
    // with the identity dropped first.
    fusb302::unit_detach();
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // 2 s dark
    if (spoofed) { fusb302::ra_set(false); fusb302::set_force_line(0); fusb302::set_sop_prime_hook(nullptr); }
    fusb302::unit_attach(true);
    for (int i = 0; i < 40; i++) {   // the first 400 ms of the Legacy attach: the charger's first caps come within it
        g_ms += 10; fusb302::poll(); fusb302::service();
        CHECK_EQ(int(g_reg[0x03] & 0x04), 0);                // Auto-CRC off: the charger's caps would be GoodCRC'd otherwise
    }
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0801912Cu});    // the charger's caps
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), false);
    CHECK_EQ(int(g_reg[0x03] & 0x04), 0);
    fusb302::legacy_only(false);
    end_start_test();
}
// pd_fresh_ms(): the source's unanswered repeats of its list do not restart it. A first or another list, any other frame, a list our chip
// GoodCRC'd and the first list of the next attach do; pd_quiet_ms() counts from every frame as before.
void test_pd_fresh_skips_only_unanswered_repeats() {
    for (const bool spoof : {false, true}) {   // a spoof keeps Auto-CRC on in the PD-silent attach
        reset_world();
        fusb302::init();
        if (spoof) fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {});
        const auto run = [](int ms) { for (int i = 0; i < ms; i++) { g_ms += 1; if (i % 20 == 0) fusb302::poll(); fusb302::service(); } };
        const auto attach = [&] { fusb302::unit_detach(); run(2000); fusb302::unit_attach(true); g_reg[0x40] = 0x20; run(600); };
        const auto caps = [&](std::uint32_t pdo) { push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {pdo}); run(100); };
        const auto fresh = [] { return fusb302::pd_fresh_ms() < 150; };   // the frame just sent
        attach();
        CHECK_EQ((g_reg[0x03] & 0x04) != 0, spoof);
        caps(0x0801912Cu);
        CHECK_EQ(fresh(), true);
        for (int i = 1; i <= 5; i++) {
            caps(0x0801912Cu);
            CHECK_EQ(fusb302::pd_quiet_ms() <= 101, true);
            CHECK_EQ(fresh(), spoof);
        }
        caps(0x080190C8u);
        CHECK_EQ(fresh(), true);
        caps(0x080190C8u);
        CHECK_EQ(fresh(), spoof);
        push_frame(0xE0, std::uint16_t(0x010D | (2u << 6)), {});   // Soft_Reset
        run(100);
        CHECK_EQ(fresh(), true);
        run(200);
        attach();
        CHECK_EQ(fresh(), false);
        caps(0x080190C8u);
        CHECK_EQ(fresh(), true);
        fusb302::legacy_only(false);
        fusb302::set_sop_prime_hook(nullptr);
        end_start_test();
    }
}
void test_legacy_unit_attach_is_pd_silent_with_cable_off() { legacy_attach_after_a_run(false); }
void test_legacy_unit_attach_is_pd_silent_under_a_spoofed_run() { legacy_attach_after_a_run(true); }

// ---- cable_session / cable_exchange (`emarker learn`) ----

struct SessionProbe {
    int calls = 0;
    bool pc13 = false;
    bool ra = false, rb = false, rc = false, rd = false;
    emk_learn::Reply a, b, c, d;
};

void session_body(void* p) {
    auto& s = *static_cast<SessionProbe*>(p);
    s.calls++;
    s.pc13 = g_pin[0];
    emk_learn::Request r;
    r.spec_rev = 2;
    r.n = 1;
    r.w[0] = 0x22D9A01Fu;                                   // the OPPO vendor command
    s.ra = fusb302::cable_exchange(r, s.a, 50);
    r.w[0] = 0x22D9A011u;                                   // a command the cable only GoodCRCs
    s.rb = fusb302::cable_exchange(r, s.b, 50);
    g_cable.vendor_drop = true;                             // RETRYFAIL: no GoodCRC
    s.rc = fusb302::cable_exchange(r, s.c, 50);
    g_cable.vendor_drop = false;
    s.rd = fusb302::cable_exchange(r, s.d, 50);
}

void test_cable_session_exchanges_run_with_vconn_up_and_restore_after() {
    reset_world();
    g_cable.cc = 1;
    g_cable.vendor = true;
    SessionProbe s;
    CHECK_EQ(fusb302::cable_session(false, &session_body, &s), true);
    CHECK_EQ(s.calls, 1);
    CHECK_EQ(s.pc13, false);                                 // PC13 stays low (Ra off) while VCONN runs
    CHECK_EQ(g_cable.vendor_vconn_ms >= 25, true);
    // The vendor request is acknowledged and answered: the ACK's header and two VDOs.
    CHECK_EQ(s.ra, true);
    CHECK_EQ(s.a.got, true);
    CHECK_EQ(s.a.n, 3);
    CHECK_EQ(s.a.header & 0x1F, 0x0F);
    CHECK_EQ(s.a.w[0], 0x22D9A05Fu);
    CHECK_EQ(s.a.w[1], 0xAB01CD02u);
    CHECK_EQ(s.a.w[2], 7u);
    // A request the cable does not answer: acknowledged, nothing after the GoodCRC.
    CHECK_EQ(s.rb, true);
    CHECK_EQ(s.b.got, false);
    // No GoodCRC: false, and the MessageID is reused by the next request (RETRYFAIL does not advance it).
    CHECK_EQ(s.rc, false);
    CHECK_EQ(s.c.got, false);
    CHECK_EQ(s.rd, true);
    CHECK_EQ(g_cable.vendor_ids.size(), 4u);
    CHECK_EQ(g_cable.vendor_ids[0], 1u);                     // the scan's Discover Identity was id 0
    CHECK_EQ(g_cable.vendor_ids[1], 2u);
    CHECK_EQ(g_cable.vendor_ids[2], 3u);
    CHECK_EQ(g_cable.vendor_ids[3], 3u);
    // The scan state is back: VCONN off, Rd on, Auto-CRC as before.
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(find_from("PC13=1"), -1);
    const int restore_sw0 = find_from("W 02=03", 1);
    CHECK_EQ(restore_sw0 > 0, true);
    CHECK_EQ(find_from("W 03=20", restore_sw0) > 0, true);
    CHECK_EQ(usb_has("E-Marker detected"), true);
    // The session is over: an exchange now is refused.
    emk_learn::Reply rep;
    emk_learn::Request r;
    r.n = 1;
    CHECK_EQ(fusb302::cable_exchange(r, rep, 50), false);
}

void test_cable_session_without_a_cable_never_calls_the_body() {
    reset_world();
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    SessionProbe s;
    CHECK_EQ(fusb302::cable_session(false, &session_body, &s), false);
    CHECK_EQ(s.calls, 0);
    CHECK_EQ(g_pin[0], false);                               // restored like a failed scan
    emk_learn::Reply rep;
    emk_learn::Request r;
    r.n = 1;
    CHECK_EQ(fusb302::cable_exchange(r, rep, 50), false);    // no session open
    CHECK_EQ(rep.got, false);
}

void test_cable_session_is_refused_like_the_scan() {
    reset_world();
    SessionProbe s;
    g_cable.vendor = true;
    // Inline with a live sink and no confirmation: refused before any wire activity, body not called.
    fusb302::set_inline(true);
    g_log.clear();
    CHECK_EQ(fusb302::cable_session(false, &session_body, &s), false);
    CHECK_EQ(s.calls, 0);
    CHECK_EQ(g_cable.tx_seen, 0);
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(usb_has("Refused"), true);
    fusb302::set_inline(false);
}

// The session of an SVDM 1.0 cable: a later request goes out with the PD 3.x header and the SVDM 1.0 VDM header the caller
// chose (the cable acknowledges only that); the same request as SVDM 2.0 gets no GoodCRC.
void svdm1_session_body(void* p) {
    auto& s = *static_cast<SessionProbe*>(p);
    emk_learn::Request r;
    r.spec_rev = 2;
    r.n = 1;
    r.w[0] = 0xFF008002u;                                   // Discover SVIDs, SVDM 1.0
    s.ra = fusb302::cable_exchange(r, s.a, 50);
    r.w[0] = 0xFF00A002u;                                   // the same as SVDM 2.0
    s.rb = fusb302::cable_exchange(r, s.b, 50);
}

void test_svdm1_cable_session_follow_ups_carry_their_variant() {
    reset_world();
    g_cable.cc = 1;
    g_cable.only_pd3_svdm1 = true;
    g_cable.vendor = true;
    SessionProbe s;
    CHECK_EQ(fusb302::cable_session(false, &svdm1_session_body, &s), true);
    CHECK_EQ(s.ra, true);
    CHECK_EQ(s.rb, false);
    CHECK_EQ(g_cable.req_hdr.size(), 2u);
    if (g_cable.req_hdr.size() == 2 && g_cable.req_vdm.size() == 2) {
        CHECK_EQ(g_cable.req_hdr[0] & 0xFF, 0x8Fu);          // PD 3.x header, as given
        CHECK_EQ(g_cable.req_vdm[0], 0xFF008002u);           // SVDM 1.0, as given
        CHECK_EQ(g_cable.req_vdm[1], 0xFF00A002u);
    }
}

// ---- cable_scan_full: Discover SVIDs / Modes per plug after the scan's identity ----

constexpr std::uint32_t kTbtVdo = 0x000B0001u, kDpVdo = 0x00000C0Cu;

void tbt_cable() {
    g_cable.cc = 1;
    g_cable.full = true;
    g_cable.plug[0].svid_vdos = {0x8087FF01u};
    g_cable.plug[0].modes = {{0x8087u, kTbtVdo}, {0xFF01u, kDpVdo}};
}

int count_reqs(bool pp) {
    int n = 0;
    for (const auto& r : g_cable.reqs) n += r.pp == pp;
    return n;
}

void test_full_scan_of_a_passive_cable_keeps_the_identity_only() {
    reset_world();
    g_cable.cc = 1;
    g_cable.full = true;
    g_cable.plug[0].svids = 1;                               // NAK: no alternate modes
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    const auto& x = fusb302::cable_extra();
    CHECK_EQ(x.valid, true);
    CHECK_EQ(x.p1.svids_ack, false);
    CHECK_EQ(int(x.p1.nsvid), 0);
    CHECK_EQ(x.id2_ack, false);
    CHECK_EQ(count_reqs(true), 0);                           // passive: no SOP'' at all
    CHECK_EQ(count_reqs(false), 1);                          // Discover SVIDs, nothing to ask modes of
    CHECK_EQ(g_cable.reqs[0].cmd, 2u);
    CHECK_EQ(g_cable.reqs[0].id, 1u);                        // the scan's Discover Identity was id 0
    CHECK_EQ(g_pin[0], false);                               // VCONN back off
    CHECK_EQ(usb_has("E-Marker detected"), true);
}

// A later sniffed identity has no full read: the last scan's SVIDs and modes belong to the cable it scanned.
void test_a_sniffed_identity_does_not_take_the_last_full_read() {
    reset_world();
    tbt_cable();
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(fusb302::cable_extra().p1.svids_ack, true);
    fusb302::arm_attach_sniff();
    push_frame(0xC0, std::uint16_t(0x500F | (2u << 6)),
               {0xFF00A041u, 0x180005ACu, 0x00000000u, 0x00010001u, 0x11082048u});
    fusb302::service();
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::cable_extra().valid, false);
    CHECK_EQ(int(fusb302::cable_extra().p1.nsvid), 0);
}

void test_full_scan_of_a_tbt3_cable_asks_each_svid_for_its_modes() {
    reset_world();
    tbt_cable();
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    const auto& x = fusb302::cable_extra();
    CHECK_EQ(x.p1.svids_ack, true);
    CHECK_EQ(int(x.p1.nsvid), 2);
    CHECK_EQ(int(x.p1.svid[0]), 0x8087);
    CHECK_EQ(int(x.p1.svid[1]), 0xFF01);
    CHECK_EQ(int(x.p1.mode_ack), 3);
    CHECK_EQ(x.p1.mode[0], kTbtVdo);
    CHECK_EQ(x.p1.mode[1], kDpVdo);
    CHECK_EQ(count_reqs(true), 0);
    CHECK_EQ(g_cable.reqs.size(), 3u);
    if (g_cable.reqs.size() == 3) {
        CHECK_EQ(g_cable.reqs[0].cmd, 2u);
        CHECK_EQ(g_cable.reqs[1].cmd, 3u);
        CHECK_EQ(g_cable.reqs[1].svid, 0x8087u);
        CHECK_EQ(g_cable.reqs[2].cmd, 3u);
        CHECK_EQ(g_cable.reqs[2].svid, 0xFF01u);
        for (unsigned i = 0; i < 3; i++) CHECK_EQ(g_cable.reqs[i].id, i + 1u);   // one counter for SOP'
    }
    // The session is closed like any scan: VCONN off, Rd back, and the next exchange is refused.
    CHECK_EQ(g_pin[0], false);
    emk_learn::Reply rep;
    emk_learn::Request r;
    r.n = 1;
    CHECK_EQ(fusb302::cable_exchange(r, rep, 50), false);
}

void test_full_scan_of_an_active_cable_also_asks_sop_double_prime() {
    reset_world();
    tbt_cable();
    g_cable.active = true;
    g_cable.plug[1].svid_vdos = {0x80870000u};
    g_cable.plug[1].modes = {{0x8087u, kTbtVdo}};
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(fusb302::emarker().is_active, true);
    const auto& x = fusb302::cable_extra();
    CHECK_EQ(x.p1.nsvid, 2);
    CHECK_EQ(x.id2_ack, true);
    CHECK_EQ(int(x.id2_n), 5);
    CHECK_EQ(x.id2[0] >> 27, 4u);                            // the second plug's ID header is an active cable too
    CHECK_EQ(x.id2[4], g_cable.vdo2);
    CHECK_EQ(int(x.p2.nsvid), 1);
    CHECK_EQ(int(x.p2.svid[0]), 0x8087);
    CHECK_EQ(int(x.p2.mode_ack), 1);
    CHECK_EQ(x.p2.mode[0], kTbtVdo);
    CHECK_EQ(count_reqs(true), 3);                           // identity, SVIDs, one Discover Modes
    // Each plug counts its own MessageIDs: SOP'' starts at 0, SOP' continues after the scan's identity.
    unsigned want_pp = 0, want_p = 1;
    for (const auto& q : g_cable.reqs) {
        CHECK_EQ(q.id, q.pp ? want_pp++ : want_p++);
    }
    CHECK_EQ(g_cable.reqs.back().pp, true);                  // SOP' first, then SOP''
}

void test_full_scan_keeps_the_identity_when_svids_are_refused_or_silent() {
    reset_world();
    tbt_cable();
    g_cable.plug[0].svids = 2;                               // GoodCRC and no answer
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(fusb302::emarker().max_current_a, 5);
    CHECK_EQ(fusb302::cable_extra().valid, true);
    CHECK_EQ(fusb302::cable_extra().p1.svids_ack, false);
    CHECK_EQ(g_cable.reqs.size(), 1u);                       // no modes asked without an SVID list
    // One SVID answers its modes, the other is refused: only the first is kept.
    reset_world();
    tbt_cable();
    g_cable.plug[0].modes = {{0x8087u, kTbtVdo}};
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(int(fusb302::cable_extra().p1.nsvid), 2);
    CHECK_EQ(int(fusb302::cable_extra().p1.mode_ack), 1);
    CHECK_EQ(fusb302::cable_extra().p1.mode[1], 0u);
}

void test_full_scan_of_an_active_cable_keeps_sop_prime_when_sop_double_prime_is_silent() {
    reset_world();
    tbt_cable();
    g_cable.active = true;
    g_cable.plug[1].answers = false;                         // no GoodCRC on SOP'': RETRYFAIL
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    const auto& x = fusb302::cable_extra();
    CHECK_EQ(int(x.p1.nsvid), 2);
    CHECK_EQ(int(x.p1.mode_ack), 3);
    CHECK_EQ(x.id2_ack, false);
    CHECK_EQ(count_reqs(true), 1);                           // asked once, no retry
    CHECK_EQ(g_pin[0], false);
}

void test_the_plain_scan_asks_nothing_more_and_clears_the_full_read() {
    reset_world();
    tbt_cable();
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(fusb302::cable_extra().valid, true);
    g_cable.reqs.clear();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(fusb302::cable_extra().valid, false);           // a new scan drops the old read
    CHECK_EQ(g_cable.reqs.size(), 0u);                       // and sends the identity request only
}

// A flaky e-marker (hardware 2026-11-25): the first two variants got no GoodCRC, PD 2.0 + SVDM 1.0 answered and its cable VDO
// layout read as 20 V / Gen 2. The cable is alive, so the first variant is asked again (fresh MessageID) and its answer kept.
void test_transient_miss_of_the_first_variant_is_asked_again() {
    reset_world();
    g_cable.cc = 1;
    g_cable.real_vdos = true;
    g_cable.drop_di = 2;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 4);                            // three attempts, one re-ask
    CHECK_EQ(find_from("FIFO 12 12 1B 1B 86 8F 12 01 A0 00 FF FF 14 FE") > find_from(kDi2), true);   // MessageID 1
    const emk_variant::Answered a = fusb302::cable_answered();
    CHECK_EQ(int(a.spec_rev), 2);
    CHECK_EQ(int(a.svdm), 2);
    CHECK_EQ(int(a.attempt), 1);
    CHECK_EQ(int(fusb302::emarker().max_voltage_v), 50);
    CHECK_EQ(int(fusb302::emarker().max_current_a), 5);
    CHECK_EQ(fusb302::emarker().epr_capable, true);
    CHECK_EQ(usb_has("first variant answered on re-ask"), true);

    // The full read continues in the upgraded variant, its MessageIDs after the scan's.
    reset_world();
    g_cable.cc = 1;
    g_cable.real_vdos = true;
    g_cable.drop_di = 2;
    g_cable.full = true;
    g_cable.plug[0].svids = 1;
    CHECK_EQ(fusb302::cable_scan_full(false), true);
    CHECK_EQ(int(fusb302::cable_answered().svdm), 2);
    CHECK_EQ(g_cable.reqs.empty(), false);
    if (!g_cable.reqs.empty()) CHECK_EQ(g_cable.reqs.front().id, 2u);
}

// A cable that never answers the first variant keeps its fallback after exactly two re-asks.
void test_fallback_is_kept_when_the_re_ask_stays_silent() {
    reset_world();
    g_cable.cc = 1;
    g_cable.real_vdos = true;
    g_cable.answers_pd3 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(g_cable.tx_seen, 5);
    const emk_variant::Answered a = fusb302::cable_answered();
    CHECK_EQ(int(a.spec_rev), 1);
    CHECK_EQ(int(a.attempt), 3);
    CHECK_EQ(int(fusb302::emarker().max_voltage_v), 20);
    CHECK_EQ(usb_has("first variant answered on re-ask"), false);
}

// What the cable answered is kept with the cable: the orientation of the scan and the table row (1-based attempt).
void test_answered_names_orientation_and_attempt() {
    reset_world();
    g_cable.cc = 1;                                          // orientation A, first variant
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const emk_variant::Answered a = fusb302::cable_answered();
    CHECK_EQ(int(a.orientation), 1);
    CHECK_EQ(int(a.spec_rev), 2);
    CHECK_EQ(int(a.svdm), 2);
    CHECK_EQ(int(a.attempt), 1);
    CHECK_EQ(usb_has("Response on Orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 2.0, attempt 1"), true);

    reset_world();
    g_cable.cc = 1;
    g_cable.only_pd3_svdm1 = true;                           // the Baseus cable: second row
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const emk_variant::Answered b = fusb302::cable_answered();
    CHECK_EQ(int(b.orientation), 1);
    CHECK_EQ(int(b.spec_rev), 2);
    CHECK_EQ(int(b.svdm), 1);
    CHECK_EQ(int(b.attempt), 2);
    CHECK_EQ(usb_has("Response on Orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 1.0, attempt 2"), true);

    reset_world();
    g_cable.cc = 2;                                          // the other orientation: A silent, B answers its second row
    g_cable.only_pd3_svdm1 = true;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const emk_variant::Answered c = fusb302::cable_answered();
    CHECK_EQ(int(c.orientation), 2);
    CHECK_EQ(int(c.attempt), 2);                             // counted within the orientation, not over both
    CHECK_EQ(usb_has("Response on Orientation B (CC2 BMC, CC1 VCONN), PD 3.x header, SVDM 1.0, attempt 2"), true);

    reset_world();
    g_cable.cc = 1;
    g_cable.answers_pd3 = false;                             // an old cable: the PD 2.0 row, attempt 3
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const emk_variant::Answered d = fusb302::cable_answered();
    CHECK_EQ(int(d.spec_rev), 1);
    CHECK_EQ(int(d.svdm), 1);
    CHECK_EQ(int(d.attempt), 3);

    // A scan that finds nothing leaves nothing answered.
    reset_world();
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(fusb302::cable_answered().valid(), false);
}

// ---- Rd lifetime (k2/rd-release) ----
// Hardware 2026-11-06: after pd-reread (finished or aborted), `pd release`, `pd attach` + release, `--line 2`, `--ra on` or a spoof-armed
// session the K2 sometimes kept Rd on CC2 (SWITCHES0 0x0A, VBUS 5.2 V) until a reboot: the charger never saw a detach.
// Contract (every case below ends in it): once no owner is left, Rd is off within kSinkIdleLingerMs + the Auto-CRC linger.
// Owners: the boot-mode pin, a run's Rd (rd_for_run / unit_attach / the re-read's own attach), an operation in flight (sink
// negotiating or held, Identify, probe, re-read, prepare, Get_Source_Cap, VCONN swap) and a released contract for the linger only.
// The armed e-marker spoof needs Auto-CRC (SOP' GoodCRC), never Rd.
unsigned sw0_rd() { return g_reg[0x02] & 3u; }
bool auto_crc() { return (g_reg[0x03] & 0x04) != 0; }
void settle_ms(unsigned ms) { for (unsigned t = 0; t < ms; t += 20) { g_ms += 20; fusb302::poll(); fusb302::service(); } }
std::uint16_t ctl_msg(unsigned type, unsigned id) { return std::uint16_t(0x0100 | type | (2u << 6) | (id << 9)); }
void send_caps_5v_9v(unsigned id) {
    push_frame(0xE0, std::uint16_t(0x2001 | (2u << 6) | (id << 9)), {0x0801912Cu, 0x0002D12Cu});   // fixed 5 V 3 A, fixed 9 V 3 A
}
void reread_style_boot() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
}
// A charger's Rp on the wire, no owner of Rd: the passive scan attaches on its own.
void passive_attach() {
    reread_style_boot();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
}
// The START's own attach: Rd, caps (5 V / 9 V), the automatic Request for PDO 1, Accept, PS_RDY: Ready at 5 V.
void start_attach_to_ready(int cc) {
    reread_style_boot();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    if (cc == 2) { g_line_mv_cc[0] = 100; g_line_mv_cc[1] = 1600; }   // the comparator sees Rp on CC2 only
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // Auto-CRC is on before the caps
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});     // Accept
    push_frame(0xE0, ctl_msg(6, 2), {});     // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
}
// `pd attach 9 V` (held).
void trigger_9v() {
    fusb302::sink_set_cap(20000);
    settle_ms(6000);                         // the e-marker Identify the attach started ends (nobody answers)
    CHECK_EQ(int(fusb302::sink_request({2, 9000, 3000}, true)), int(pd::Err::Ok));
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 3), {});
    push_frame(0xE0, ctl_msg(6, 4), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().pos), 2);
    CHECK_EQ(fusb302::sink_status().held, true);
}
// `pd release`: back to 5 V, not held; the source answers the Request for PDO 1.
void release_to_5v() {
    fusb302::sink_release();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 5), {});
    push_frame(0xE0, ctl_msg(6, 6), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().pos), 1);
    CHECK_EQ(fusb302::sink_status().held, false);
}
void check_rd_gone(bool spoof_armed) {
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    // No Rd of ours: not even the armed spoof keeps Auto-CRC, the source's traffic is another sink's (2026-11-29).
    CHECK_EQ(auto_crc(), false);
    (void)spoof_armed;
}
void clean_up_rd_tests() {
    fusb302::set_sop_prime_hook(nullptr);
    fusb302::set_force_line(0);
    fusb302::ra_set(false);
    fusb302::reread_abort();
    end_start_test();
    g_auto_txsent = false;
}
void spoof_hook_on() { fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) {}); }

// A finished charger-test run leaves its own 5 V contract on the link for the 30 s linger (hardware 2026-11-27, Baseus 140W: Done
// -> Results, then START on the device refused "Ra refused. Contract live"). The run's end marks it (run_left_mark) and the next
// START's Ra takes it over, like a re-read's leftover. A user's `pd attach` / `pd release` after it, or another tool's end
// (rd_for_run(false) with no mark: PD Stress, twin), still refuses.
void ready_on_fresh_caps() {
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
}
// The FC tools' PD exit on the desk (hardware 2026-12-10, UGREEN 65W, a USB-powered K2): every `fc trigger` after `pd attach` refused
// "PD or load active". The driver facts fctrig's request_way() reads, off the real driver: the K2 never hears its own Request, so
// contract() (the probe's sink_request_seen) stays false under the K2's own contract; only the sink's own state proves it. The probe
// is built the way link::probe_now() builds it (a host: no self-supply allowance), VBUS at 5.1 V and no current.
fc::OwnSession desk_session() {
    fc::OwnSession o;
    const auto& c = fusb302::caps();
    o.probe.pd_active = (c.valid && c.active_cc != 0) || fusb302::contract().valid;
    o.probe.cc_active = c.active_cc != 0;
    o.probe.sink_request_seen = fusb302::contract().valid;
    o.probe.vbus_known = o.probe.current_known = true;
    o.probe.vbus_mv = 5101;
    o.vbus_mv = 5101;
    o.own_rd = fusb302::own_rd();
    o.own_contract = fusb302::sink_status().state == pd::SinkState::Ready && !fusb302::legacy_only_active();
    o.pinned = fusb302::self_powered();
    o.ra = fusb302::ra_active();
    o.run = fusb302::run_owner();
    return o;
}
void test_pd_attach_desk_state_facts() {
    reread_style_boot();
    fusb302::unit_attach(false);                         // `pd attach` with no caps yet: "presented Rd, waiting for caps"
    g_reg[0x40] = 0x20;
    ready_on_fresh_caps();                               // caps, the K2's own Request for PDO 1, Accept, PS_RDY
    CHECK_EQ(fusb302::contract().valid, false);          // our own Request is TX: the engine never decodes it
    CHECK_EQ(fusb302::own_rd(), true);
    CHECK_EQ(fusb302::self_powered(), false);            // plain boot: no pinned Rd
    fc::OwnSession o = desk_session();
    CHECK_EQ(int(link::inline_reason(o.probe)), int(link::Reason::PdContract));
    CHECK_EQ(link::silent_caps_only(o.probe), true);     // the old glue's extra term: true here, so the exit never ran
    CHECK_EQ(int(fc::line_refusal(o)), 0);
    release_to_5v();                                     // `pd release`: still the K2's own 5 V contract
    CHECK_EQ(int(fc::line_refusal(desk_session())), 0);
    // `pd attach` on caps already held: a held Request for PDO 1 (remote.cpp pd_attach, the hardware's attempts 2-4).
    CHECK_EQ(int(fusb302::sink_request({1, 5000, 3000}, false)), int(pd::Err::Ok));
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 7), {});
    push_frame(0xE0, ctl_msg(6, 0), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::sink_status().held, true);
    CHECK_EQ(fusb302::contract().valid, false);
    CHECK_EQ(int(fc::line_refusal(desk_session())), 0);
    // A PD-silent attach of ours (the charger test's Legacy steps): Rd ours, caps unanswered, no contract to leave.
    fusb302::unit_attach(true);
    settle_ms(200);
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::caps().valid, true);
    o = desk_session();
    CHECK_EQ(int(link::inline_reason(o.probe)), int(link::Reason::PdContract));
    CHECK_EQ(int(fc::line_refusal(o)), int(fc::kWhyNoContract));
    clean_up_rd_tests();
}

// A PD Spec warm START wakes a dark source plainly, then arms the Ra on the attached source without a detach (ra_set_attached): on
// CC2 with the run's own 5 V contract it is taken (PC13 high, still Ready, no detach); on CC1 (the Ra mode's Rd would sit on the
// source's line) or with a user's contract it is refused.
void test_ra_set_attached_keeps_the_source() {
    start_attach_to_ready(2);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    g_log.clear();
    CHECK_EQ(fusb302::ra_set_attached(), true);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::None));
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));   // no detach: the contract stays
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(fusb302::ra_set_attached(), true);                               // idempotent
    settle_ms(500);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::ra_run_own();                                                    // the cable re-read's Hard Reset: the source drops and returns
    static int s_sop_prime = 0;
    s_sop_prime = 0;
    fusb302::set_sop_prime_hook(+[](std::uint8_t, std::uint16_t, std::span<const std::uint8_t>) { s_sop_prime++; });
    CHECK_EQ(fusb302::sink_hard_reset(false), true);
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::ra_active(), true);                                     // Ra rides through the source's drop
    CHECK_EQ(g_pin[0], true);
    g_reg[0x40] = 0x20;                                                       // the source is back (Rp on CC2 only)
    fusb302::sink_vbus(5000);
    ready_on_fresh_caps();
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(auto_crc(), true);                                               // SOP' needs the GoodCRC
    push_frame(0xC0, 0x118F, {0xFF008001u});                                  // the source's SOP' Discover Identity
    fusb302::service();
    CHECK_EQ(s_sop_prime >= 1, true);
    clean_up_rd_tests();

    start_attach_to_ready(1);                                                 // the source on CC1: the Ra mode would put its Rd there
    CHECK_EQ(fusb302::ra_set_attached(), false);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Line));
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    clean_up_rd_tests();

    start_attach_to_ready(2);                                                 // a user's contract, not the run's: refused
    trigger_9v();
    release_to_5v();
    fusb302::rd_for_run(false);
    settle_ms(2000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::ra_set_attached(), false);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    CHECK_EQ(g_pin[0], false);
    clean_up_rd_tests();
}

void test_ra_takes_over_a_finished_runs_leftover_contract() {
    start_attach_to_ready();                 // the run's Rd and its PDO 1 answer
    trigger_9v();                            // a step above 5 V
    release_to_5v();                         // the run returns to 5 V (not held)
    fusb302::rd_for_run(false);              // release_run(): the run is over
    fusb302::run_left_mark();
    fusb302::rd_for_run(false);              // START's own release_run() keeps the mark
    settle_ms(2000);                         // Results -> Review on the device
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));   // the contract is still live (the linger)
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::None));
    clean_up_rd_tests();

    start_attach_to_ready();                 // the same leftover, then the user's own `pd attach 9 V` and `pd release` on it:
    fusb302::rd_for_run(false);              // the 5 V contract is the user's now, not the run's
    fusb302::run_left_mark();
    trigger_9v();
    release_to_5v();
    settle_ms(2000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::ra_set(true), false);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    clean_up_rd_tests();

    start_attach_to_ready();                 // another tool's end (PD Stress, twin): no mark, still refused
    trigger_9v();
    CHECK_EQ(fusb302::ra_allowed(true), false);   // asked, not switched: 9 V is nobody's to take over
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    release_to_5v();
    fusb302::rd_for_run(false);
    settle_ms(2000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::ra_allowed(true), true);    // the explicit Ask may; the mode stays off until ra_set
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(fusb302::ra_set(true), false);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    clean_up_rd_tests();
}
// The bench shape: the run owned the Ra and cycled its units (unit_detach / unit_attach set the Rd directly). After the take-over
// the next run's Rd and caps reach a contract again.
void test_ra_take_over_after_a_spoofed_run_with_unit_cycles() {
    reread_style_boot();
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    fusb302::ra_run_own();
    g_reg[0x40] = 0x20;
    ready_on_fresh_caps();
    fusb302::unit_detach();                  // the next unit
    settle_ms(400);
    g_usb.clear();
    fusb302::unit_attach(false);
    ready_on_fresh_caps();
    trigger_9v();                            // the unit's step above 5 V, then the run's release back to 5 V
    release_to_5v();
    fusb302::rd_for_run(false);              // release_run(): Ra mode and Rd off
    fusb302::run_left_mark();
    CHECK_EQ(fusb302::ra_active(), false);
    settle_ms(2000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::ra_set(true), true);   // the next START
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_usb.clear();
    ready_on_fresh_caps();                   // the new run's contract on CC2
    CHECK_EQ(fusb302::ra_active(), true);
    clean_up_rd_tests();
}
// The armed spoof with nobody sinking: never an Rd, and no Auto-CRC either without an Rd of ours (a sink behind the K2 may
// own the attach before the inline latch, OnePlus 15 2026-11-29). With the run-start Rd it ACKs.
void test_armed_spoof_alone_never_presents_rd() {
    passive_attach();
    spoof_hook_on();
    settle_ms(2000);
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(sw0_rd(), 0u);
    fusb302::rd_for_run(true);
    settle_ms(100);
    CHECK_EQ(auto_crc(), true);
    fusb302::rd_for_run(false);
    fusb302::set_sop_prime_hook(nullptr);
    settle_ms(1000);
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(sw0_rd(), 0u);
    clean_up_rd_tests();
}

// `pd release` after `pd attach`: the contract is back at 5 V and unheld; it stays readable for the linger, then Rd goes.
void test_released_contract_lingers_then_drops_rd() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);              // the run is over; the contract at 5 V is all that is left
    trigger_9v();
    settle_ms(2000);
    CHECK_EQ(sw0_rd() != 0, true);           // a held trigger contract owns Rd
    release_to_5v();
    settle_ms(20000);                        // inside the linger: still readable
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(sw0_rd() != 0, true);
    settle_ms(15000 + 2000);                 // linger + Auto-CRC linger + scan slack
    check_rd_gone(false);
    CHECK_EQ(usb_has("[PD] Contract released: Rd off"), true);
    clean_up_rd_tests();
}

void test_released_contract_with_the_spoof_armed_drops_rd_keeps_crc() {
    spoof_hook_on();
    start_attach_to_ready();
    fusb302::rd_for_run(false);
    trigger_9v();
    release_to_5v();
    settle_ms(36000);
    check_rd_gone(true);
    clean_up_rd_tests();
}

// A held trigger contract is the user's: it never lingers out, however long it runs.
void test_held_contract_keeps_rd() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);
    trigger_9v();
    settle_ms(90000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(sw0_rd() != 0, true);
    clean_up_rd_tests();
}

// The re-read's own attach on a forced line, up to a contract at 5 V; `spoof`: the armed e-marker spoof as well.
void reread_attach_forced_to_ready() {
    reread_style_boot();
    fusb302::set_force_line(2);
    CHECK_EQ(fusb302::reread_start(1), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
}

// pd-reread --line 2 then --abort: the forced line goes, the contract and the Rd the attach presented go with it.
void test_reread_abort_after_a_forced_line_releases_rd() {
    reread_attach_forced_to_ready();
    fusb302::reread_abort();
    settle_ms(6000);
    check_rd_gone(false);
    clean_up_rd_tests();
}

// The same with the spoof armed (the Ra experiments): Rd still goes, Auto-CRC stays for the spoof.
void test_reread_abort_with_the_spoof_armed_releases_rd() {
    spoof_hook_on();
    reread_attach_forced_to_ready();
    fusb302::reread_abort();
    settle_ms(6000);
    check_rd_gone(true);
    clean_up_rd_tests();
}

// ---- A trigger after a re-read (k2/rd-held-fix) ----
// Hardware 2026-11-06 (build d0ad00b): `pd-reread --wait 20` leaves a 5 V contract the re-read's attach made, then `pd attach 5000
// 3000` (held). At +39 s Rd went and VBUS fell: the re-read's own "release 30 s after the run" still fired on the held contract.
// Contract: a held trigger contract keeps Rd and the contract until `pd release`, however long since the re-read ended; the
// re-read's attach housekeeping starts its linger over after the release.
// The re-read's attach on a source offering 5 V and 9 V, to Ready at 5 V, then the run to its end (the steps get no answers).
void reread_attach_then_finished() {
    reread_style_boot();
    CHECK_EQ(fusb302::reread_start(1), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    for (int i = 0; i < 400 && fusb302::reread_status().state == pd::RereadState::Running; i++) settle_ms(20);
    CHECK_EQ(int(fusb302::reread_status().state) != int(pd::RereadState::Running), true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));   // inside the re-read linger: the contract is still there
}
// `pd attach` of PDO `pos` after the re-read, answered by the source (Accept, PS_RDY); held.
void attach_after_reread(std::uint8_t pos, std::uint32_t mv) {
    fusb302::sink_set_cap(20000);
    settle_ms(3000);
    CHECK_EQ(int(fusb302::sink_request({pos, std::uint16_t(mv), 3000}, true)), int(pd::Err::Ok));
    CHECK_EQ(fusb302::sink_status().held, true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 3), {});
    push_frame(0xE0, ctl_msg(6, 4), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().pos), int(pos));
    CHECK_EQ(fusb302::sink_status().held, true);
}
void check_held_after_reread(std::uint8_t pos) {
    settle_ms(70000);                        // far past the re-read's 30 s and the 30 s contract linger
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().pos), int(pos));
    CHECK_EQ(fusb302::sink_status().held, true);
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(usb_has("[PD] Contract released"), false);
}
// `pd release` after the tool took the attach over: back to 5 V, not held, and the attach (Rd, contract at 5 V) stays up, the tool's
// to end (`pd-reread --abort`, a detach): the re-read's old release timer no longer fires on it, however long after.
void check_released_keeps_the_attach(std::uint32_t after_ms) {
    fusb302::sink_release();
    if (fusb302::sink_status().pos != 1 || fusb302::sink_status().state != pd::SinkState::Ready) {
        for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
        push_frame(0xE0, ctl_msg(3, 5), {});
        push_frame(0xE0, ctl_msg(6, 6), {});
        for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    }
    CHECK_EQ(int(fusb302::sink_status().pos), 1);
    CHECK_EQ(fusb302::sink_status().held, false);
    settle_ms(10000);
    CHECK_EQ(sw0_rd() != 0, true);           // the 5 V contract stays readable after `pd release`
    settle_ms(after_ms);
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
}
// pd-reread, then `pd attach 5000 3000` on the PDO the re-read's contract already holds.
void test_trigger_on_the_rereads_own_pdo_stays_held() {
    reread_attach_then_finished();
    attach_after_reread(1, 5000);
    check_held_after_reread(1);
    check_released_keeps_the_attach(36000);
    clean_up_rd_tests();
}
// pd-reread, then `pd attach 9000 3000`: another PDO (passes on hardware; kept).
void test_trigger_on_another_pdo_after_a_reread_stays_held() {
    reread_attach_then_finished();
    attach_after_reread(2, 9000);
    check_held_after_reread(2);
    check_released_keeps_the_attach(36000);
    clean_up_rd_tests();
}

// ---- Another tool takes the re-read's attach (k2/attach-owner) ----
// Hardware 2026-11-11 (1.0.0-493, NOVOO RG100 on the top plug): `pd-reread --mask 8`, then PD Stress. The re-read's own 30 s
// release timer ("[REREAD] attach released") fired inside the run's Soft_Reset step and the link went dark. The attach belongs to
// whoever took it over; the release only ever ends an attach nobody took over, and never while a run owns the line.
// A re-read nobody took over: released after its linger, as before.
void test_a_reread_nobody_took_over_still_releases_after_the_linger() {
    reread_attach_then_finished();
    settle_ms(40000);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    check_rd_gone(false);
    clean_up_rd_tests();
}
// A request of another tool after the re-read (PD Stress: Request, then Soft_Reset steps that drop `held`): the attach is the tool's.
void test_a_request_then_a_soft_reset_after_a_reread_is_not_released() {
    reread_attach_then_finished();
    attach_after_reread(2, 9000);
    CHECK_EQ(fusb302::sink_soft_reset(), true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 5), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::sink_status().held, false);   // the Soft_Reset dropped the hold: nothing else keeps the attach
    settle_ms(70000);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(sw0_rd() != 0, true);
    clean_up_rd_tests();
}
// A re-read started or finished while a run owns the line is never released while the run lasts; its linger starts over after.
void test_the_release_never_fires_while_a_run_owner_is_set() {
    reread_attach_then_finished();
    fusb302::set_run_owner(true);
    settle_ms(70000);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(sw0_rd() != 0, true);
    fusb302::set_run_owner(false);
    settle_ms(10000);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);   // the linger starts over when the run ends
    settle_ms(30000);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    clean_up_rd_tests();
}

// `pd-reread --abort` ends the lab attach whoever started it (hardware 2026-11-11: after `pd attach` it released nothing).
// The Rd is gone, the contract with it, and the answer is true.
void check_abort_ends_the_attach() {
    CHECK_EQ(fusb302::reread_abort(), true);
    settle_ms(6000);
    check_rd_gone(false);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
}
void test_abort_after_pd_attach_on_the_rereads_pdo_ends_the_attach() {
    reread_attach_then_finished();
    attach_after_reread(1, 5000);
    check_held_after_reread(1);
    check_abort_ends_the_attach();
    clean_up_rd_tests();
}
void test_abort_after_pd_attach_at_9v_returns_to_5v_and_ends_the_attach() {
    reread_attach_then_finished();
    attach_after_reread(2, 9000);
    CHECK_EQ(fusb302::reread_abort(), true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 5), {});     // the way back to 5 V is Accepted and PS_RDY'd, then the Rd goes
    push_frame(0xE0, ctl_msg(6, 6), {});
    settle_ms(6000);
    check_rd_gone(false);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    clean_up_rd_tests();
}
void test_abort_after_pd_attach_and_pd_release_ends_the_attach() {
    reread_attach_then_finished();
    attach_after_reread(1, 5000);
    fusb302::sink_release();
    settle_ms(40000);                        // the 5 V attach stays up: it is the lab's now, not the re-read's
    CHECK_EQ(sw0_rd() != 0, true);
    check_abort_ends_the_attach();
    clean_up_rd_tests();
}
// A finished re-read whose Rd is still up inside its own linger: `--abort` ends it at once.
void test_abort_after_a_finished_reread_ends_the_attach_at_once() {
    reread_attach_then_finished();
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(fusb302::reread_abort(), true);
    settle_ms(6000);
    check_rd_gone(false);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    clean_up_rd_tests();
}
// Nothing of the lab's held: a no-op that still answers true.
void test_abort_with_nothing_held_is_a_no_op() {
    reread_style_boot();
    CHECK_EQ(fusb302::reread_abort(), true);
    settle_ms(2000);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(usb_has("lab-held attach adopted"), false);
    clean_up_rd_tests();
}
// A run owns the line: refused, nothing changed, and the run's attach stays.
void test_abort_is_refused_while_a_run_owns_the_line() {
    reread_attach_then_finished();
    attach_after_reread(1, 5000);
    fusb302::set_run_owner(true);
    CHECK_EQ(fusb302::reread_abort(), false);
    settle_ms(70000);
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    fusb302::set_run_owner(false);
    clean_up_rd_tests();
}
// A real sink inline: refused, its Rd is never touched.
void test_abort_is_refused_inline() {
    reread_style_boot();
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::reread_abort(), false);
    fusb302::set_inline(false);
    clean_up_rd_tests();
}

// pd-reread --ra on ... then `--ra off --line 0` and --abort: PC13 low, Rd off, contract gone.
void test_ra_off_then_abort_releases_rd() {
    spoof_hook_on();
    reread_style_boot();
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(fusb302::reread_start(1), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(sw0_rd(), 2u);                  // Rd on CC2 alone beside the Ra
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::ra_set(false);
    fusb302::set_force_line(0);
    fusb302::reread_abort();
    settle_ms(6000);
    check_rd_gone(true);
    CHECK_EQ(g_pin[0], false);
    clean_up_rd_tests();
}

// debug detach: a CC-level detach. Every owner is dropped and Rd stays off for the hold (longer than tPDDebounce), never
// a display-only override.
void test_cc_detach_drops_rd_for_longer_than_the_debounce() {
    start_attach_to_ready();
    CHECK_EQ(sw0_rd() != 0, true);
    g_log.clear();
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::cc_detach(), true);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    while (g_ms - t0 < k2::pd::kRdHoldMs - 100) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // > 100..200 ms debounce, inside the hold
    for (const std::string& e : g_log)
        if (e.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoi(e.substr(5), nullptr, 16) & 3, 0);
    settle_ms(3000);
    CHECK_EQ(sw0_rd(), 0u);                  // nothing owns Rd afterwards either
    clean_up_rd_tests();
}

// The warm START (k2/wake-gap): the Ra goes on over a live attach, the Rd is paused, and nothing may put the Rd back for the
// whole gap (kRdOffGapMs, what the source needs to see a real detach). Only then rd_for_run(true) presents it again.
// The CC path as the source's connector sees it: PC13 (Ra), PC14 and PC15 (the chip's switches) all low. Only then is a gap a detach (hardware
// 2026-11-29, OnePlus 120W: Rd off with the 1 kohm Ra still on CC1 never dropped VBUS; `debug cc-matrix 0` did).
static bool cc_path_open() { return !g_pin[0] && !g_pin[1] && !g_pin[2]; }
static int log_at(const char* e, std::size_t from = 0) {
    for (std::size_t i = from; i < g_log.size(); i++) if (g_log[i] == e) return int(i);
    return -1;
}
static int first_pd_write(std::size_t from) {   // the first SWITCHES0 write with a pull-down: the Rd reaching the chip
    for (std::size_t i = from; i < g_log.size(); i++)
        if (g_log[i].rfind("W 02=", 0) == 0 && (std::stoi(g_log[i].substr(5), nullptr, 16) & 3) != 0) return int(i);
    return -1;
}
// The restore after a gap, in the order a source samples it: the Ra on the connector first, then the chip's switches, then the Rd.
static void check_restore_order(std::size_t from) {
    const int ra = log_at("PC13=1", from);
    const int c1 = log_at("PC14=1", from), c2 = log_at("PC15=1", from);
    const int sw = c1 < 0 ? c2 : c2 < 0 ? c1 : std::min(c1, c2);
    const int rd = first_pd_write(from);
    CHECK_EQ(ra >= 0, true);
    CHECK_EQ(sw >= 0, true);
    CHECK_EQ(rd >= 0, true);
    CHECK_EQ(ra < sw, true);
    CHECK_EQ(sw < rd, true);
}
static int g_gap_vbus = 5000;
static std::int32_t gap_vbus() { return g_gap_vbus; }
static void gap_keeps_the_rd_off() {
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::rd_for_run_pause();                              // (the Ra's own write before it is the same tick: no time passes)
    g_log.clear();
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(cc_path_open(), true);                           // Ra, PC14 and PC15 all open: the source sees nothing on CC
    CHECK_EQ(int(fusb302::active_cc()), 0);                   // the pause leaves the unit unattached: no detach tracker runs, only the scan could re-close
    fusb302::set_vbus_source(gap_vbus);
    while (g_ms - t0 < k2::pd::kRdOffGapMs - 40) {
        g_gap_vbus = g_ms - t0 < 250 ? 5000 : 0;              // the source drops its VBUS in the gap (hardware: within 250 ms); the path must stay open under it
        fusb302::sink_vbus(g_gap_vbus);
        g_ms += 20; fusb302::poll(); fusb302::service();
        CHECK_EQ(fusb302::ra_active(), true);
        CHECK_EQ(cc_path_open(), true);                       // no scan, no hold expiry, no detach path closes anything
    }
    g_gap_vbus = 5000;                                        // ... and it is back
    g_ms += 20; fusb302::poll(); fusb302::service();
    CHECK_EQ(cc_path_open(), true);
    for (const std::string& e : g_log) {
        if (e.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoi(e.substr(5), nullptr, 16) & 3, 0);   // no pull-down in the gap
        CHECK_EQ(e == "PC13=1" || e == "PC14=1" || e == "PC15=1", false);                      // nothing closed the path in the gap
    }
    CHECK_EQ(sw0_rd(), 0u);
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);                // the gap is over: the Rd on one line
    CHECK_EQ(sw0_rd() != 0, true);
    check_restore_order(0);
    CHECK_EQ(g_pin[0], true);                                 // the Ra mode is back as it was armed
    CHECK_EQ(g_pin[1] || g_pin[2], true);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // the safety expiry finds nothing left to restore
    CHECK_EQ(g_pin[0], true);
    fusb302::set_vbus_source(nullptr);
}
// The UI never comes back (the page was left, the run aborted): the driver's own expiry gives the path back, Ra and switches, no Rd.
static void gap_abandoned_restores_itself() {
    CHECK_EQ(fusb302::ra_set(true), true);
    fusb302::rd_for_run_pause();
    CHECK_EQ(cc_path_open(), true);
    g_log.clear();
    for (int i = 0; i < 40 && cc_path_open(); i++) { g_ms += 100; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(cc_path_open(), false);
    CHECK_EQ(g_pin[0], true);                                 // the Ra mode armed before the gap is still armed
    CHECK_EQ(g_pin[1] || g_pin[2], true);
    CHECK_EQ(log_at("PC13=1") >= 0 && (log_at("PC14=1") < 0 || log_at("PC13=1") < log_at("PC14=1")) &&
             (log_at("PC15=1") < 0 || log_at("PC13=1") < log_at("PC15=1")), true);
    CHECK_EQ(sw0_rd(), 0u);                                   // nobody owns the Rd any more
}
// PD Spec after `pd attach` (the shell's unit_attach: the run-start Rd is on, the contract is the K2's own).
void test_warm_start_gap_after_pd_attach() {
    start_attach_to_ready();
    spoof_hook_on();
    CHECK_EQ(sw0_rd() != 0, true);
    gap_keeps_the_rd_off();
    clean_up_rd_tests();
}
// The charger test's order: a finished run's leftover contract (marked, Rd released), then the Ra, then the pause.
void test_warm_start_gap_after_a_finished_run() {
    start_attach_to_ready();
    spoof_hook_on();
    trigger_9v();                            // a step above 5 V, then back (the run's own contract)
    release_to_5v();
    fusb302::rd_for_run(false);              // release_run(): the run is over
    fusb302::run_left_mark();
    fusb302::rd_for_run(false);              // START's own release_run() keeps the mark
    settle_ms(2000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    gap_keeps_the_rd_off();
    clean_up_rd_tests();
}

// Nobody comes back after the gap: the driver closes the path itself.
void test_warm_gap_abandoned_restores_the_path() {
    start_attach_to_ready();
    spoof_hook_on();
    gap_abandoned_restores_itself();
    clean_up_rd_tests();
}

void test_cc_detach_opens_the_path_for_the_hold() {
    start_attach_to_ready();
    CHECK_EQ(cc_path_open(), false);
    g_log.clear();
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::cc_detach(), true);
    CHECK_EQ(cc_path_open(), true);                          // the connector shows nothing, not only an Rd that is off
    while (g_ms - t0 < k2::pd::kRdHoldMs - 100) {
        g_ms += 20; fusb302::poll(); fusb302::service();
        CHECK_EQ(cc_path_open(), true);                      // the scan stays out of the hold
    }
    settle_ms(3000);
    CHECK_EQ(g_pin[1] && g_pin[2], true);                    // the path is back for the passive scan
    CHECK_EQ(g_pin[0], false);                               // no Ra was armed
    CHECK_EQ(sw0_rd(), 0u);
    clean_up_rd_tests();
}
// The unit cycle of a run with the Ra mode: unit_detach opens the CC path (the source cannot see a Ra with the Rd off as a detach), and
// unit_attach gives it back Ra first, then the switches, then the Rd.
void test_unit_detach_opens_the_path_and_unit_attach_restores_it() {
    start_attach_to_ready();
    spoof_hook_on();
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_log.clear();
    fusb302::unit_detach();
    CHECK_EQ(cc_path_open(), true);
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); CHECK_EQ(cc_path_open(), true); }
    CHECK_EQ(fusb302::ra_active(), true);
    for (int i = 0; i < 450; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); CHECK_EQ(cc_path_open(), true); }   // 9.8 s: a dark wait that runs to its 10 s max keeps the detach
    g_log.clear();
    fusb302::unit_attach(false);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(g_pin[1] || g_pin[2], true);
    check_restore_order(0);
    clean_up_rd_tests();
}

// PD Spec's detach check: rd_gap_begin opens the CC path with the Rd off (VBUS falls, the tracker sees a detach, not a glitch of the Rd), and
// rd_gap_end gives it back Ra, switches, Rd. A pinned (charger-powered) or inline K2 keeps the Rd-only gap.
void test_rd_gap_is_a_real_detach_for_a_free_k2() {
    start_attach_to_ready();
    spoof_hook_on();
    CHECK_EQ(fusb302::ra_set(true), true);
    g_log.clear();
    CHECK_EQ(fusb302::rd_gap_begin(3000), true);
    CHECK_EQ(cc_path_open(), true);
    CHECK_EQ(sw0_rd(), 0u);
    const std::uint32_t t0 = g_ms;
    fusb302::set_vbus_source(gap_vbus);
    g_usb.clear();
    while (g_ms - t0 < 2400) {   // longer than the shared 1.5 s gap: the caller's own length rules, the safety expiry comes after it
        g_gap_vbus = g_ms - t0 < 300 ? 5000 : 0;
        fusb302::sink_vbus(g_gap_vbus);
        g_ms += 20; fusb302::poll(); fusb302::service();
        CHECK_EQ(cc_path_open(), true);
    }
    for (const std::string& e : g_log) if (e.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoi(e.substr(5), nullptr, 16) & 3, 0);   // the detach never wrote the Rd back mid-gap
    CHECK_EQ(sw0_rd(), 0u);
    g_log.clear();
    g_gap_vbus = 5000;
    fusb302::rd_gap_end();
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(g_pin[0], true);
    check_restore_order(0);
    fusb302::set_vbus_source(nullptr);
    clean_up_rd_tests();
}
// The same on a live attach with no Ra mode (the detach family's case): the unit is still attached when the path opens, so the tracker runs
// in the gap, sees VBUS and the Rp go (hardware: "Detach: no Rp" ~500 ms after the open path), and its detach_reset must not close the
// path before rd_gap_end. Its apply_rd loads the idle Rd into the chip (behind the open switches, invisible to the source).
void test_rd_gap_detach_tracker_fires_inside_the_gap() {
    start_attach_to_ready();
    CHECK_EQ(int(fusb302::active_cc()), 1);
    g_log.clear();
    g_usb.clear();
    CHECK_EQ(fusb302::rd_gap_begin(3000), true);
    CHECK_EQ(cc_path_open(), true);
    g_reg[0x40] = 0x00;                                        // no Rp on the line: the chip's comparator goes quiet with the open switches
    const std::uint32_t t0 = g_ms;
    while (g_ms - t0 < 2400) {
        fusb302::sink_vbus(g_ms - t0 < 250 ? 5000 : 0);
        g_ms += 20; fusb302::poll(); fusb302::service();
        CHECK_EQ(cc_path_open(), true);
    }
    CHECK_EQ(usb_has("Detach"), true);                         // the tracker fired inside the gap
    CHECK_EQ(int(fusb302::active_cc()), 0);
    for (const std::string& e : g_log) {
        CHECK_EQ(e == "PC13=1" || e == "PC14=1" || e == "PC15=1", false);   // detach_reset closed nothing
        // (it does write the idle Rd into the chip, behind the open switches: the connector sees nothing until rd_gap_end closes them)
    }
    g_log.clear();
    fusb302::sink_vbus(-1);
    fusb302::rd_gap_end();
    CHECK_EQ(sw0_rd() != 0, true);
    const int c1 = log_at("PC14=1"), c2 = log_at("PC15=1");
    CHECK_EQ(c1 >= 0 || c2 >= 0, true);
    CHECK_EQ((c1 >= 0 ? c1 : c2) < first_pd_write(0), true);   // switches before the Rd
    clean_up_rd_tests();
}
void power_cycle_forget_pin();
void test_rd_gap_keeps_the_rd_only_gap_when_pinned_or_inline() {
    reset_world();
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    g_log.clear();
    CHECK_EQ(fusb302::rd_gap_begin(3000), false);            // charger-powered: the path stays, the Rd glitch is all there is
    CHECK_EQ(cc_path_open(), false);
    fusb302::rd_gap_end();
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);                       // the pin is back
    power_cycle_forget_pin();
    passive_attach();
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::rd_gap_begin(3000), false);
    CHECK_EQ(cc_path_open(), false);
    fusb302::rd_gap_end();
    fusb302::set_inline(false);
    clean_up_rd_tests();
}

// The cable read in the middle of a gap (the UI's e-marker read after a pause): the read owns the path, it must not silently fail.
void test_emarker_read_inside_a_gap() {
    reset_world();
    g_cable.cc = 1;
    fusb302::rd_for_run_pause();
    CHECK_EQ(cc_path_open(), true);
    const bool found = fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
    CHECK_EQ(found, true);
    CHECK_EQ(fusb302::emarker().valid, true);
    clean_up_rd_tests();
}
// A charger-powered (pinned) K2 keeps its path on unit_detach: opening it would be the Rd glitch that killed it (2026-11-06).
void test_unit_detach_pinned_keeps_the_path() {
    reset_world();
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    fusb302::unit_detach();
    CHECK_EQ(cc_path_open(), false);
    power_cycle_forget_pin();
    clean_up_rd_tests();
}

void test_cc_detach_refused_inline() {
    passive_attach();
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::cc_detach(), false);
    fusb302::set_inline(false);
    clean_up_rd_tests();
}

// ---- HID-powered vs charger-powered boot (k2/self-power-hid-gate) ----
// Hardware 2026-11-06 (K2 on HID power, charger brick on the top plug): the self-power merge left Rd on both lines after a
// flash, kept Rd on CC2 through `pd-reread --abort`, and inherited Rd across `k2_remote reboot`. A K2 powered over HID has
// no pin and no pin mark: its boot is passive on every path (cold start, flash, reboot), and the chip's own SWITCHES0 (power-on
// 0x03, a reread's or a run's Rd) is never a reason to keep Rd. Only a mark written by a pinned boot (key mode / charger-powered
// resume) survives a warm reset.
bool wrote_pdwn_to_sw0() {
    for (const std::string& s : g_log)
        if (s.rfind("W 02=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 3u) != 0) return true;
    return false;
}
int first_log(const char* prefix) {
    for (std::size_t i = 0; i < g_log.size(); i++)
        if (g_log[i].rfind(prefix, 0) == 0) return int(i);
    return -1;
}
void power_cycle_forget_pin() {   // leaves no pin, no mark behind (the tests share the driver's statics)
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
}

// (a) HID-powered cold boot: SWITCHES0 never gets a PDWN bit before the main loop, and the passive write comes before the CC
// switches close, so the chip's power-on Rd on both lines never reaches the connector.
void test_hid_cold_boot_is_passive_before_the_main_loop() {
    reset_world();                       // chip at its power-on default: SWITCHES0 0x03
    g_mark = bootmode::pin_mark(0x02);   // a stale mark (battery-backed registers) means nothing after a power-on reset
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    CHECK_EQ(wrote_pdwn_to_sw0(), false);
    CHECK_EQ(fusb302::self_powered(), false);
    CHECK_EQ(fusb302::rd_inherited(), false);
    CHECK_EQ(int(g_mark), 0);
    const int w = first_log("W 02=00"), c1 = first_log("PC14=1"), c2 = first_log("PC15=1");
    CHECK_EQ(w >= 0, true);
    CHECK_EQ(c1 < 0 || w < c1, true);
    CHECK_EQ(c2 < 0 || w < c2, true);
    fusb302::init();                     // the main loop's quiet start keeps it passive
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(wrote_pdwn_to_sw0(), false);
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
}

// (b) HID-powered warm reset (a flash, `k2_remote reboot`, a watchdog): a detach, whatever the chip still says.
void test_hid_warm_reset_inherits_no_rd() {
    for (unsigned leftover : {0x03u, 0x02u, 0x01u}) {
        reset_world();
        g_reg[0x02] = std::uint8_t(leftover);   // the power-on default after a chip reset, a reread's or a run's Rd
        g_mark = 0;                             // never pinned: HID power
        fusb302::self_power_early(bootmode::Mode::Plain, true);
        CHECK_EQ(int(g_reg[0x02] & 3), 0);
        CHECK_EQ(wrote_pdwn_to_sw0(), false);
        CHECK_EQ(fusb302::self_powered(), false);
        CHECK_EQ(fusb302::rd_inherited(), false);
        CHECK_EQ(int(fusb302::pin_rd()), 0);
    }
}

// (c) pd-reread on a HID-powered boot: the abort gives Rd back (it used to stay on CC2 and hold the brick at 5 V), and a reboot
// in the middle of it is a detach too. The boot state itself must be Rd off: check_back_to_boot only compares with it.
void test_hid_reread_abort_releases_rd() {
    reset_world();
    g_reg[0x02] = 0x02;                  // Rd on CC2 left over from before the reset
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::Plain, true);
    const AttachState boot = reread_attach_to_ready(false);
    CHECK_EQ(int(boot.sw0 & 3), 0);
    CHECK_EQ(sw0_rd() != 0, true);       // the reread's own attach holds Rd now
    fusb302::reread_abort();
    settle_ms(4000);
    check_back_to_boot(boot);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(int(fusb302::pin_rd()), 0);
    end_start_test();
}

void test_hid_reboot_during_a_reread_is_a_detach() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    (void)reread_attach_to_ready(false);
    CHECK_EQ(sw0_rd() != 0, true);       // the reread presents Rd; VBUS from the brick hangs on it
    g_log.clear();
    fusb302::self_power_early(bootmode::Mode::Plain, true);   // `k2_remote reboot`: warm reset, chip keeps SWITCHES0
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(wrote_pdwn_to_sw0(), false);
    CHECK_EQ(fusb302::rd_inherited(), false);
    fusb302::reread_abort();             // the simulated reboot kept the driver's statics: end the attach the way the others do
    settle_ms(4000);
    end_start_test();
    power_cycle_forget_pin();
}

// The charger-powered side stays as designed: a key mode pins its line and marks it, a plain warm reset keeps the marked pin
// (even when the chip itself says nothing), releasing it clears the mark, and a run's detach (leave / restore) keeps the mark.
void test_charger_powered_pin_is_marked_and_survives_a_warm_reset() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x02)));
    CHECK_EQ(fusb302::rd_inherited(), false);
    fusb302::self_power_leave();         // a run's detach drops the pin ...
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x02)));   // ... but the K2 is still charger-powered: the mark stays
    fusb302::self_power_restore();
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    // power glitch / watchdog: warm reset without a key, the chip lost its register (default after its own reset)
    g_reg[0x02] = 0x00;
    g_log.clear();
    fusb302::self_power_early(bootmode::Mode::Plain, true);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    CHECK_EQ(fusb302::rd_inherited(), true);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    CHECK_EQ(first_log("W 02=02") >= 0, true);
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x02)));
    fusb302::self_power_release();       // no journal to resume: Rd goes, the mark with it
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    CHECK_EQ(int(g_mark), 0);
    CHECK_EQ(fusb302::self_powered(), false);
    fusb302::self_power_early(bootmode::Mode::Plain, true);   // the next warm reset is passive
    CHECK_EQ(fusb302::self_powered(), false);
    fusb302::self_power_early(bootmode::Mode::OkRdCc1, true);
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x01)));
    power_cycle_forget_pin();
    CHECK_EQ(int(g_mark), 0);
}

// ---- No Rd on both lines in a key mode (k2/plus-boot-rd) ----
// Hardware 2026-11-06 (OnePlus 120W brick on the top plug, K2 on HID power, PLUS held at boot): 300 ms after reset the widen put
// Rd on both lines. Rd/Rd is the Type-C Debug Accessory signature: the brick turned its Rp off on both pins and stayed off until
// the plug was pulled. A key mode presents ONE Rd (mode 3 = CC2), and moves it at most once.
bool wrote_rd_pair_to_sw0() {
    for (const std::string& s : g_log)
        if (s.rfind("W 02=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 3u) == 3u) return true;
    return false;
}

void test_key_mode_never_presents_rd_on_both_lines() {
    for (bootmode::Mode m : {bootmode::Mode::PlusRdCc2, bootmode::Mode::OkRdCc1}) {
        const unsigned pin = bootmode::sw0(m);
        reset_world();
        g_mark = 0;
        fusb302::self_power_early(m, false);
        g_log.clear();
        fusb302::init();
        // On a pinned boot the boot reset is PD_RESET only (SW_RES would restore the power-on Rd/Rd for ~0.13 ms),
        // so SWITCHES0 never leaves the pin; the write right after the reset restates it anyway.
        const int r = first_log("W 0C=");
        CHECK_EQ(r >= 0 && r + 1 < int(g_log.size()), true);
        if (r >= 0 && r + 1 < int(g_log.size())) CHECK_EQ(g_log[std::size_t(r + 1)] == "W 02=" + hex(pin), true);
        settle_ms(1200);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
        CHECK_EQ(auto_crc(), false);          // key-mode idle is PD-silent: nothing ACKs, nothing transmits
        CHECK_EQ(g_txfifo.empty(), true);
        // a run start with no CC known yet used to add both lines (start_rd_lines), pin included
        CHECK_EQ(fusb302::rd_for_run(true), true);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
        fusb302::rd_for_run(false);
        // the charger test's unit cycle: detach drops the pin, attach brings it back before presenting Rd
        fusb302::unit_detach();
        CHECK_EQ(sw0_rd(), 0u);
        fusb302::unit_attach(false);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
        settle_ms(200);
        CHECK_EQ(wrote_rd_pair_to_sw0(), false);
        CHECK_EQ(int(fusb302::pin_rd()), int(pin));
        fusb302::unit_detach();
        fusb302::rd_for_run(false);
        end_start_test();
        power_cycle_forget_pin();
    }
}

// A mark with both bits (an older build's widened pin) is no mark: the K2 boots passive instead of re-presenting Rd/Rd.
void test_a_stale_pair_mark_boots_passive() {
    reset_world();
    g_mark = std::uint16_t(bootmode::kPinMarkMagic | 0x03);
    fusb302::self_power_early(bootmode::Mode::Plain, true);
    CHECK_EQ(int(fusb302::pin_rd()), 0);
    CHECK_EQ(fusb302::rd_inherited(), false);
    CHECK_EQ(wrote_pdwn_to_sw0(), false);
    power_cycle_forget_pin();
}

// The single Rd moves to the other line at most once per boot; the mark and the run-detach restore follow it.
void test_self_power_move_moves_the_single_rd_once() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(fusb302::self_power_move(1), false);            // no pin, nothing to move
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::init();
    CHECK_EQ(fusb302::self_power_move(2), false);            // already there
    CHECK_EQ(fusb302::self_power_move(3), false);            // never both
    CHECK_EQ(fusb302::self_power_move(0), false);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    g_log.clear();
    CHECK_EQ(fusb302::self_power_move(1), true);
    CHECK_EQ(int(fusb302::pin_rd()), 1);
    CHECK_EQ(first_log("W 02=01") >= 0, true);
    CHECK_EQ(int(g_reg[0x02] & 3), 1);
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x01)));
    g_log.clear();
    CHECK_EQ(fusb302::self_power_move(2), false);            // once: no ping-pong
    CHECK_EQ(int(fusb302::pin_rd()), 1);
    CHECK_EQ(first_log("W 02="), -1);
    fusb302::self_power_leave();                             // a run's detach, then the restore: the moved line comes back
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    fusb302::self_power_restore();
    CHECK_EQ(int(fusb302::pin_rd()), 1);
    CHECK_EQ(int(g_reg[0x02] & 3), 1);
    CHECK_EQ(wrote_rd_pair_to_sw0(), false);
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);   // the next boot may move again
    CHECK_EQ(fusb302::self_power_move(1), true);
    power_cycle_forget_pin();
}

// Hardware 2026-11-06 (OnePlus 120W): the pd-reread's attach on an already known line (the passive scan had taken it) turned
// Auto-CRC on through its Identify demand, but made no Request (a Request needs caps of this attach, and none had arrived):
// the first Source_Capabilities got our GoodCRC and nothing followed, the source's SenderResponseTimer ran out and it sent a
// Hard Reset 27 ms later (VBUS to 0.37 V for ~650 ms: harmless on HID, fatal on a charger-powered K2). Caps the chip
// ACKed always get a Request within the timer.
bool pdo_request_on_the_wire() {
    for (std::size_t i = 0; i + 6 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13) {   // SOP
            const unsigned h = g_txfifo[i + 5] | (unsigned(g_txfifo[i + 6]) << 8);
            return (h & 0x1F) == 2 && ((h >> 12) & 7) == 1;   // Request, one data object
        }
    return false;
}

void test_acked_caps_get_a_request_when_a_reread_attaches_on_a_known_line() {
    passive_attach();                                        // the passive scan took the line; no caps in this attach yet
    CHECK_EQ(fusb302::reread_start(1), true);                // no caps yet: Rd goes up with attach-sniff window open
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(auto_crc(), false);                             // Auto-CRC stays off for SOP' during the attach-sniff window
    CHECK_EQ(unsigned(g_reg[0x07] & 0x01u), 1u);             // ENSOP1 stays on
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // past pd::kAttachSniffMs
    CHECK_EQ(auto_crc(), true);                              // the reread's Identify demand: the chip GoodCRCs the caps
    g_txfifo.clear();
    send_caps_5v_9v(0);
    int passes = 0;                                          // 1 ms service() passes: the source's timer is 24-30 ms
    while (passes < 10 && !pdo_request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);
    CHECK_EQ(passes <= 5, true);
    CHECK_EQ(int(fusb302::sink_status().state) != int(pd::SinkState::Idle), true);
    clean_up_rd_tests();
}

// The same caps with Auto-CRC off (the passive idle path) get no GoodCRC and no Request: PD-silent stays silent.
void test_unacked_caps_stay_unanswered_in_the_passive_idle_path() {
    passive_attach();
    CHECK_EQ(auto_crc(), false);
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(pdo_request_on_the_wire(), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    clean_up_rd_tests();
}

// ---- unit_hold: the unit boundary of a self-powered run (k2/selfpower-run) ----
// A K2 powered by the brick under test through its pinned Rd must never show a detach: unit_detach() opened the CC lines and the
// OnePlus 120W cut VBUS (hardware 2026-11-06). unit_hold() changes nothing on the wire but the protocol state.
bool soft_reset_on_the_wire() {
    for (std::size_t i = 0; i + 6 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13) {   // SOP
            const unsigned h = g_txfifo[i + 5] | (unsigned(g_txfifo[i + 6]) << 8);
            if ((h & 0x1F) == 13 && ((h >> 12) & 7) == 0) return true;   // Soft_Reset, no data objects
        }
    return false;
}

// The source's Soft_Reset inside the attach sniff (Anker A120M after a charger test's legacy exit, 2026-12-23: Rd back on, the
// Soft_Reset 173 ms later, three PHY copies 1.5 ms apart) was refused ("TX refused (passive)") and ended in its Hard Reset. It ends
// the sniff: that copy had no GoodCRC and is dropped, the PHY retry is accepted.
void test_a_soft_reset_inside_the_attach_sniff_is_answered() {
    attach_for_start();
    fusb302::service();
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0u);             // the sniff holds Auto-CRC off
    g_txfifo.clear();
    g_log.clear();
    g_usb.clear();
    push_frame(0xE0, ctl_msg(0x0D, 0), {});
    for (int i = 0; i < 6; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(unsigned(g_reg[0x03] & 0x04u), 0x04u);          // Auto-CRC on for the resend
    CHECK_EQ(usb_has("TX refused"), false);
    CHECK_EQ(g_phy.sent, 1);
    bool accept = false;
    for (std::size_t i = 0; i + 6 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13) {   // SOP
            const unsigned h = g_txfifo[i + 5] | (unsigned(g_txfifo[i + 6]) << 8);
            accept |= (h & 0x1F) == 3 && ((h >> 12) & 7) == 0;
        }
    CHECK_EQ(accept, true);
    CHECK_EQ(find_from("PHY RETRY") >= 0 && find_from("PHY RETRY") < find_from("W 06=01"), true);   // the Accept answers the retry
    g_txfifo.clear();
    send_caps_5v3a();                                        // the source re-announces after our Accept
    for (int i = 0; i < 4; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    end_start_test();
}

bool wrote_rd_change_to_sw0(unsigned pin) {   // any SWITCHES0 write that takes the pinned Rd away or adds the other line
    for (const std::string& s : g_log)
        if (s.rfind("W 02=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 3u) != pin) return true;
    return false;
}

void test_unit_hold_keeps_the_pinned_rd_and_never_opens_cc() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::OkRdCc1, false);
    const unsigned pin = 1;
    fusb302::init();
    fusb302::set_proactive_discover(false);
    settle_ms(200);
    CHECK_EQ(fusb302::rd_for_run(true), true);               // the run start
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);                   // the run start's contract at 5 V
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::self_powered(), true);

    // PD unit: Soft_Reset on the wire, the pinned Rd stays, the source's fresh caps get PDO 1 again
    g_log.clear();
    g_txfifo.clear();
    fusb302::unit_hold(false);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(soft_reset_on_the_wire(), true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(int(fusb302::sink_status().pos), 0);
    CHECK_EQ(wrote_rd_change_to_sw0(pin), false);
    CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
    CHECK_EQ(usb_has("CC open"), false);
    CHECK_EQ(fusb302::self_powered(), true);                 // the pin is never given up
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept for the Soft_Reset
    send_caps_5v3a();
    int passes = 0;
    while (passes < 10 && !request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(request_on_the_wire(), true);                   // PDO 1 again, inside the source's response timer
    CHECK_EQ(passes <= 5, true);
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(wrote_rd_change_to_sw0(pin), false);

    // Legacy unit: PD-silent, the Rd stays, no CC open; re-announced caps get neither a GoodCRC nor a Request
    g_log.clear();
    g_txfifo.clear();
    fusb302::unit_hold(true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(g_reg[0x03] & 0x04), 0);                    // Auto-CRC off
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6) | (2u << 9)), {0x0801912Cu});
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), false);
    CHECK_EQ(soft_reset_on_the_wire(), false);
    CHECK_EQ(wrote_rd_change_to_sw0(pin), false);
    CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
    CHECK_EQ(usb_has("CC open"), false);
    CHECK_EQ(fusb302::self_powered(), true);

    // back to a PD unit after the legacy one: PD-active again, Soft_Reset out, still no Rd change
    g_log.clear();
    g_txfifo.clear();
    fusb302::unit_hold(false);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(soft_reset_on_the_wire(), true);
    CHECK_EQ(wrote_rd_change_to_sw0(pin), false);

    fusb302::unit_detach();                                  // a real detach ends the test the way the others do
    fusb302::rd_for_run(false);
    end_start_test();
    power_cycle_forget_pin();
}

// ---- self-hold: a self-powered K2 takes a plain 5 V contract as soon as caps arrive (k2/selfpower-pd-contract) ----
// Hardware 2026-11-06 (OnePlus 120W brick on the top plug, PLUS boot): the key-mode idle is PD-silent (Auto-CRC off), so the
// brick's Source_Capabilities were never GoodCRC'd. It retried for 7-10 s, then went to PE_SRC_Disabled for the attach, and the
// run's evidence read "pdo_count 0": every PD row "not advertised". Reviving PD needs a detach or Hard Reset, either one cuts VBUS
// and kills a K2 that lives on it. So a pinned-Rd K2 answers from the start: Auto-CRC on while attached, PDO 1 at a modest
// current within tSenderResponse, Ready, answering every re-announce; and it never sends a Hard Reset itself.
bool hard_reset_written() {   // CONTROL3 with SEND_HARD_RESET (0x40)
    for (const std::string& s : g_log)
        if (s.rfind("W 09=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 0x40u)) return true;
    return false;
}
// The data object of the Request the last transmit left in the TX FIFO; 0 when it is none.
std::uint32_t request_rdo() {
    if (!pdo_request_on_the_wire()) return 0;
    for (std::size_t i = 0; i + 10 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13)
            return g_txfifo[i + 7] | (std::uint32_t(g_txfifo[i + 8]) << 8) | (std::uint32_t(g_txfifo[i + 9]) << 16) |
                   (std::uint32_t(g_txfifo[i + 10]) << 24);
    return 0;
}
// A source that announces its caps every 150 ms and gives the attach up after `give_up_after` announcements nobody GoodCRC'd
// (the brick: ~7-10 s). One whose announcement was GoodCRC'd waits for the Request (its SenderResponseTimer) and says no more.
struct RetrySource {
    unsigned give_up_after;
    std::uint32_t next_ms;
    unsigned unacked = 0, sent = 0, id = 0;
    bool gave_up = false, waiting = false;
    RetrySource(unsigned n, std::uint32_t first_ms) : give_up_after(n), next_ms(first_ms) {}
    void tick() {   // once per 1 ms pass, before service()
        if (gave_up || waiting || std::int32_t(g_ms - next_ms) < 0) return;
        next_ms = g_ms + 150;
        const bool acked = auto_crc();   // what the chip does with this frame
        send_caps_5v_9v(id++ & 7);
        ++sent;
        if (acked) waiting = true;
        else if (++unacked >= give_up_after) gave_up = true;
    }
    void reannounce(std::uint32_t at_ms) { waiting = false; gave_up = false; unacked = 0; next_ms = at_ms; }
};
void ms_pass(RetrySource& src, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        g_ms += 1;
        src.tick();
        fusb302::service();
        if ((g_ms % 20) == 0) fusb302::poll();
    }
}
std::uint32_t g_hr_base = 0;
// Boot a pinned K2 (key mode, or the pin inherited by a warm reset) and attach a source to it. Returns the pin.
unsigned self_hold_boot(int how) {   // 0 PLUS, 1 OK, 2 inherited pin (CC2) after a warm reset
    reset_world();
    g_mark = how == 2 ? bootmode::pin_mark(0x02) : std::uint16_t(0);
    if (how == 2) fusb302::self_power_early(bootmode::Mode::Plain, true);
    else fusb302::self_power_early(how == 0 ? bootmode::Mode::PlusRdCc2 : bootmode::Mode::OkRdCc1, false);
    const unsigned pin = fusb302::pin_rd();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
    settle_ms(200);
    CHECK_EQ(auto_crc(), false);             // nothing attached: PD-silent, the passive idle
    CHECK_EQ(g_txfifo.empty(), true);
    g_reg[0x40] = 0x20;                      // the brick's Rp shows up
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_hr_base = fusb302::sink_status().hard_resets;   // the counter outlives detaches (earlier cases leave theirs in it)
    return pin;
}
unsigned hard_resets_since_boot() { return unsigned(fusb302::sink_status().hard_resets - g_hr_base); }
void self_hold_end() {
    fusb302::unit_detach();
    end_start_test();
    power_cycle_forget_pin();
}

void test_self_hold_boots_take_the_5v_contract_as_soon_as_caps_arrive() {
    for (int how = 0; how < 3; how++) {
        const unsigned pin = self_hold_boot(how);
        CHECK_EQ(pin != 0, true);
        for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
        CHECK_EQ(auto_crc(), true);          // on from the attach, before any caps: the first announcement is GoodCRC'd
        g_log.clear();
        g_txfifo.clear();
        RetrySource src(4, g_ms + 27);       // the first caps ~27 ms after the attach; the brick gives up after 4 unacked
        unsigned passes = 0;
        while (passes < 120 && !pdo_request_on_the_wire()) { ms_pass(src, 1); ++passes; }
        CHECK_EQ(pdo_request_on_the_wire(), true);
        CHECK_EQ(passes <= 27 + 5, true);    // the Request leaves within ~5 ms of the caps (tSenderResponse is 24-30 ms)
        CHECK_EQ(src.sent, 1u);
        const std::uint32_t rdo = request_rdo();
        CHECK_EQ(int((rdo >> 28) & 7), 1);   // PDO 1
        CHECK_EQ(int((rdo >> 10) & 0x3FF), 100);   // operating current 1 A (modest), not the PDO's 3 A
        CHECK_EQ(int(rdo & 0x3FF), 100);           // maximum current 1 A as well: no capability mismatch
        CHECK_EQ(int((rdo >> 25) & 1), 1);   // USB communications capable, as every Request
        push_frame(0xE0, ctl_msg(3, 1), {});     // Accept
        push_frame(0xE0, ctl_msg(6, 2), {});     // PS_RDY
        ms_pass(src, 40);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        CHECK_EQ(int(fusb302::sink_status().pos), 1);
        CHECK_EQ(fusb302::self_powered(), true);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));    // the pinned Rd never moved
        // a re-announce (the source's own restart) is answered again, inside the response window
        g_txfifo.clear();
        src.reannounce(g_ms + 5);
        passes = 0;
        while (passes < 30 && !pdo_request_on_the_wire()) { ms_pass(src, 1); ++passes; }
        CHECK_EQ(pdo_request_on_the_wire(), true);
        CHECK_EQ(passes <= 5 + 5, true);
        push_frame(0xE0, ctl_msg(3, 3), {});
        push_frame(0xE0, ctl_msg(6, 4), {});
        ms_pass(src, 40);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        // the contract is never given up: well past the 30 s linger of an unheld one, Ready, Auto-CRC on, Rd on its pin
        for (int i = 0; i < 70; i++) { g_ms += 500; fusb302::poll(); fusb302::service(); }
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        CHECK_EQ(auto_crc(), true);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
        CHECK_EQ(hard_reset_written(), false);   // nothing in this path ever sends a Hard Reset
        CHECK_EQ(hard_resets_since_boot(), 0u);
        CHECK_EQ(fusb302::pd_traffic(), true);   // and the evidence has the caps
        self_hold_end();
    }
}

// The brick's caps retries are GoodCRC'd from the attach on, so it never reaches its give-up: the contrast with the old PD-silent
// idle is the source's own count of unacked announcements.
void test_self_hold_source_never_reaches_its_give_up() {
    self_hold_boot(0);
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    RetrySource src(2, g_ms + 27);
    ms_pass(src, 400);
    CHECK_EQ(src.unacked, 0u);
    CHECK_EQ(src.gave_up, false);
    CHECK_EQ(src.waiting, true);
    self_hold_end();
}

// A source that does not answer our Request (no Accept): the sink times out and gives up, without a Hard Reset, and the next
// announcement is asked again.
void test_self_hold_unanswered_request_never_sends_a_hard_reset() {
    self_hold_boot(0);
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    g_log.clear();
    RetrySource src(4, g_ms + 27);
    ms_pass(src, 40);
    CHECK_EQ(pdo_request_on_the_wire(), true);
    ms_pass(src, 2000);                              // no Accept, no PS_RDY: the sink's own timer runs out (kAcceptMs)
    CHECK_EQ(hard_reset_written(), false);
    CHECK_EQ(hard_resets_since_boot(), 0u);
    CHECK_EQ(int(fusb302::sink_status().result), int(pd::SinkResult::Timeout));
    CHECK_EQ(fusb302::self_powered(), true);
    g_txfifo.clear();
    src.reannounce(g_ms + 5);
    unsigned passes = 0;
    while (passes < 30 && !pdo_request_on_the_wire()) { ms_pass(src, 1); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);       // a re-announce after the failure is asked again
    CHECK_EQ(hard_reset_written(), false);
    self_hold_end();
}

// A source that sends no caps at all leaves the K2 PD-silent on the wire: Auto-CRC on, nothing transmitted.
void test_self_hold_source_without_caps_leaves_the_k2_silent() {
    self_hold_boot(1);
    g_txfifo.clear();
    g_log.clear();
    for (int i = 0; i < 200; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(g_txfifo.empty(), true);
    CHECK_EQ(hard_reset_written(), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(int(g_reg[0x02] & 3), 1);
    self_hold_end();
}

// HID-powered (plain boot) is unchanged: passive scan, Auto-CRC off, caps unanswered, and a Request that goes unanswered still
// ends in the Hard Reset it always did (nothing there lives on the source's VBUS).
void test_plain_boot_is_unchanged_by_self_hold() {
    passive_attach();
    CHECK_EQ(fusb302::self_powered(), false);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(auto_crc(), false);
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 40; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(pdo_request_on_the_wire(), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// The PD-silent legacy unit of a self-powered run overrides the hold: no GoodCRC, no Request, then back to PD.
void test_self_hold_yields_to_a_legacy_unit() {
    self_hold_boot(0);
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(auto_crc(), true);
    fusb302::unit_hold(true);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(auto_crc(), false);
    g_txfifo.clear();
    send_caps_5v_9v(1);
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(pdo_request_on_the_wire(), false);
    fusb302::unit_hold(false);
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(auto_crc(), true);
    self_hold_end();
}

// START finds the K2 already in its self-hold contract (no run-start Rd yet): the PD unit's hold is a Soft_Reset from that live
// contract, the source re-announces and the K2 asks PDO 1 again; the pinned Rd never moves and nothing sends a Hard Reset.
void test_self_hold_contract_then_unit_hold_soft_resets_from_the_live_contract() {
    const unsigned pin = self_hold_boot(0);
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    RetrySource src(4, g_ms + 27);
    ms_pass(src, 40);
    CHECK_EQ(pdo_request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    ms_pass(src, 40);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    g_txfifo.clear();
    fusb302::unit_hold(false);
    ms_pass(src, 10);
    CHECK_EQ(soft_reset_on_the_wire(), true);
    CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
    g_txfifo.clear();
    push_frame(0xE0, ctl_msg(3, 3), {});     // Accept for the Soft_Reset
    send_caps_5v3a();
    unsigned passes = 0;
    while (passes < 10 && !request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(request_on_the_wire(), true);
    CHECK_EQ(passes <= 5, true);
    push_frame(0xE0, ctl_msg(3, 4), {});
    push_frame(0xE0, ctl_msg(6, 5), {});
    ms_pass(src, 40);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(hard_reset_written(), false);
    CHECK_EQ(hard_resets_since_boot(), 0u);
    self_hold_end();
}

// A key-mode boot whose page arms a cable identity puts the Ra on (PC13 high, Rd on CC2 alone) before the source's first
// attach completes, and the 5 V contract still follows as soon as caps arrive: the boot notes show PC13 in the CC routing
// before any caps, the Ra and the pin never move, no Hard Reset.
void test_boot_ra_before_the_attach_then_the_5v_contract() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
    CHECK_EQ(fusb302::ra_set(true), true);               // the page's arm at boot: nothing attached yet
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);                            // PC13 high: the Ra on CC1
    // (The boot-note ring that K2B1 "n=" shows records the PC13 routing, bit 2 of a kind-1 note, but it is a 24-slot static that
    // the earlier cases of this file have filled, so the note itself is asserted in test_bootinfo.)
    CHECK_EQ(int(g_reg[0x02] & 3), 2);                  // Rd on CC2 alone: the pin the key chose
    settle_ms(200);
    CHECK_EQ(g_pin[0], true);                            // the passive idle never drops it
    CHECK_EQ(auto_crc(), false);
    g_reg[0x40] = 0x20;                                  // the brick's Rp shows up
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_hr_base = fusb302::sink_status().hard_resets;
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(auto_crc(), true);
    g_txfifo.clear();
    RetrySource src(4, g_ms + 27);
    unsigned passes = 0;
    while (passes < 120 && !pdo_request_on_the_wire()) { ms_pass(src, 1); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);
    CHECK_EQ(passes <= 27 + 5, true);
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    ms_pass(src, 40);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    CHECK_EQ(hard_reset_written(), false);
    CHECK_EQ(hard_resets_since_boot(), 0u);
    self_hold_end();
    CHECK_EQ(fusb302::ra_active(), false);
}

// S7: a cable read started while Auto-CRC is on (the armed spoof keeps it on) used to run with CONTROL1 0x05, so the chip
// never listened for the cable's reply on SOP' / SOP''. The scan itself now writes the listening value (0x67) before every
// request and puts the live value back afterwards.
void test_cable_read_listens_on_sop_prime_and_sop_pp_with_auto_crc_on() {
    passive_attach();
    spoof_hook_on();
    fusb302::rd_for_run(true);   // an Rd of ours: the armed spoof's Auto-CRC needs one
    settle_ms(2000);
    CHECK_EQ(auto_crc(), true);
    CHECK_EQ(int(g_reg[0x07]), 0x01);                        // write_sw1 keeps SOP' on (0x01) without flushing RX
    g_cable.cc = 1;
    g_log.clear();
    CHECK_EQ(fusb302::read_emarker(true, pd::EmarkerMode::Vconn), true);
    const int first_tx = find_from("W 06=01");
    CHECK_EQ(first_tx > 0, true);
    int last_ctl1 = -1;
    for (int i = 0; i < first_tx; i++) if (g_log[i].rfind("W 07=", 0) == 0) last_ctl1 = i;
    CHECK_EQ(last_ctl1 >= 0, true);
    CHECK_EQ(g_log[last_ctl1] == "W 07=67", true);
    CHECK_EQ(int(g_reg[0x07]), 0x05);                        // restored via ctl1(): Auto-CRC on, SOP' only for the armed spoof
    clean_up_rd_tests();
    g_reg[0x40] = 0;
    for (unsigned i = 0; i < 40; ++i) { g_ms += 20; fusb302::poll(); }
}

// S7: the same hook that serves the spoof's SOP' now also gets SOP'' (passive CONTROL1 listens on both), with the kind
// as its first argument; SOP never reaches it.
static std::uint8_t g_hook_sop[8];
static std::uint16_t g_hook_hdr[8];
static int g_hook_n = 0;
void test_sop_pp_frames_reach_the_hook_with_their_sop() {
    passive_attach();
    g_hook_n = 0;
    fusb302::set_sop_prime_hook(+[](std::uint8_t sop, std::uint16_t h, std::span<const std::uint8_t>) {
        if (g_hook_n < 8) { g_hook_sop[g_hook_n] = sop; g_hook_hdr[g_hook_n] = h; g_hook_n++; }
    });
    fusb302::rd_for_run(true);   // the hook answers only with Auto-CRC on, which needs an Rd of ours
    settle_ms(100);
    const std::uint16_t di = 0x118F;
    fusb302::feed(2, di, {});
    CHECK_EQ(g_hook_n, 1);
    CHECK_EQ(int(g_hook_sop[0]), 2);
    fusb302::feed(1, di, {});
    CHECK_EQ(g_hook_n, 2);
    CHECK_EQ(int(g_hook_sop[1]), 1);
    fusb302::feed(0, di, {});
    CHECK_EQ(g_hook_n, 2);                                   // SOP is the source's own traffic
    // Off the wire: the FIFO token 0xA0 is SOP''.
    push_frame(0xA0, 0x118F, {0xFF008001});   // the header counts one object: the frame carries it, else its CRC cannot hold
    fusb302::service();
    CHECK_EQ(g_hook_n, 3);
    CHECK_EQ(int(g_hook_sop[2]), 2);
    CHECK_EQ(int(g_hook_hdr[2]), 0x118F);
    CHECK_EQ(usb_has("[PD] SOP'' "), true);
    fusb302::set_sop_prime_hook(nullptr);
    push_frame(0xA0, 0x118F, {0xFF008001});
    fusb302::service();
    CHECK_EQ(g_hook_n, 3);                                   // no hook, no call
    fusb302::rd_for_run(false);
    g_reg[0x40] = 0;
    for (unsigned i = 0; i < 40; ++i) { g_ms += 20; fusb302::poll(); }   // ends with a detach
}

// ---- A passive K2 never answers by itself (k2/passive-after-hr) ----
// Hardware 2026-11-07 (Baseus 140W -> K2 bottom port, K2 top plug -> a Kowsi tester as the sink; plain boot, nothing pressed): the
// Kowsi starting its test made the charger send two Hard Resets, and the K2 answered the re-announced caps with a Request for
// PDO 1, Rd on CC2 and Auto-CRC on, then held the contract: the Kowsi's own PD test never got a line. A received Hard Reset
// marked the sink to "resume", whether or not it ever had a contract. A passive K2 presents no Rd, turns no Auto-CRC on and
// transmits nothing unless an operation asked for it.
// True while no write in g_log[from..] presents Rd (SWITCHES0 PDWN1/2), turns Auto-CRC on or transmits (a FIFO load, TX_START).
bool passive_stayed_silent(std::size_t from) {
    bool ok = true;
    for (std::size_t i = from; i < g_log.size(); i++) {
        const std::string& s = g_log[i];
        const unsigned v = s.size() >= 7 && s[4] == '=' ? unsigned(std::stoul(s.substr(5), nullptr, 16)) : 0u;
        const bool bad = (s.rfind("W 02=", 0) == 0 && (v & 3u) != 0) || (s.rfind("W 03=", 0) == 0 && (v & 4u) != 0) ||
                         (s.rfind("W 06=", 0) == 0 && (v & 1u) != 0) || s.rfind("FIFO", 0) == 0;
        if (bad) { std::fprintf(stderr, "passive K2 broke silence: %s\n", s.c_str()); ok = false; }
    }
    return ok && sw0_rd() == 0u && !auto_crc();
}
// The charger's side of that evening: two Hard Resets 1 ms apart, VBUS down and back (~1.1 s), the caps twice, a few ms apart.
void hard_reset_x2_then_caps_x2() {
    g_ia_script = {0x01};
    g_ms += 1; fusb302::service();
    g_ia_script = {0x01};
    g_ms += 1; fusb302::service();
    for (int i = 0; i < 55; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v_9v(0);
    send_caps_5v_9v(0);
    for (int i = 0; i < 60; i++) { g_ms += 1; fusb302::service(); }
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
}
// The invariant, after whatever got the K2 passive again: Hard Reset, caps, and not a sound from the K2.
void expect_silent_through_a_hard_reset() {
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    const std::size_t from = g_log.size();
    hard_reset_x2_then_caps_x2();
    CHECK_EQ(passive_stayed_silent(from), true);
    CHECK_EQ(pdo_request_on_the_wire(), false);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
}

void test_passive_idle_stays_silent_through_a_source_hard_reset() {
    passive_attach();
    settle_ms(2000);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_finished_run_stays_silent_through_a_source_hard_reset() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);              // the run's end releases to 5 V: a Request the charger answers
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 3), {});
    push_frame(0xE0, ctl_msg(6, 4), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    settle_ms(36000);                        // the 5 V contract nobody holds lingers out
    check_rd_gone(false);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_released_trigger_stays_silent_through_a_source_hard_reset() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);
    trigger_9v();
    release_to_5v();
    settle_ms(36000);
    check_rd_gone(false);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_finished_reread_stays_silent_through_a_source_hard_reset() {
    reread_attach_forced_to_ready();
    fusb302::reread_abort();
    settle_ms(6000);
    check_rd_gone(false);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
// A K2 that never made a contract and saw a source's Hard Reset while an Identify ran on its own: nothing to resume either.
void test_aborted_reread_before_any_contract_stays_silent_through_a_source_hard_reset() {
    passive_attach();
    CHECK_EQ(fusb302::reread_start(1), true);
    fusb302::reread_abort();
    settle_ms(6000);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
// The other side of the rule: a trigger the user holds is a contract the K2 owns, so a Hard Reset under it is still answered.
void test_held_trigger_still_resumes_after_a_source_hard_reset() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);
    trigger_9v();
    settle_ms(2000);
    g_ia_script = {0x01};
    g_ms += 1; fusb302::service();
    for (int i = 0; i < 55; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v_9v(0);
    int passes = 0;
    while (passes < 10 && !pdo_request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// ... and once the user lets go (pd release) before the caps are back, the pending resume goes with the hold.
void test_release_after_a_source_hard_reset_cancels_the_resume() {
    start_attach_to_ready();
    fusb302::rd_for_run(false);
    trigger_9v();
    settle_ms(2000);
    g_ia_script = {0x01};
    g_ms += 1; fusb302::service();
    fusb302::sink_release();
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    settle_ms(36000);
    check_rd_gone(false);
    expect_silent_through_a_hard_reset();
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// ---- A K2 inline between a source and another sink sends no SOP message (k2/inline-silent) ----
// Hardware 2026-11-07 (recordings op15/rec1 Xiaomi 20K, op15/rec2-svooc OnePlus SUPERVOOC; the K2 inline, a OnePlus 15 on the
// top plug): the phone, a sink behind the K2, sent Discover Identity and then Soft_Reset to the source, and the K2 answered both
// (a 4-object Vendor_Defined 5.8 ms after the identity request, an Accept 5.9 ms after the Soft_Reset) although the link was
// already latched inline: the Sink's replies to a partner's VDMs and Soft_Reset had no inline gate. The source took the extra
// SOP traffic as a protocol error and sent Hard Resets. What the K2 can see: the phone's Request (power-role bit clear) and,
// later, the Link's inline latch. A passive K2 (Auto-CRC off, no Rd) must stay on RX only.
constexpr std::uint16_t kRev3 = 2u << 6;                          // PD 3.0 in the header's spec-revision field
constexpr std::uint16_t kFromSource = 1u << 8;                    // Port Power Role = source
constexpr std::uint32_t kDiscoverIdentityReq = 0xFF008001u;       // structured VDM, command 1, REQ
std::uint16_t hdr(unsigned type, unsigned num_do, bool from_source, unsigned id = 0) {
    return std::uint16_t(type | (num_do << 12) | kRev3 | (from_source ? kFromSource : 0u) | (id << 9));
}
// A source that Source_Capabilities, a far sink that Requests: the K2 sees both on the wire and sends nothing.
void far_sink_negotiates() {
    push_frame(0xE0, hdr(1, 1, true), {0x0801912Cu});            // Source_Capabilities: fixed 5 V 3 A
    push_frame(0xC0, hdr(1, 0, false), {});                      // the phone's GoodCRC for them
    push_frame(0xE0, hdr(2, 1, false), {0x1001912Cu});           // the phone's Request, PDO 1
    push_frame(0xC0, hdr(1, 0, true), {});                       // the source's GoodCRC for it
    push_frame(0xE0, hdr(3, 0, true, 1), {});                    // Accept
    push_frame(0xE0, hdr(6, 0, true, 2), {});                    // PS_RDY
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
}
int fifo_loads(std::size_t from) {   // TX FIFO loads since g_log[from]: every K2 transmission starts with one
    int n = 0;
    for (std::size_t i = from; i < g_log.size(); i++) n += g_log[i].rfind("FIFO", 0) == 0;
    return n;
}
void service_ms(int n) { for (int i = 0; i < n; i++) { g_ms += 1; fusb302::service(); } }
// Header of the SOP message in the last FIFO load (0 = nothing loaded).
unsigned sop_tx_header() {
    for (std::size_t i = 0; i + 6 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13)
            return g_txfifo[i + 5] | (unsigned(g_txfifo[i + 6]) << 8);
    return 0;
}

// rec1 2188543..2188561: the phone's Discover Identity, then its Soft_Reset. Before the fix: a Vendor_Defined and an Accept.
void test_a_far_sinks_identity_request_and_soft_reset_get_no_sop_from_the_passive_k2() {
    passive_attach();
    settle_ms(100);
    far_sink_negotiates();
    CHECK_EQ(fusb302::inline_mode(), false);                    // the Link has not latched yet: the wire alone has to tell
    const std::size_t from = g_log.size();
    push_frame(0xE0, hdr(0x0F, 1, false), {kDiscoverIdentityReq});   // the phone asks the source for its identity
    service_ms(10);
    push_frame(0xE0, hdr(0x0D, 0, false, 1), {});                    // the phone's Soft_Reset
    service_ms(10);
    push_frame(0xE0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});    // the source's own identity request, to the phone
    service_ms(10);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(passive_stayed_silent(from), true);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// Same traffic with the Link's inline latch set and no Request on the wire (the K2 plugged in after the contract).
void test_the_inline_latch_alone_silences_the_identity_and_soft_reset_replies() {
    passive_attach();
    settle_ms(100);
    fusb302::set_inline(true);
    const std::size_t from = g_log.size();
    push_frame(0xE0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});
    service_ms(10);
    push_frame(0xE0, hdr(0x0D, 0, true, 1), {});
    service_ms(10);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(passive_stayed_silent(from), true);
    fusb302::set_inline(false);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// The K2 as the only sink keeps answering its charger: identity (4 objects) and Soft_Reset (Accept).
void test_the_k2_as_the_only_sink_still_answers_identity_and_soft_reset() {
    start_attach_to_ready();
    g_txfifo.clear();
    push_frame(0xE0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});
    service_ms(10);
    CHECK_EQ(sop_tx_header() & 0x1F, 0x0Fu);
    CHECK_EQ((sop_tx_header() >> 12) & 7, 4u);                  // the identity ACK: header, ID header, cert stat, product
    g_txfifo.clear();
    push_frame(0xE0, hdr(0x0D, 0, true, 3), {});
    service_ms(10);
    CHECK_EQ(sop_tx_header() & 0x1F, 3u);                       // Accept
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// A far sink belongs to one attach: the next charger plugged straight into the K2 is answered again.
void test_a_new_attach_forgets_the_far_sink() {
    passive_attach();
    settle_ms(100);
    far_sink_negotiates();
    g_reg[0x40] = 0x00;                                          // the source leaves
    settle_ms(2000);
    start_attach_to_ready();
    g_txfifo.clear();
    push_frame(0xE0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});
    service_ms(10);
    CHECK_EQ(sop_tx_header() & 0x1F, 0x0Fu);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// ---- A passive K2 never transmits on a live link, pre-inline window included ----
// Cold boot, laptop - K2 - dock (the K2's HID cable on the dock's hub): in the ~1 s between "attach CC1" and the
// inline decision sole_sink() is true (no inline latch, no far sink's Request on the wire yet), so the sink policy
// armed its answers - PR_Swap -> Reject, Soft_Reset -> Accept, Get_Sink_Cap -> Sink_Capabilities - and transmit()
// sent them, forcing a Soft_Reset on the laptop - dock link. Passive mode must refuse every TX at the choke point:
// zero TX FIFO loads / TX_STARTs, Auto-CRC off in SWITCHES1 throughout, until an active feature demands the wire.
void test_passive_cold_boot_never_transmits_on_a_live_link() {
    passive_attach();                                            // cold-boot attach on CC1
    fusb302::sink_vbus(5000);                                    // VBUS present (the dock's port)
    settle_ms(100);
    CHECK_EQ(fusb302::inline_mode(), false);                     // the pre-inline window: sole_sink() is true
    CHECK_EQ(auto_crc(), false);                                 // Auto-CRC off before the traffic
    const std::size_t from = g_log.size();
    push_frame(0xE0, hdr(10, 0, false), {});                     // PR_Swap from the dock (snk/ufp asks to swap)
    service_ms(10);
    CHECK_EQ(auto_crc(), false);
    push_frame(0xC0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});   // SOP' Discover Identity REQ (laptop to the cable)
    service_ms(10);
    push_frame(0xE0, hdr(13, 0, false, 1), {});                  // Soft_Reset from the laptop (snk/dfp)
    service_ms(10);
    push_frame(0xE0, hdr(8, 0, true), {});                       // Get_Sink_Cap from the source
    service_ms(10);
    settle_ms(200);
    CHECK_EQ(fifo_loads(from), 0);                               // zero TX records
    CHECK_EQ(find_from("W 06=01", from) == -1, true);            // no TX_START either
    CHECK_EQ(passive_stayed_silent(from), true);                 // no Rd, no Auto-CRC write, no FIFO, no TX_START
    CHECK_EQ(auto_crc(), false);                                 // SWITCHES1 still has Auto-CRC off
    CHECK_EQ(usb_has("TX refused (passive)"), true);             // the refusal is logged, not silent
    // Positive control: an active feature (the run start's Rd) demands the wire, TX is allowed again.
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_txfifo.clear();
    const std::size_t from2 = g_log.size();
    send_caps_5v3a();
    int passes = 0;
    while (passes < 10 && !pdo_request_on_the_wire()) { g_ms += 1; fusb302::service(); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);                   // the run start's Request for PDO 1 went out
    CHECK_EQ(fifo_loads(from2) > 0, true);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// A planned re-attach's comeback boot (k2/core/rd_intent.hpp): Rd on CC2 from the first write, PC13 (Ra) high from the same moment,
// and nothing on the boot path writes a Rd-less SWITCHES0 (hardware, a comeback trace: init used to write 0x00 and the pin again
// 1.3 ms later, a detach the charger can see). The chip's power-on default (Rd on both, 0x03) is the chip's, not a write, and
// the boot path never SW_RESes a pinned boot, so no write of ours ever carries it either.
void test_comeback_boot_never_writes_a_rd_less_switches0_and_has_the_ra_first() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::self_power_early_ra();
    CHECK_EQ(g_pin[0], true);                                // the Ra is on before init
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    const std::size_t from = g_log.size();                   // (the pin's own first drive, low, is the line-up of the CC switches)
    fusb302::init();
    fusb302::set_proactive_discover(false);
    settle_ms(200);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(find_from("PC13=0", from), -1);                 // never low on the way
    for (std::size_t i = from; i < g_log.size(); i++)
        if (g_log[i].rfind("W 02=", 0) == 0) CHECK_EQ(int(std::stoul(g_log[i].substr(5), nullptr, 16) & 3u), 2);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    CHECK_EQ(fusb302::self_powered(), true);
    // The page's spoof takes the early Ra over; ra_set(false) with the Ra only early (nothing else asked for it) just drops it.
    CHECK_EQ(fusb302::ra_set(true), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(fusb302::ra_set(false), true);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(int(g_reg[0x02] & 3), 2);                       // the Rd stays until the verdict says otherwise
    self_hold_end();
}

// The comeback is released (no source caps in time): Ra and the pin go, Rd goes with them, nothing resumes.
void test_comeback_release_gives_the_pin_and_the_early_ra_back() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::self_power_early_ra();
    fusb302::init();
    settle_ms(50);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(fusb302::ra_set(false), true);                  // the early Ra alone can be dropped
    CHECK_EQ(g_pin[0], false);
    fusb302::self_power_early_ra();                          // (a second early Ra is harmless)
    fusb302::self_power_drop();
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(fusb302::self_powered(), false);
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    power_cycle_forget_pin();
}

// The planned Rd glitch (lab op 8 and the charger test's planned reboot): the Rd goes for the gap with the Ra kept, comes back to
// the pin, and the sink starts fresh.
void test_rd_glitch_drops_the_rd_keeps_the_ra_and_restores_the_pin() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::init();
    fusb302::set_proactive_discover(false);
    CHECK_EQ(fusb302::ra_set(true), true);
    settle_ms(50);
    g_log.clear();
    fusb302::rd_glitch_begin();
    CHECK_EQ(int(g_reg[0x02] & 3), 0);
    CHECK_EQ(g_pin[0], true);                                // the Ra stays through the gap
    fusb302::rd_glitch_end();
    CHECK_EQ(int(g_reg[0x02] & 3), 2);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(find_from("PC13=0"), -1);
    fusb302::ra_set(false);
    self_hold_end();
}

// ---- the Rd seek: a passive pick on the wrong line (hardware 2026-11-09, an Anker 2-way splitter behind a 140 W charger) ----
// The passive scan (no Rd anywhere) reads CC2 high and CC1 low and attaches on CC2. The splitter shows its Rp only once it sees an
// Rd, and only on CC1. A re-read (or a run start, or a PD trigger) puts the K2's Rd on the active line, CC2, which reads 0 V, so
// the attach ended in a 500 ms "no Rp" detach and the other line was never tried. The Rd now moves, one line at a time.
void seek_world() {
    power_cycle_forget_pin();                                // the earlier tests may leave a boot-mode pin behind
    fusb302::set_force_line(0);                              // ... or a forced debug line
    reread_style_boot();                                   // reset_world + init, passive (Rd off), nothing attached
    g_rd_model = true;
    g_lvl_nord[1] = 1600;                                    // CC2 floats high with nothing behind it (a coupled net)
    g_lvl_rd[1] = 0;                                         // ... and reads nothing once our Rd is on it
    g_lvl_nord[0] = 0;                                       // CC1 is dead to a passive scan
    g_lvl_rd[0] = 1600;                                      // ... and carries the Rp only over our Rd
    g_reg[0x40] = 0x23;                                      // COMP armed, BC_LVL 3 while a line is above the threshold
}
// Since the Rd probe (2026-12-08) a passive pick needs an Rp under our Rd: CC2 shows one to the probe, then goes quiet, so the
// run's Rd on CC2 finds nothing (the seek's case); CC1 still carries the Rp only over our Rd.
void seek_attach_cc2() {
    const int rd2 = g_lvl_rd[1];
    g_lvl_rd[1] = 1600;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }
    g_lvl_rd[1] = rd2;
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(sw0_rd(), 0u);                                  // the scan was passive: no Rd left on any line
}
// Every SWITCHES0 write from `from` on keeps at most one Rd line (two is the Debug Accessory signature).
bool never_rd_on_both_lines(std::size_t from, std::size_t to = std::size_t(-1)) {
    for (std::size_t i = from; i < g_log.size() && i < to; i++)
        if (g_log[i].rfind("W 02=", 0) == 0 && (std::stoul(g_log[i].substr(5), nullptr, 16) & 3u) == 3u) return false;
    return true;
}
int seek_moves_logged() {
    int n = 0;
    for (const auto& s : g_usb) if (s.find("Rd seek:") != std::string::npos) ++n;
    return n;
}

// ---- a floating CC line (hardware 2026-12-08, nothing plugged in): CC2 sits at ~1.7 V with no Rd and reads 0 under our Rd ----
// The Rd-less scan saw COMP + BC_LVL 3 on it and attached CC2; nothing released the dark attach, so active_cc stayed 2 for good.
void floating_world(int nord_cc2, int rd_cc2) {
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reread_style_boot();
    fusb302::set_idle_wake(false);
    g_rd_model = true;
    g_lvl_nord[0] = 6;   g_lvl_rd[0] = 0;
    g_lvl_nord[1] = nord_cc2; g_lvl_rd[1] = rd_cc2;
    g_reg[0x40] = 0x23;
}
void floating_run(unsigned ms) {
    for (unsigned t = 0; t < ms; t += 20) { g_ms += 20; fusb302::sink_vbus(0); fusb302::sink_cc(6, 1700); fusb302::poll(); fusb302::service(); }
}
void floating_end() {
    g_rd_model = false;
    g_reg[0x40] = 0x00;
    g_lvl_nord[0] = g_lvl_nord[1] = g_lvl_rd[0] = g_lvl_rd[1] = 0;
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::sink_cc(0, 0); fusb302::poll(); fusb302::service(); }
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_floating_cc_line_is_not_attached_and_says_so() {
    floating_world(1700, 0);
    g_log.clear();
    floating_run(5000);
    CHECK_EQ(int(fusb302::active_cc()), 0);
    CHECK_EQ(usb_has("Active CC detected"), false);
    CHECK_EQ(usb_has("Floating CC"), true);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    CHECK_EQ(sw0_rd(), 0u);                                  // the probe's Rd comes off again: idle stays Rd-less
    floating_end();
}
// With nothing attached the scan is taken in steps: no call holds the main loop for more than the Rd probe (it took 19 ms of
// one pass: two 5 ms settles, the 3 ms MDAC settle and the 5 ms probe on the floating CC2), and no call leaves the probe's Rd on.
void test_an_unattached_scan_never_blocks_a_pass_and_leaves_no_rd_between_steps() {
    floating_world(1700, 0);
    unsigned worst = 0, rd_left = 0, scans = 0;
    auto timed = [&](void (*call)()) {
        const std::uint32_t t0 = g_ms;
        call();
        worst = std::max(worst, unsigned(g_ms - t0));
        rd_left += sw0_rd() != 0;
    };
    g_usb.clear();
    for (unsigned t = 0; t < 3000; t++) {
        ++g_ms;
        g_log.clear();
        timed([] { fusb302::scan_continue(); });
        if (t % 20 == 0) timed([] { fusb302::sink_vbus(0); fusb302::sink_cc(6, 1700); fusb302::poll(); });
        for (const auto& e : g_log) scans += e == "W 04=05";   // MEASURE back to 210 mV: a scan's first write
    }
    CHECK_EQ(worst <= 8, true);
    CHECK_EQ(rd_left, 0u);
    CHECK_EQ(scans >= 5, true);                        // the 500 ms period still runs
    CHECK_EQ(int(fusb302::active_cc()), 0);
    CHECK_EQ(usb_has("Floating CC"), true);
    floating_end();
}

// Another owner of the switches between two steps drops the scan in flight: it starts over and still reads both lines right.
void test_a_switch_write_between_scan_steps_starts_the_scan_over() {
    floating_world(1650, 0);
    for (unsigned t = 0; t < 700; t++) { ++g_ms; fusb302::scan_continue(); if (t % 20 == 0) { fusb302::sink_vbus(0); fusb302::poll(); } }
    CHECK_EQ(int(fusb302::active_cc()), 0);
    g_lvl_nord[1] = g_lvl_rd[1] = 1650;                // an Rp on CC2 as a scan is due
    g_ms += 500;
    fusb302::poll();                                   // the scan's first step: MEAS on CC1
    CHECK_EQ(int(fusb302::active_cc()), 0);
    CHECK_EQ(fusb302::rp_on_line(), true);             // writes SWITCHES0 and MEASURE under it
    g_log.clear();
    pass_ms(20);
    CHECK_EQ(g_log.empty(), true);                     // the scan in flight is dropped, not continued on foreign switches
    fusb302::poll();                                   // the next poll starts it over
    pass_ms(40);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    floating_end();
}

// A toggling dual-role source (Thunderbolt dock, 2026-12-22): a scan catches its Rp with no Rd and its Rd phase under our probe,
// the next scan finds nothing at all. That is not a floating line: a floating net reads the same on every scan.
void test_toggling_port_is_not_logged_as_a_floating_line() {
    floating_world(1700, 0);
    g_lvl_nord[0] = 1700; g_lvl_rd[0] = 0; g_lvl_nord[1] = 6;
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear();
    for (unsigned k = 0; k < 12; k++) {
        g_lvl_nord[0] = k & 1 ? 6 : 1700;   // one scan period each
        for (unsigned t = 0; t < 500; t += 20) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    }
    CHECK_EQ(usb_has("Floating CC"), false);
    CHECK_EQ(int(fusb302::active_cc()), 0);
    floating_end();
}
// The classifier's verdict names it, once: it flaps to "no source" while a probed line is blanked, which is not a new port.
void test_dual_role_verdict_is_logged_once_per_port() {
    reset_world();
    fusb302::init();
    auto said = [] { int n = 0; for (const auto& f : g_usb_fmt) n += f.find("Dual-role port") != std::string::npos; return n; };
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear();
    g_ms += 20000;
    for (int k = 0; k < 6; k++) {
        fusb302::set_wait_kind(raguard::WaitKind::DualRolePort); g_ms += 500;
        fusb302::set_wait_kind(raguard::WaitKind::NoSource); g_ms += 500;
    }
    CHECK_EQ(said(), 1);
    g_ms += 20000;   // gone for a while: the next one is named again
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
    CHECK_EQ(said(), 2);
    fusb302::set_wait_kind(raguard::WaitKind::Unknown);
}
// A live link (VBUS up) is never probed: the passive pick stands as before and no Rd of ours touches the line.
void test_floating_world_with_vbus_up_is_never_probed() {
    floating_world(1700, 0);
    g_log.clear();
    for (unsigned t = 0; t < 2000; t += 20) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(6, 1700); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(usb_has("Floating CC"), false);
    bool pdwn = false;
    for (const auto& e : g_log) if (e.rfind("W 02=", 0) == 0 && (std::stoul(e.substr(5), nullptr, 16) & 3u) != 0) pdwn = true;
    CHECK_EQ(pdwn, false);
    floating_end();
}
// The boot scan, before the first VBUS feed: the power monitor's own reading says the link is live, so no probe either.
void test_floating_world_boot_scan_asks_the_monitor_for_vbus() {
    floating_world(1700, 0);
    fusb302::set_vbus_source([]() -> std::int32_t { return 5000; });
    fusb302::sink_vbus(-1);                                  // no feed yet
    g_log.clear();
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::poll(); }
    bool pdwn = false;
    for (const auto& e : g_log) if (e.rfind("W 02=", 0) == 0 && (std::stoul(e.substr(5), nullptr, 16) & 3u) != 0) pdwn = true;
    CHECK_EQ(pdwn, false);
    CHECK_EQ(usb_has("Floating CC"), false);
    fusb302::set_vbus_source(nullptr);
    floating_end();
}
// A source whose Rp already has a sink's Rd behind it (inline, VBUS not up yet) still reads above 210 mV under our Rd too.
void test_rp_with_a_load_still_attaches_through_the_rd_probe() {
    floating_world(1650, 1100);
    floating_run(2000);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(usb_has("Floating CC"), false);
    floating_end();
}

// The splitter's world since the Rd probe (2026-12-08): the floating CC2 fails the probe, so the passive scan picks nothing; the
// run's Rd (both lines while none is known) then finds the splitter's Rp on CC1 at once, with no seek.
void test_seek_world_floating_cc2_is_not_picked_and_the_run_rd_finds_cc1() {
    seek_world();
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), false);
    CHECK_EQ(usb_has("Floating CC"), true);
    CHECK_EQ(sw0_rd(), 0u);
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 50 && !usb_has("Active CC detected: CC1"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    CHECK_EQ(seek_moves_logged(), 0);
    settle_ms(2000);
    CHECK_EQ(usb_has("Detach"), false);
    fusb302::rd_for_run(false);
    settle_ms(100);
    clean_up_rd_tests();
}

// Nothing answers on either line: nothing is picked, before or under the run's Rd, so there is nothing to detach.
void test_seek_world_with_no_rp_attaches_nothing() {
    seek_world();
    g_lvl_rd[0] = 0;
    CHECK_EQ(fusb302::rd_for_run(true), true);
    settle_ms(2000);
    CHECK_EQ(usb_has("Active CC detected"), false);
    CHECK_EQ(usb_has("Detach"), false);
    fusb302::rd_for_run(false);
    settle_ms(100);
    clean_up_rd_tests();
}

void test_seek_moves_the_rd_to_the_line_that_answers_and_keeps_the_attach() {
    seek_world();
    seek_attach_cc2();
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);               // the re-read's Rd goes on CC2
    CHECK_EQ(sw0_rd(), 2u);
    const std::uint32_t t0 = g_ms;
    std::uint32_t moved_at = 0;
    for (int i = 0; i < 100 && !usb_has("Active CC detected: CC1"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    moved_at = g_ms - t0;
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);
    CHECK_EQ(moved_at >= 200u, true);                     // not before the dwell ...
    CHECK_EQ(moved_at < 400u, true);                         // ... and far inside the old 500 ms give-up
    CHECK_EQ(sw0_rd(), 1u);                                  // the single Rd followed
    CHECK_EQ(never_rd_on_both_lines(0), true);
    CHECK_EQ(seek_moves_logged(), 1);
    settle_ms(3000);                                         // the Rp is there now: no detach, no second move, no Rd pair
    CHECK_EQ(usb_has("Detach"), false);
    CHECK_EQ(seek_moves_logged(), 1);
    CHECK_EQ(sw0_rd(), 1u);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    clean_up_rd_tests();
}

// The chip's own signature: the move is a new attach for the sink side (session, PD reset) but never a detach for the source.
void test_seek_move_is_an_attach_not_a_detach() {
    seek_world();
    seek_attach_cc2();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_log.clear();
    settle_ms(400);
    CHECK_EQ(find_from("W 0C=02") >= 0, true);               // the new attach resets the PD logic (an ordinary attach does) ...
    CHECK_EQ(find_from("W 0C=01"), -1);                      // ... but the chip is never soft-reset by a move (SW_RES)
    CHECK_EQ(usb_has("Detach"), false);
    clean_up_rd_tests();
}

// Nothing answers on either line: three moves, then the ordinary no-Rp detach; about a second in all, never an Rd pair.
void test_seek_is_bounded_and_ends_in_the_ordinary_detach() {
    seek_world();
    g_lvl_rd[0] = 0;                                         // no line ever shows an Rp
    seek_attach_cc2();
    g_log.clear();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    const std::uint32_t t0 = g_ms;
    std::size_t before_detach = 0;                           // the log up to the poll that detached (a detach's own rescan is the START's)
    for (int i = 0; i < 200 && !usb_has("Detach"); i++) {
        before_detach = g_log.size();
        g_ms += 20; fusb302::poll(); fusb302::service();
    }
    const std::uint32_t gave_up = g_ms - t0;
    CHECK_EQ(usb_has("Detach"), true);
    CHECK_EQ(seek_moves_logged(), 3);
    CHECK_EQ(gave_up >= 1000u, true);                        // a real sink's debounce plus the source's VBUS-on
    CHECK_EQ(gave_up <= 1300u, true);
    CHECK_EQ(never_rd_on_both_lines(0, before_detach), true);
    fusb302::rd_for_run(false);
    settle_ms(100);
    clean_up_rd_tests();
}

// The seek only starts from a passive pick: a line the scan took while our Rd was on it was verified by its Rp already.
void test_seek_ignores_an_attach_that_was_picked_with_rd_on() {
    seek_world();
    g_lvl_rd[1] = 1600;                                      // an ordinary source: its Rp shows over our Rd on CC2
    CHECK_EQ(fusb302::rd_for_run(true), true);               // Rd on from the start (both lines while none is known)
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_lvl_rd[0] = g_lvl_rd[1] = 0;                           // the source drops its Rp (a real detach)
    const std::uint32_t t0 = g_ms;
    for (int i = 0; i < 100 && !usb_has("Detach"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Detach"), true);
    CHECK_EQ(g_ms - t0 < 700u, true);                        // the plain 500 ms rule, not stretched by a seek
    CHECK_EQ(seek_moves_logged(), 0);
    fusb302::rd_for_run(false);
    settle_ms(100);
    clean_up_rd_tests();
}

// Never inline (a real sink's Rd must stay alone on the line), never in the Ra mode (CC2 Rd by design), never on a forced line.
void test_seek_never_runs_inline_in_the_ra_mode_or_on_a_forced_line() {
    {   // inline
        seek_world();
        seek_attach_cc2();
        CHECK_EQ(fusb302::rd_for_run(true), true);
        fusb302::set_inline(true);                           // a sink arrived: our Rd comes off, active features refuse
        g_log.clear();
        settle_ms(2000);
        CHECK_EQ(seek_moves_logged(), 0);
        CHECK_EQ(sw0_rd(), 0u);
        CHECK_EQ(usb_has("Active CC detected: CC1"), false);
        fusb302::set_inline(false);
        fusb302::rd_for_run(false);
        settle_ms(100);
        clean_up_rd_tests();
    }
    {   // the Ra mode: Rd on CC2 alone, the Ra on CC1
        seek_world();
        CHECK_EQ(fusb302::ra_set(true), true);
        CHECK_EQ(fusb302::rd_for_run(true), true);
        g_lvl_rd[1] = 1600;                                  // the source answers on CC2 so the attach happens
        for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
        CHECK_EQ(usb_has("Active CC detected: CC2"), true);
        g_lvl_rd[1] = 0;                                     // then it goes quiet
        g_log.clear();
        settle_ms(440);                                      // inside the 500 ms no-Rp rule: a seek (200 ms dwell) would have moved by now
        CHECK_EQ(seek_moves_logged(), 0);
        for (const auto& e : g_log)
            if (e.rfind("W 02=", 0) == 0) CHECK_EQ(int(std::stoul(e.substr(5), nullptr, 16) & 3u), 2);   // PDWN2 alone, always
        fusb302::rd_for_run(false);
        settle_ms(100);
        clean_up_rd_tests();
    }
    {   // a forced line (pd-reread --line 2)
        seek_world();
        fusb302::set_force_line(2);
        seek_attach_cc2();
        CHECK_EQ(fusb302::rd_for_run(true), true);
        g_log.clear();
        settle_ms(800);
        CHECK_EQ(seek_moves_logged(), 0);
        CHECK_EQ(usb_has("Active CC detected: CC1"), false);
        fusb302::rd_for_run(false);
        settle_ms(100);
        clean_up_rd_tests();
    }
}

// A key mode's pinned Rd (self-powered boot) is the charger's own supply: it only ever moves through self_power_move.
void test_seek_never_moves_a_pinned_rd() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_rd_model = true;
    g_lvl_rd[1] = 1600;                                      // the charger answers the pinned Rd on CC2
    g_lvl_nord[1] = 1600;
    g_reg[0x40] = 0x23;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    g_lvl_rd[1] = g_lvl_nord[1] = 0;                         // quiet: the ordinary 500 ms rule applies, no seek
    g_lvl_rd[0] = 1600;
    g_log.clear();
    settle_ms(800);
    CHECK_EQ(seek_moves_logged(), 0);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    self_hold_end();
    power_cycle_forget_pin();
}

// ---- the direct-plug line fallback (pd::LineFallback, 2026-11-11, a 100 W charger straight into the K2's top port) ----
// Both CC lines read the source's Rp (3.3 V open, a 1.64 V divider under our Rd) and the charger wakes only for an Rd on ONE of
// them. The scan picks a line; with no VBUS the single Rd moves to the other one on the 1.5 s / 1.5 s / 5 s / 5 s schedule.
// The model feeds the UI's ADC levels (sink_cc) and VBUS (sink_vbus) every 20 ms like the main loop does.
struct DirectPlug {
    bool direct = true;          // both lines carry an Rp; false = a cable: only `rp_line` does
    unsigned rp_line = 1;        // the line with the Rp on a one-line cable
    unsigned wake_line = 2;      // the charger raises VBUS when our Rd has been on this line for wake_ms (0 = never)
    unsigned wake_ms = 200;
    bool up = false;
    std::uint32_t on_since = 0;
    unsigned on_line = 0;
};
void dp_world(const DirectPlug& d) {
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reread_style_boot();
    g_rd_model = true;
    for (int i = 0; i < 2; i++) {
        const bool rp = d.direct || unsigned(i + 1) == d.rp_line;
        g_lvl_nord[i] = rp ? 3300 : 0;
        g_lvl_rd[i] = rp ? 1640 : 0;
    }
    g_reg[0x40] = 0x23;
}
void dp_step(DirectPlug& d, unsigned ms) {
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20;
        const unsigned rd = sw0_rd();
        const unsigned line = rd == 1 ? 1u : rd == 2 ? 2u : 0u;
        if (line != d.on_line) { d.on_line = line; d.on_since = g_ms; }
        if (!d.up && d.wake_line != 0 && line == d.wake_line && g_ms - d.on_since >= d.wake_ms) d.up = true;
        const bool direct_or = d.direct;
        fusb302::sink_cc((rd & 1) ? 1640 : (direct_or || d.rp_line == 1) ? 3300 : 0,
                         (rd & 2) ? 1640 : (direct_or || d.rp_line == 2) ? 3300 : 0);
        fusb302::sink_vbus(d.up ? 5000 : 0);
        fusb302::poll();
        fusb302::service();
    }
}
int dp_moves_logged() {
    int n = 0;
    for (const auto& s : g_usb) if (s.find("on a direct plug") != std::string::npos) ++n;
    return n;
}
void dp_attach(DirectPlug& d) {
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) dp_step(d, 20);
    CHECK_EQ(usb_has("Active CC detected"), true);
    dp_step(d, 100);
}
void dp_end() {
    fusb302::rd_for_run(false);
    settle_ms(100);
    clean_up_rd_tests();
}

void test_direct_plug_dark_first_line_moves_the_rd_at_the_first_dwell() {
    DirectPlug d;
    dp_world(d);
    dp_attach(d);
    const unsigned first = sw0_rd();
    CHECK_EQ(first == 1u || first == 2u, true);               // one Rd, on the line the scan picked
    d.wake_line = first == 1u ? 2u : 1u;                      // the charger answers the OTHER line
    g_log.clear();
    const std::uint32_t t0 = g_ms;
    for (int i = 0; i < 200 && dp_moves_logged() == 0; i++) dp_step(d, 20);
    CHECK_EQ(dp_moves_logged(), 1);
    CHECK_EQ(g_ms - t0 >= 1300u, true);                       // not before the dwell (the attach's own 100 ms already ran) ...
    CHECK_EQ(g_ms - t0 <= 1700u, true);                       // ... and about 1.5 s after the Rd landed
    CHECK_EQ(sw0_rd(), first == 1u ? 2u : 1u);                // the single Rd followed
    CHECK_EQ(never_rd_on_both_lines(0), true);
    char want[96];
    std::snprintf(want, sizeof want, "[PD] Rd CC%u -> CC%u: no VBUS after ", first, first == 1u ? 2u : 1u);
    CHECK_EQ(usb_has(want), true);
    CHECK_EQ(usb_has("on a direct plug (try 1)"), true);
    const auto trial = fusb302::line_trial();
    CHECK_EQ(int(trial.line), int(sw0_rd()));
    CHECK_EQ(int(trial.moves), 1);
    CHECK_EQ(trial.live, true);
    dp_step(d, 3000);                                         // VBUS came up on the second line: it stays, no second move
    CHECK_EQ(dp_moves_logged(), 1);
    CHECK_EQ(int(fusb302::line_trial().moves), 1);
    CHECK_EQ(fusb302::line_trial().live, false);
    CHECK_EQ(usb_has("Detach"), false);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    dp_end();
}

// `fc trigger` on a dark charger (fctrig's PD exit): detach, 300 ms, the PD-silent attach. The charger answers the other line: VBUS is
// up inside the exit's wake time, and the K2 never answers or asks PD on the way.
void test_a_silent_attach_on_a_dark_line_finds_the_other_one_in_time() {
    DirectPlug d;
    dp_world(d);
    fusb302::unit_detach();
    dp_step(d, 300);
    CHECK_EQ(sw0_rd(), 0u);
    fusb302::unit_attach(true);
    fusb302::try_other_line_once();
    const std::uint32_t t0 = g_ms;
    for (int i = 0; i < 25 && sw0_rd() == 0; i++) dp_step(d, 20);
    const unsigned first = sw0_rd();
    CHECK_EQ(first == 1u || first == 2u, true);
    d.wake_line = first == 1u ? 2u : 1u;
    while (g_ms - t0 < fc::kExitWakeMs && !d.up) dp_step(d, 20);
    CHECK_EQ(d.up, true);
    CHECK_EQ(sw0_rd(), first == 1u ? 2u : 1u);
    CHECK_EQ(fusb302::legacy_only_active(), true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(never_rd_on_both_lines(0), true);
    fusb302::legacy_only(false);
    dp_end();
}

void test_direct_plug_slow_waker_is_found_in_the_longer_pass() {
    DirectPlug d;
    dp_world(d);
    dp_attach(d);
    const unsigned first = sw0_rd();
    d.wake_line = first == 1u ? 2u : 1u;
    d.wake_ms = 4000;                                         // 1.5 s on that line is too short, 5 s is enough
    g_log.clear();
    dp_step(d, 20000);
    CHECK_EQ(dp_moves_logged(), 3);
    CHECK_EQ(d.up, true);
    CHECK_EQ(sw0_rd(), d.wake_line);
    CHECK_EQ(usb_has("(try 3)"), true);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    dp_end();
}

void test_direct_plug_that_never_wakes_stays_on_the_last_line_after_the_schedule() {
    DirectPlug d;
    d.wake_line = 0;
    dp_world(d);
    dp_attach(d);
    g_log.clear();
    dp_step(d, 30000);
    CHECK_EQ(dp_moves_logged(), 3);                           // 1.5 s, 1.5 s, 5 s, then the last 5 s and it stays
    CHECK_EQ(never_rd_on_both_lines(0), true);
    CHECK_EQ(fusb302::line_trial().live, false);
    dp_end();
}

void test_a_one_line_cable_keeps_the_old_behaviour_and_never_moves_for_the_fallback() {
    DirectPlug d;
    d.direct = false; d.rp_line = 1; d.wake_line = 0;
    dp_world(d);
    dp_attach(d);
    g_log.clear();
    dp_step(d, 15000);
    CHECK_EQ(dp_moves_logged(), 0);
    CHECK_EQ(int(fusb302::line_trial().moves), 0);
    CHECK_EQ(fusb302::line_trial().live, false);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    dp_end();
}

void test_vbus_up_on_the_first_line_never_moves() {
    DirectPlug d;
    dp_world(d);
    dp_attach(d);
    d.wake_line = sw0_rd();                                   // the first line wakes within 200 ms
    g_log.clear();
    dp_step(d, 12000);
    CHECK_EQ(dp_moves_logged(), 0);
    dp_end();
}

// ---- pattern vbus-cut-rp-stays (NOVOO 100W C2 straight into the top plug, a phone on its USB-A port, hardware 2026-12-16) ----
// The port shares a converter with the A port. With the A port loaded it gives plain 5 V (no PD) under our Rd, and ~8.1 s later
// cuts VBUS itself while its Rp stays (VBUS 0, then a steady 2.34 V). Our VBUS-low detach re-attached, and on the dark line the
// direct-plug fallback moved the Rd at 1.5 s: the charger saw its sink leave, went dark, came back with 5 V once a single Rd had
// sat 1.82 s, and cut again 8.1 s later, cutting the A port each time (period ~14.4 s). With the Rd held on its line the charger
// stayed in the 2.34 V state and the A port charged steadily (`pd-reread --line 1`, 7880 s).
struct SharedPort {
    enum Ph { Dumb, Retry, Dark } ph = Dumb;
    unsigned line = 0;              // the line the charger attached to
    std::uint32_t since = 0;        // phase start
    std::uint32_t rd_since = 0;     // our Rd steady on `line` since
    std::uint32_t gone_since = 0;   // our Rd off `line` since (0 = on it)
    int cuts = 0;                   // Dumb -> Retry: the charger cut VBUS (the A port with it)
    int restarts = 0;               // Retry -> Dark: the charger saw our Rd leave its line
};
void sp_step(SharedPort& s, unsigned ms) {
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20;
        const unsigned rd = sw0_rd();
        if (s.line == 0 && (rd == 1u || rd == 2u)) { s.line = rd; s.rd_since = g_ms; s.gone_since = 0; }
        const bool on = s.line != 0 && (rd & s.line) != 0;
        if (on) s.gone_since = 0;
        else if (s.line != 0 && s.gone_since == 0) s.gone_since = g_ms;
        const bool left = s.line != 0 && s.gone_since != 0 && g_ms - s.gone_since >= 200;
        int vbus = 0;
        if (s.ph == SharedPort::Dumb) {
            vbus = 5000;
            if (left) s.line = 0;
            else if (on && g_ms - s.rd_since >= 8100) { s.ph = SharedPort::Retry; s.since = g_ms; ++s.cuts; }
        } else if (s.ph == SharedPort::Retry) {
            vbus = g_ms - s.since < 1000 ? 0 : 2340;
            if (left) { s.ph = SharedPort::Dark; s.since = g_ms; s.line = 0; ++s.restarts; vbus = 0; }
        } else {
            if (left) s.line = 0;
            else if (on && g_ms - s.rd_since >= 1820) { s.ph = SharedPort::Dumb; s.since = g_ms; s.rd_since = g_ms; vbus = 5000; }
        }
        fusb302::sink_cc((rd & 1) ? 1640 : 3300, (rd & 2) ? 1640 : 3300);   // a direct plug: the Rp on both lines
        fusb302::sink_vbus(vbus);
        fusb302::poll();
        fusb302::service();
    }
}

static void sp_hold_check(bool idle_wake) {
    DirectPlug d;
    d.wake_line = 0;
    dp_world(d);
    fusb302::set_idle_wake(idle_wake);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    SharedPort s;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) sp_step(s, 20);
    CHECK_EQ(usb_has("Active CC detected"), true);
    g_log.clear();
    sp_step(s, 60000);
    CHECK_EQ(s.cuts, 1);                                      // the charger's own first cut, and no cycle after it
    CHECK_EQ(s.restarts, 0);                                  // our Rd never left the charger's line
    CHECK_EQ(dp_moves_logged(), 0);                           // no line trial on the re-attach after the cut
    CHECK_EQ(usb_has("Detach: VBUS low"), true);              // the detach rule itself is unchanged
    CHECK_EQ(usb_has("VBUS went off with the Rp still on"), true);
    CHECK_EQ(int(fusb302::line_trial().cut), int(s.line));   // the held line, for the UI and `pd status`
    CHECK_EQ(fusb302::line_trial().live, false);
    CHECK_EQ(usb_has("dark attach"), false);                 // the idle wake never takes a held line (kDarkAttachMs is 3 s)
    fusb302::rd_for_run(false);                               // the Rd goes off with the line still attached: nothing is held
    for (int i = 0; i < 300 && fusb302::own_rd(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::active_cc()), int(s.line));
    CHECK_EQ(fusb302::own_rd(), false);
    CHECK_EQ(int(fusb302::line_trial().cut), 0);
    fusb302::set_idle_wake(false);
    dp_end();
    CHECK_EQ(int(fusb302::line_trial().cut), 0);
}
void test_a_vbus_cut_with_the_rp_kept_holds_the_rd_on_its_line() { sp_hold_check(false); }
// The Wake sleeping port setting on: its dark-attach release must not take the held line either.
void test_a_vbus_cut_hold_survives_the_idle_wake_setting() { sp_hold_check(true); }

// The proof is the cut line only: a no-Rp detach (the charger left) re-attaches with the whole line schedule.
void test_the_cut_hold_needs_the_rp_kept_and_no_pd() {
    DirectPlug d;
    d.wake_line = 0;
    dp_world(d);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::sink_cc(3300, 3300); fusb302::sink_vbus(5000); fusb302::poll(); fusb302::service(); }
    for (int i = 0; i < 50; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::poll(); fusb302::service(); }
    g_reg[0x40] = 0x00;                                       // the Rp goes with VBUS: an unplug, not a cut
    for (int i = 0; i < 80 && !usb_has("Detach"); i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("Detach"), true);
    g_reg[0x40] = 0x23;
    g_log.clear(); g_usb.clear();
    DirectPlug dark = d;
    dp_step(dark, 6000);                                      // back on a dark line: the schedule runs as before
    CHECK_EQ(usb_has("VBUS went off with the Rp still on"), false);
    CHECK_EQ(dp_moves_logged() >= 1, true);
    dp_end();
}

void test_a_forced_or_pinned_line_is_never_moved_by_the_fallback() {
    {   // pd-reread --line 2
        DirectPlug d;
        d.wake_line = 0;
        dp_world(d);
        fusb302::set_force_line(2);
        dp_attach(d);
        g_log.clear();
        dp_step(d, 15000);
        CHECK_EQ(dp_moves_logged(), 0);
        CHECK_EQ(usb_has("Active CC detected: CC1"), false);
        dp_end();
    }
    {   // the Ra mode: Rd on CC2 alone by design
        DirectPlug d;
        d.wake_line = 0;
        dp_world(d);
        CHECK_EQ(fusb302::ra_set(true), true);
        dp_attach(d);
        g_log.clear();
        dp_step(d, 15000);
        CHECK_EQ(dp_moves_logged(), 0);
        dp_end();
    }
    {   // a key mode's pin (PLUS: Rd on CC2): only self_power_move ever moves it
        reset_world();
        g_mark = 0;
        fusb302::self_power_early(bootmode::Mode::PlusRdCc2, false);
        fusb302::init();
        fusb302::set_proactive_discover(false);
        g_rd_model = true;
        g_lvl_nord[0] = g_lvl_nord[1] = 3300;
        g_lvl_rd[0] = g_lvl_rd[1] = 1640;
        g_reg[0x40] = 0x23;
        DirectPlug d;
        d.wake_line = 0;
        for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) dp_step(d, 20);
        CHECK_EQ(usb_has("Active CC detected"), true);
        g_log.clear();
        dp_step(d, 15000);
        CHECK_EQ(dp_moves_logged(), 0);
        CHECK_EQ(int(fusb302::pin_rd()), 2);
        CHECK_EQ(never_rd_on_both_lines(0), true);
        self_hold_end();
        power_cycle_forget_pin();
    }
}

// ---- A sink behind the K2 is the end of the K2's own Rd and Requests (hardware 2026-11-09, build b00178c) ----
// Hub - K2 - phone: the K2 booted with Rd on CC2 from the first write (a stale record), Requested PDO 1 at 272 ms, and went on
// Requesting on every re-announce (12 times over 3 s) until the phone's own Request collided with one. The inline latch alone was
// too slow and too narrow: the pinned boot's Rd, the self-hold Request, the VDM replies and the Rescan's CC open each looked at
// the latch only. One rule now: a sink downstream (the latch, or another sink's Request in this attach) means no Rd of ours, no
// Request of ours, no reply for the device behind us, and nothing that opens the lines.
void pixel_requests() {
    push_frame(0xE0, hdr(2, 1, false, 0), {0x1001912Cu});          // the phone's own Request (power-role bit clear), PDO 1
    push_frame(0xC0, hdr(1, 0, true, 0), {});                      // the source's GoodCRC for it
    service_ms(5);
}

void test_a_far_sinks_request_takes_the_pinned_rd_off_and_ends_the_k2s_requests() {
    const unsigned pin = self_hold_boot(0);                         // PLUS: Rd on CC2, self-hold on
    CHECK_EQ(pin, 2u);
    service_ms(3);
    g_txfifo.clear();
    send_caps_5v_9v(0);
    int passes = 0;
    while (passes < 10 && !pdo_request_on_the_wire()) { service_ms(1); ++passes; }
    CHECK_EQ(pdo_request_on_the_wire(), true);                      // before any evidence the first Request goes out: unavoidable
    CHECK_EQ(sw0_rd(), pin);
    CHECK_EQ(fusb302::sink_downstream(), false);
    pixel_requests();                                               // the evidence: another sink asks the source
    settle_ms(60);
    CHECK_EQ(fusb302::sink_downstream(), true);
    CHECK_EQ(sw0_rd(), 0u);                                         // our Rd comes off: the phone's Rd alone is on the line
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));   // the Request is the phone's now, not ours
    const std::size_t from = g_log.size();
    g_txfifo.clear();
    for (unsigned id = 1; id <= 4; ++id) {                          // the source re-announces its caps (12 Requests of ours in the capture)
        send_caps_5v_9v(id);
        service_ms(40);
    }
    CHECK_EQ(pdo_request_on_the_wire(), false);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(usb_has("[PD] Sink downstream"), true);                // the decision is in the log
    self_hold_end();
}

// Same with the inline latch alone (the Link got there first): the pinned boot's Rd is already off, and nothing is answered.
void test_a_far_sink_downstream_keeps_the_k2_off_the_line_for_vdms_and_resets() {
    self_hold_boot(0);
    service_ms(3);
    g_txfifo.clear();
    send_caps_5v_9v(0);
    service_ms(10);
    pixel_requests();
    settle_ms(60);
    const std::size_t from = g_log.size();
    g_txfifo.clear();
    push_frame(0xE0, hdr(0x0F, 1, false), {kDiscoverIdentityReq});   // the phone asks the source for its identity
    service_ms(10);
    push_frame(0xE0, hdr(0x0D, 0, false, 1), {});                    // the phone's Soft_Reset
    service_ms(10);
    push_frame(0xE0, hdr(0x0F, 1, true), {kDiscoverIdentityReq});    // the source's identity request, to the phone
    service_ms(10);
    push_frame(0xE0, hdr(8, 0, true), {});                           // Get_Sink_Cap from the source
    service_ms(10);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(sw0_rd(), 0u);
    self_hold_end();
}

// The Link holds the inline latch across a VBUS gap (kInlineHoldMs), so the driver must not drop it at a detach either: a detach
// that wrote the pin's Rd back and cleared the latch is what made the capture flap (Rd, Request, VBUS back with load, inline, Rd off,
// VBUS collapses, again). While the latch holds, the pinned Rd stays off through the detach and the scans after it.
void test_inline_survives_a_detach_and_the_pinned_rd_stays_off_until_the_link_clears_it() {
    const unsigned pin = self_hold_boot(0);
    CHECK_EQ(pin, 2u);
    service_ms(3);
    send_caps_5v_9v(0);                                             // the hub's caps: the K2 is attached
    service_ms(10);
    fusb302::set_inline(true);                                      // the Link: a load, a foreign Request
    CHECK_EQ(sw0_rd(), 0u);
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(100, 1500); fusb302::poll(); }   // the hub is on CC2
    g_log.clear();
    g_reg[0x40] = 0x00;                                             // the source side collapses (the hub browned out)
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::sink_cc(100, 3300); fusb302::poll(); }
    CHECK_EQ(usb_has("[FUSB302] Detach:"), true);                   // the detach was processed ...
    CHECK_EQ(fusb302::inline_mode(), true);                         // ... and the latch is the Link's to clear
    CHECK_EQ(sw0_rd(), 0u);
    for (const std::string& s : g_log)                              // no write in the gap ever put the pin's Rd back
        if (s.rfind("W 02=", 0) == 0) CHECK_EQ(int(std::stoul(s.substr(5), nullptr, 16) & 3u), 0);
    g_reg[0x40] = 0x20;                                             // the source is back
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    CHECK_EQ(sw0_rd(), 0u);                                         // the re-attach under the latch: still no Rd
    fusb302::set_inline(false);                                     // the Link's proof: the phone is gone
    CHECK_EQ(sw0_rd(), pin);                                        // the pinned boot's Rd is back
    self_hold_end();
}

// A Refresh (rescan) or a CC open on a K2 that a sink sits behind would drop the cable's CC for 150 ms: the phone's source sees a
// detach, and a K2 living on that VBUS dies. With another sink's Request on the wire it stays passive, latch or no latch.
void test_rescan_and_cc_open_are_passive_with_a_far_sink() {
    passive_attach();
    settle_ms(100);
    far_sink_negotiates();
    CHECK_EQ(fusb302::inline_mode(), false);
    CHECK_EQ(fusb302::sink_downstream(), true);
    g_log.clear();
    fusb302::rescan();
    CHECK_EQ(find_from("PC14=0"), -1);
    CHECK_EQ(find_from("PC15=0"), -1);
    CHECK_EQ(usb_has("Rescan (inline)"), true);
    CHECK_EQ(fusb302::cc_open(150), false);
    CHECK_EQ(find_from("PC14=0"), -1);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// A far sink belongs to one attach: after the detach the next charger straight into the K2 is a sole-sink case again (the pinned Rd
// follows), unless the Link's latch is still held.
void test_the_far_sink_belongs_to_one_attach_for_the_rd_policy() {
    const unsigned pin = self_hold_boot(0);
    service_ms(3);
    send_caps_5v_9v(0);
    service_ms(10);
    pixel_requests();
    settle_ms(60);
    CHECK_EQ(fusb302::sink_downstream(), true);
    g_reg[0x40] = 0x00;                                             // everything leaves
    for (int i = 0; i < 80; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::sink_cc(0, 0); fusb302::poll(); }
    CHECK_EQ(fusb302::sink_downstream(), false);                    // the latch was never set: nothing downstream any more
    CHECK_EQ(sw0_rd(), pin);                                        // the pinned boot's Rd is back for the next charger
    self_hold_end();
}

// Hardware 2026-12-30 (48 V K2, a ThinkPad on the bottom port that had been the K2's 5 V source, the K2 then plugged into an Anker A120M):
// the K2 kept its Rd and answered the charger's offers beside the laptop, 7 Hard Resets in 8.9 s. In each of the five rounds the laptop's
// GoodCRC to the offer (sink role, the offer's MessageID) was in the RX FIFO 0.6 ms before our Request left. The frames as recorded.
const std::vector<std::uint32_t> kA120mFull = {0x0A01912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u, 0xE006B945u, 0xC8DC3264u, 0xC9A42D41u};
const std::vector<std::uint32_t> kA120m45w = {0x0801912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u};
bool sent_nothing();
constexpr std::uint16_t kLaptopAck = 0x0041;                        // GoodCRC, id 0, PD 2.0, sink
bool auto_crc_on() { return (g_reg[0x03] & 0x04u) != 0; }
void source_hard_reset() { g_ia_script = {0x01}; service_ms(3); }
// The attach that the laptop fed: Rd on, a 5 V contract with it, then the charger's first offer and the laptop's GoodCRC.
void laptop_behind_a_k2_on_a_charger() {
    start_attach_to_ready();
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(sw0_rd() != 0 && auto_crc_on(), true);
    g_auto_txsent = false;                                           // nobody GoodCRCs a Request of ours there
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    push_frame(0xE0, 0x71A1, kA120mFull);
    push_frame(0xE0, kLaptopAck, {});
}

void test_a_far_sinks_goodcrc_to_the_offers_lets_the_line_go_before_our_request() {
    laptop_behind_a_k2_on_a_charger();
    service_ms(1);
    CHECK_EQ(fusb302::sink_downstream(), true);
    CHECK_EQ(fusb302::far_sink_seen(), false);                       // no Request yet: that tracker keeps its meaning
    CHECK_EQ(int(fusb302::trigger_refusal()) != int(pd::TriggerRefusal::None), true);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(auto_crc_on(), false);                                  // no linger: our GoodCRC met the charger's on each laptop message
    CHECK_EQ(usb_has("Sink downstream (inline=0 far sink=2)"), true);
    service_ms(12);
    source_hard_reset();                                             // the rest of the recording: nothing of ours in any of it
    for (int round = 0; round < 4; ++round) {
        push_frame(0xE0, 0x41A1, kA120m45w);
        push_frame(0xE0, kLaptopAck, {});
        service_ms(15);
        source_hard_reset();
        settle_ms(1000);
    }
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(auto_crc_on(), false);
    push_frame(0xE0, 0x41A1, kA120m45w);
    push_frame(0xE0, kLaptopAck, {});
    push_frame(0xE0, 0x1082, {0x43851545u});                         // the laptop's Request, 20 V
    push_frame(0xE0, 0x0121, {});
    push_frame(0xE0, 0x03A3, {});
    push_frame(0xE0, 0x0241, {});
    push_frame(0xE0, 0x05A6, {});
    service_ms(20);
    CHECK_EQ(fusb302::contract().valid, true);
    CHECK_EQ(fusb302::far_sink_seen(), true);
    CHECK_EQ(sent_nothing(), true);
    clean_up_rd_tests();
    CHECK_EQ(fusb302::sink_downstream(), false);                     // it belongs to the attach
}

// The same sign while a run's Rd waits in the attach sniff (the detached K2 of that day, after `pd attach` with the laptop on): the offer
// that ends the sniff is owed nothing once the laptop has answered it.
void test_a_far_sinks_goodcrc_ends_a_run_start_too() {
    reset_world();
    fusb302::init();
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    settle_ms(1100);                                                 // the sniff window is over: Auto-CRC on, the first offer comes now
    CHECK_EQ(auto_crc_on(), true);
    g_log.clear(); g_txfifo.clear();
    push_frame(0xE0, 0x61A1, {0x0801912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x00064145u, 0xC8DC325Au, 0xC9A4323Cu});
    push_frame(0xE0, kLaptopAck, {});
    service_ms(5);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(auto_crc_on(), false);
    push_frame(0xE0, 0x43A1, kA120m45w);                             // the next offer, before the laptop's GoodCRC: rd_start still stands
    service_ms(40);
    CHECK_EQ(sent_nothing(), true);
    clean_up_rd_tests();
}

// A lone K2 whose Request got no GoodCRC and whose source then sent a Hard Reset (Baseus 140W, a Thunderbolt 3 dock) keeps its Rd and asks
// again at the next offer: that pair of signs says nothing about a second sink.
void test_a_lone_k2_keeps_its_rd_after_an_unanswered_request_and_a_hard_reset() {
    start_attach_to_ready();
    const unsigned rd = sw0_rd();
    g_auto_txsent = false;
    for (int round = 0; round < 3; ++round) {
        g_txfifo.clear();
        push_frame(0xE0, 0x41A1, kA120m45w);
        service_ms(20);
        CHECK_EQ(pdo_request_on_the_wire(), true);
        source_hard_reset();
        CHECK_EQ(fusb302::sink_downstream(), false);
        CHECK_EQ(sw0_rd(), rd);
        settle_ms(200);
    }
    CHECK_EQ(usb_has("Sink downstream"), false);
    clean_up_rd_tests();
}

// What is no sign: a GoodCRC in the source's role, one with another MessageID, one that follows no offer, and a role-less one after a send
// of ours (the source's own, to that send).
void test_only_a_sinks_goodcrc_to_the_last_offer_counts() {
    start_attach_to_ready();
    g_auto_txsent = true;
    push_frame(0xE0, 0x41A1, kA120m45w);
    push_frame(0xE0, 0x0141, {});                                    // source role
    service_ms(20);
    CHECK_EQ(fusb302::sink_downstream(), false);
    push_frame(0xE0, 0x43A1, kA120m45w);                             // id 1
    push_frame(0xE0, 0x0441, {});                                    // id 2
    service_ms(20);
    CHECK_EQ(fusb302::sink_downstream(), false);
    push_frame(0xE0, 0x05A6, {});                                    // PS_RDY, id 2
    push_frame(0xE0, 0x0441, {});
    service_ms(20);
    CHECK_EQ(fusb302::sink_downstream(), false);
    g_txfifo.clear();
    push_frame(0xE0, 0x41A1, kA120m45w);
    service_ms(20);
    CHECK_EQ(pdo_request_on_the_wire(), true);
    push_frame(0xE0, kLaptopAck, {});
    service_ms(20);
    CHECK_EQ(fusb302::sink_downstream(), false);
    CHECK_EQ(sw0_rd() != 0, true);
    clean_up_rd_tests();
}

// A sink's Rd in the sink band on a CC line while the K2 pulls none down is NOT evidence of a device behind the K2 any more
// (user decision 2026-11-15; hardware 2026-11-15: a USB-A charger with nothing plugged in read ~1.75 V on CC2). Only a
// foreign Request, a PD message only a sink sends, or the link's load latch make the over-load facts say "far sink".
void test_a_sink_band_level_without_rd_of_our_own_is_no_evidence() {
    reset_world();
    g_mark = 0;
    passive_attach();                                  // a new attach: no earlier case's sink on record
    settle_ms(100);
    fusb302::set_inline(false);
    const int levels[][2] = {{3303, 3303}, {1676, 3303}, {3303, 1676}, {410, 3303}, {-1, -1}};
    for (const auto &l : levels) {
        fusb302::sink_cc(l[0], l[1]);
        fusb302::poll();
        const pd::OverLoadFacts f = fusb302::over_load_facts();
        CHECK_EQ(f.far_sink, false);
        CHECK_EQ(int(pd::over_load_allowed(f)), 0);
    }
    clean_up_rd_tests();
}

// ---- No SW_RES on a pinned or comeback boot: both Rd for 0.13 ms (roadmap 2026-11-09) ----
// init() wrote SW_RES unconditionally: on a pinned boot the CC switches are already closed and SWITCHES0 holds the
// pin (self_power_early wrote it before routing), so the soft reset restored the chip's power-on 0x03 - Rd on BOTH
// lines, the Debug Accessory signature - for the ~0.13 ms until the next SWITCHES0 write; a detach on a pinned boot
// did the same (RESET = SW_RES|PD_RESET). Walk the wire log as the chip holds it: every "W 02=" write sets SWITCHES0,
// every RESET write with SW_RES (bit 0) restores the power-on 0x03. After the first SWITCHES0 write (the power-on
// 0x03 before it is the unavoidable boot default, the CC switches still open) no value with both PDWN bits may be
// held - on the boot path, the attach and the detach alike.
bool sw0_held_rd_pair_after_first_write() {
    bool seen_write = false;
    unsigned sw0 = 0x03;                       // the chip's power-on default until the first SWITCHES0 write
    for (const std::string& s : g_log) {
        if (s.rfind("W 02=", 0) == 0) { sw0 = std::stoul(s.substr(5), nullptr, 16); seen_write = true; }
        else if (s.rfind("W 0C=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 1u) != 0) sw0 = 0x03;
        if (seen_write && (sw0 & 3u) == 3u) return true;
    }
    return false;
}

void test_pinned_boot_never_soft_resets_so_no_rd_pair_at_sw_res() {
    for (int how : {0, 1, 2}) {   // 0 PLUS key mode, 1 OK key mode, 2 the pin inherited across a warm reset (a comeback)
        const unsigned pin = self_hold_boot(how);   // reset_world + self_power_early + init + an attach, log kept
        CHECK_EQ(pin == 1u || pin == 2u, true);
        // (a) boot path and attach: no SW_RES anywhere on a pinned boot, SWITCHES0 never holds both PDWN bits
        CHECK_EQ(find_from("W 0C=01"), -1);         // no SW_RES write ...
        CHECK_EQ(find_from("W 0C=03"), -1);         // ... and no SW_RES|PD_RESET either
        CHECK_EQ(sw0_held_rd_pair_after_first_write(), false);
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));
        // (b) a detach on the pinned boot: the detach's chip reset is PD_RESET only, the pin never leaves
        const std::size_t from = g_log.size();
        g_reg[0x40] = 0x00;                         // the charger goes quiet: no Rp on the active line
        for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(5000); fusb302::poll(); fusb302::service(); }
        CHECK_EQ(usb_has("[FUSB302] Detach:"), true);
        CHECK_EQ(find_from("W 0C=01", from), -1);
        CHECK_EQ(find_from("W 0C=03", from), -1);
        CHECK_EQ(sw0_held_rd_pair_after_first_write(), false);   // the whole log: boot, attach and detach
        CHECK_EQ(int(g_reg[0x02] & 3), int(pin));   // the pinned Rd is what the chip holds after the detach
        self_hold_end();                            // ends with a detach and no pin (the statics leak between cases)
    }
}

// Plain boot follow-up: self_power_early() writes SWITCHES0 = 0x00 before closing PC14/PC15, and init()
// later issues SW_RES (which restores SWITCHES0 = 0x03). PC14/PC15 must be open while SW_RES runs so no
// PDWN bit ever reaches the CC lines on a passive boot (cold or warm).
bool rd_exposed_on_cc_lines() {
    bool pc14 = false, pc15 = false;
    unsigned sw0 = 0x03;   // chip power-on default until the first SWITCHES0 write
    for (const std::string& s : g_log) {
        if (s == "PC14=0") pc14 = false;
        else if (s == "PC14=1") pc14 = true;
        else if (s == "PC15=0") pc15 = false;
        else if (s == "PC15=1") pc15 = true;
        else if (s.rfind("W 02=", 0) == 0) sw0 = std::stoul(s.substr(5), nullptr, 16);
        else if (s.rfind("W 0C=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 1u) != 0) sw0 = 0x03;
        if ((pc14 && (sw0 & 1u) != 0) || (pc15 && (sw0 & 2u) != 0)) return true;
    }
    return false;
}

void test_plain_boot_opens_cc_switches_during_sw_res() {
    for (bool warm : {false, true}) {
        reset_world();
        g_mark = 0;
        fusb302::self_power_early(bootmode::Mode::Plain, warm);
        fusb302::init();
        CHECK_EQ(rd_exposed_on_cc_lines(), false);
        CHECK_EQ(int(g_reg[0x02] & 3), 0);
        CHECK_EQ(g_pin[1], true);   // PC14 closed again after SW_RES + SWITCHES0 = 0
        CHECK_EQ(g_pin[2], true);   // PC15 closed again after SW_RES + SWITCHES0 = 0
    }
}

// The over-load gate's far-PD-message half (k2/pps-overload review, finding 1): a far sink's control
// message on SOP (power-role bit clear - its Get_Source_Cap, its GoodCRC) is a PD message from it, so
// over_load_facts().far_pd_message must be true and pd::over_load_allowed() must refuse. The source's
// own control messages (bit 8 set) are not the sink's, and a new attach forgets the old sink's messages.
void test_a_far_sinks_control_message_is_a_far_pd_message_for_the_over_load_gate() {
    passive_attach();
    settle_ms(100);
    fusb302::sink_vbus(5000);
    fusb302::sink_cc(1676, 3303);              // a sink-band level: no evidence by itself
    fusb302::poll();
    CHECK_EQ(fusb302::over_load_facts().far_sink, false);
    fusb302::set_inline(true);                 // the link latched on a load: a sink draws behind the K2
    pd::OverLoadFacts f = fusb302::over_load_facts();
    CHECK_EQ(f.far_sink, true);
    CHECK_EQ(f.far_pd_message, false);         // nothing from the sink yet: a passive load
    CHECK_EQ(int(pd::over_load_allowed(f)), 1);
    push_frame(0xE0, hdr(7, 0, false), {});    // the far sink's Get_Source_Cap (control, power-role clear)
    service_ms(10);
    f = fusb302::over_load_facts();
    CHECK_EQ(f.far_sink, true);
    CHECK_EQ(f.far_pd_message, true);          // RED before the fix: control messages were recorded nowhere
    CHECK_EQ(int(pd::over_load_allowed(f)), 0);
    push_frame(0xE0, hdr(1, 0, false), {});    // its GoodCRC counts too
    service_ms(10);
    CHECK_EQ(fusb302::over_load_facts().far_pd_message, true);
    g_reg[0x40] = 0x00;                        // the source leaves: a detach
    settle_ms(2000);
    g_reg[0x40] = 0x20;                        // a charger is back: a new attach
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    fusb302::sink_vbus(5000);
    fusb302::sink_cc(1676, 3303);
    fusb302::poll();
    fusb302::set_inline(true);                 // the link latches again on a load
    push_frame(0xE0, hdr(1, 0, true), {});     // the source's GoodCRC (power-role bit set)
    push_frame(0xE0, hdr(3, 0, true, 1), {});  // the source's Accept
    service_ms(10);
    f = fusb302::over_load_facts();
    CHECK_EQ(f.far_sink, true);
    CHECK_EQ(f.far_pd_message, false);         // a new attach forgot the old sink's messages
    CHECK_EQ(int(pd::over_load_allowed(f)), 1);
    fusb302::set_inline(false);
    clean_up_rd_tests();
}

// A Hard Reset with a sink inline: the source is named only after a message of a source was heard on this attach (the same capture: a USB-A
// port, no PD message at all).
void test_inline_hard_reset_names_the_source_only_when_heard() {
    enum Heard { None, Sink, Source, NotInline };
    for (const Heard h : {None, Sink, Source, NotInline}) {
        passive_attach();
        settle_ms(100);
        fusb302::set_inline(h != NotInline, h != NotInline);
        if (h == Sink) push_frame(0xE0, hdr(7, 0, false), {});     // the device's Get_Source_Cap
        if (h == Source) push_frame(0xE0, hdr(3, 0, true), {});    // the source's Accept
        service_ms(10);
        g_log.clear();
        g_reg[0x3E] = 0x01;                                        // I_HARDRST
        g_ms += 1; fusb302::service();
        g_reg[0x3E] = 0x00;
        service_ms(20);
        CHECK_EQ(usb_has("Hard reset received from the source"), h == Source || h == NotInline);
        CHECK_EQ(usb_has("Hard reset received, no PD source heard on this attach"), h == None || h == Sink);
        if (h != NotInline)
            for (const auto& s : g_log) {
                CHECK_COND(s != "W 06=01");
                if (s.rfind("W 02=", 0) == 0) CHECK_EQ(std::stoul(s.substr(5), nullptr, 16) & 0x33ul, 0ul);
            }
        fusb302::set_inline(false);
        clean_up_rd_tests();
    }
}

// ---- The lab Rd pin (pd-reread --pin) and the far end's detach ----
// The pin is a lab option and does what it says; the gap is that nothing showed it was still set, and it
// outlived the far end. When the inline sink (the far end) detaches, the LAB pin clears with it, pin mark
// included, so the next attach is passive. A boot / comeback pin is not a lab pin: it keeps its Rd (it is
// what powers the K2) and must not fight the comeback marker.
void test_lab_pin_clears_when_the_far_end_detaches() {
    reset_world();
    g_mark = 0;
    fusb302::self_power_early(bootmode::Mode::Plain, false);   // HID-powered plain boot
    fusb302::init();
    CHECK_EQ(fusb302::debug_pin(1), true);                     // pd-reread --pin 1: the lab pin
    CHECK_EQ(int(fusb302::pin_rd()), 1);
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x01)));      // the pin mark, so a warm reset inherits it
    g_reg[0x40] = 0x20;                                        // STATUS0.COMP: Rp on the measured line
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    const int cc = int(fusb302::active_cc());
    CHECK_EQ(cc == 1 || cc == 2, true);
    auto sink_on_active = [&](int mv) { if (cc == 1) fusb302::sink_cc(mv, 100); else fusb302::sink_cc(100, mv); };
    fusb302::set_inline(true);                                 // the far end (a real sink) is attached
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::sink_vbus(5000); sink_on_active(1500); fusb302::poll(); }
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(5000); sink_on_active(3300); fusb302::poll(); }
    CHECK_EQ(usb_has("the sink left"), true);                  // DetachReason::Sink: the far end detached
    CHECK_EQ(int(fusb302::pin_rd()), 0);                       // the lab pin cleared with it
    CHECK_EQ(int(g_mark), 0);                                  // and its mark, so no warm reset re-inherits it
    CHECK_EQ(usb_has("lab pin cleared"), true);
    fusb302::set_inline(false);
    end_start_test();
    power_cycle_forget_pin();
}

void test_a_boot_pin_survives_the_far_end_detaching() {
    const unsigned pin = self_hold_boot(0);                    // PLUS boot: a boot pin on CC2, not a lab pin
    CHECK_EQ(pin, 2u);
    CHECK_EQ(int(fusb302::pin_rd()), 2);
    const int cc = int(fusb302::active_cc());
    auto sink_on_active = [&](int mv) { if (cc == 1) fusb302::sink_cc(mv, 100); else fusb302::sink_cc(100, mv); };
    fusb302::set_inline(true);
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::sink_vbus(5000); sink_on_active(1500); fusb302::poll(); }
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::sink_vbus(5000); sink_on_active(3300); fusb302::poll(); }
    CHECK_EQ(usb_has("the sink left"), true);
    CHECK_EQ(int(fusb302::pin_rd()), 2);                       // a boot / comeback pin keeps its Rd
    CHECK_EQ(int(g_mark), int(bootmode::pin_mark(0x02)));      // and its mark (the comeback marker is untouched)
    fusb302::set_inline(false);
    end_start_test();
    power_cycle_forget_pin();
}

// ---- inline TX refusals: an inline K2 never transmits, confirmed or not ----
// 2026-11-10 (ROADMAP "Sink Identify inline drops the phone"): a confirmed inline Identify spoke as a
// second sink on a wire whose partners already had a contract; both answered, GoodCRC/MessageIDs
// collided and one side Hard Reset the link, dropping the phone to 5 V. Every active path (Identify,
// Get_Source_Cap, the VCONN cable read over SOP', the VDM probe) must refuse inline even with
// confirm=true, and nothing may reach the TX FIFO. These cases go last: they end with a detach.

// A clean attach on CC1 with the inline latch set, and nothing logged yet.
void attach_inline() {
    fusb302::set_inline(false);
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;                                  // nothing on the line: detach whatever the last case left
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::set_inline(false);
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;                                  // a source's Rp on CC1
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::set_inline(true);
    g_log.clear(); g_usb.clear();
}

void end_inline_case() {
    g_reg[0x40] = 0x00;                                  // the line goes quiet: the 500 ms rule detaches
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::set_inline(false);
}

// No frame on the wire after 600 ms of polling: neither a TX-FIFO write nor TX_START.
void check_no_tx() {
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(find_from("FIFO"), -1);                     // no frame was ever queued
    CHECK_EQ(find_from("W 06=01"), -1);                  // ... and TX_START never went out
}

// The lab-only `pd reset --inline --confirm` (remote, pd::lab_reset_verdict): its one Hard Reset reaches the wire while inline;
// the plain tool stays refused inline. Hardware 2026-11-10 (CUKTECH -> K2 -> Pixel): the remote said ok, VBUS never moved -
// the driver dropped the lab reset at its own inline guard.
void test_inline_hard_reset_only_with_the_lab_flag() {
    attach_inline();
    CHECK_EQ(fusb302::sink_hard_reset(), false);         // the plain tool: refused inline, nothing on the wire
    for (int i = 0; i < 10; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(hard_reset_written(), false);
    CHECK_EQ(fusb302::sink_hard_reset(true), true);      // the lab override: exactly this one goes out
    for (int i = 0; i < 10 && !hard_reset_written(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(hard_reset_written(), true);
    end_inline_case();
}

// ---- an active Identify of a device ALONE on the K2 (ROADMAP "Sink Identify inline drops the phone",
// fix item (2), k2/identify-alone) ----
// alone = not inline, VBUS dark, no source caps this attach, and the link's waiting verdict (fed by the UI
// with set_wait_kind) is a dual-role port. Red first: with the dark VBUS the passive detach has taken the
// line (no CC), so identify_start refuses today.

// A phone alone on CC1: its Rp toggles, VBUS stays dark while the K2 is passive, so the VBUS-low detach
// (a high reading, then dark for > 1 s) takes the line; the link verdict for the toggling Rp is DualRolePort.
static void attach_phone_alone_detached() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;                                  // an Rp on CC1 (the phone's toggle, steady in this fake)
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::sink_vbus(5000); fusb302::poll();           // one reading above 3 V, so a low one counts as a detach
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }   // dark > 1 s: detach
    CHECK_EQ(fusb302::active_cc(), 0);
    fusb302::sink_vbus(0);                               // the monitor still reads dark after the detach
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
}

static void end_alone_case() {
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::set_wait_kind(raguard::WaitKind::Unknown);
}

void test_alone_phone_identify_starts_and_presents_rd_only() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear();
    CHECK_EQ(fusb302::identify_start(false), true);      // alone: accepts even with no CC on the line
    CHECK_EQ(usb_has("waiting for a Ready contract"), true);   // Row A: the first VDM waits for the contract
    CHECK_EQ(find_from("W 02=01") >= 0 || find_from("W 02=02") >= 0, true);   // our Rd on a line (no CC known) - never Rp: the K2 must not become the phone's power source
    CHECK_EQ(find_from("W 02=03"), -1);                  // never on both
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }   // the scan re-attaches on the Rp
    CHECK_EQ(fusb302::active_cc() != 0, true);
    for (int i = 0; i < 30; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(usb_has("TX type 15"), false);              // no contract yet: the sequencer holds (the full flow is in the wait test below)
    end_alone_case();
}

void test_alone_phone_identify_starts_while_still_attached() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::sink_vbus(0);
    for (int i = 0; i < 15; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }   // 300 ms: still attached
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear();
    CHECK_EQ(fusb302::identify_start(false), true);      // alone with the line still attached (a stale CC): presents Rd, then waits
    CHECK_EQ(usb_has("waiting for a Ready contract"), true);
    CHECK_EQ(usb_has("Request PDO 1"), false);
    CHECK_EQ(usb_has("TX type 15"), false);              // the first VDM still waits for Ready
    end_alone_case();
}

// Row B item 6 (red): a plain attach (VBUS up, not alone) logs the bare started - the format has no %s suffix.
void test_identify_started_log_format_when_not_alone() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::sink_vbus(5000); fusb302::poll();
    fusb302::set_wait_kind(raguard::WaitKind::ChargerWaiting);   // a steady Rp ends the last test's toggle
    g_log.clear(); g_usb.clear(); g_usb_fmt.clear();
    CHECK_EQ(fusb302::identify_start(true), true);       // attached with VBUS up: not alone
    CHECK_EQ(usb_fmt_has("[ID] Identify started\n"), true);
    CHECK_EQ(fusb302::identify_current(), true);
    CHECK_EQ(fusb302::identify_sink(), false);           // an attached source with no sign of a sink side: a charger
    end_alone_case();
}

// The Charger overview's auto wake now takes a dual-role bank and a waiting charger too (2026-11-23): on their dark, detached
// line reread_start must present Rd (the only thing that makes them source), never a bare Request.
void test_reread_presents_rd_on_a_dual_role_or_waiting_port() {
    for (const auto kind : {raguard::WaitKind::DualRolePort, raguard::WaitKind::ChargerWaiting}) {
        attach_phone_alone_detached();
        fusb302::set_wait_kind(kind);
        g_log.clear(); g_usb.clear();
        CHECK_EQ(fusb302::reread_start(pd::kRereadDefault), true);
        CHECK_EQ(usb_has("attach: no CC yet, Rd presented"), true);
        CHECK_EQ(usb_has("Request PDO 1"), false);
        fusb302::reread_abort();
        end_alone_case();
        settle_ms(4000);
        end_start_test();
    }
}

void test_charger_alone_identify_refused_as_today() {
    attach_phone_alone_detached();                       // a steady-Rp charger alone also detaches on dark VBUS
    fusb302::set_wait_kind(raguard::WaitKind::ChargerWaiting);   // the link's verdict for a steady Rp
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), false);     // no CC and not alone: refused, as today
    CHECK_EQ(usb_has("refused"), true);
    check_no_tx();
    end_alone_case();
}

// ---- Row A (handoff 2026-11-10d): an alone-Identify waits for a Ready contract of this attach ----
// The phone sources only after our Rd: the first VDM goes out only on a Ready contract of this attach, settled
// >= 200 ms (Pixel: Discover Identity 1 ms after Rd went RETRYFAIL). Bounded ~4 s timeout with a clear refusal.
// The line is handed back on EVERY exit, and the result stays current after the release until the port is
// really gone (the toggle stops -> NoSource for > ~2 s). Red first: today the sequencer starts at once.

void test_alone_identify_waits_for_ready_before_the_first_vdm() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    CHECK_EQ(find_from("W 02=01") >= 0 || find_from("W 02=02") >= 0, true);   // our Rd on one line, never an Rp
    CHECK_EQ(find_from("W 02=03"), -1);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);           // the scan re-attaches on the phone's Rp
    settle_ms(1500);                                      // no contract yet: no VDM (RED: today it transmits at once)
    CHECK_EQ(usb_has("TX type 15"), false);
    CHECK_EQ(usb_has("waiting"), true);
    // the phone's Source_Capabilities, the run-start Request for PDO 1, Accept, PS_RDY: Ready
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 1), {});   // Accept
    push_frame(0xE0, ctl_msg(6, 2), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::set_wait_kind(raguard::WaitKind::Unknown);   // the phone sources VBUS now: no longer "dual-role" (hw)
    settle_ms(100);                        // under the 200 ms settle: still no VDM
    CHECK_EQ(usb_has("TX type 15"), false);
    settle_ms(150);                        // settled: the sequencer starts (RED: nothing waits today)
    CHECK_EQ(usb_has("TX type 15"), true);
    CHECK_EQ(usb_has("Ready contract after"), true);
    end_alone_case();
}

void test_alone_identify_timeout_refuses_and_releases_the_line() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    settle_ms(4100);                                     // no contract ever arrives
    CHECK_EQ(usb_has("no Ready contract"), true);        // RED: no bounded timeout today
    CHECK_EQ(usb_has("TX type 15"), false);              // never transmitted
    CHECK_EQ(usb_has("line released"), true);            // RED: the line goes back on the timeout exit too
    CHECK_EQ(fusb302::identify_current(), false);        // nothing ran: no result to keep
    end_alone_case();
}

void test_alone_identify_end_releases_the_line_and_the_result_survives() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    settle_ms(300);                                      // Ready settled: the sequencer started
    CHECK_EQ(usb_has("Ready contract after"), true);
    CHECK_EQ(usb_has("TX type 15"), true);
    fusb302::identify_abort();                           // every exit hands the line back
    settle_ms(100);
    CHECK_EQ(usb_has("[ID] result:"), true);             // RED: no final result log today
    CHECK_EQ(usb_has("line released"), true);            // RED: the release is not logged / not done on this path
    // Hardware 2026-11-10 (Pixel alone): the held contract kept the Rd gate on and VBUS at 5 V after the release.
    CHECK_EQ(fusb302::sink_status().held, false);
    settle_ms(400);                                      // past the 300 ms Rd/CRC linger, not the 30 s contract linger
    CHECK_EQ(usb_has("Rd off (sink operation)"), true);
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);   // the phone is still on the port, toggling
    settle_ms(1000);
    CHECK_EQ(fusb302::identify_current(), true);         // RED today: the release's new session hides the result
    CHECK_EQ(fusb302::identify_sink(), true);            // read alone: a device
    fusb302::set_wait_kind(raguard::WaitKind::NoSource);      // unplugged: the toggle stopped
    settle_ms(2100);                                     // > ~2 s
    CHECK_EQ(fusb302::identify_current(), false);        // the result goes with the phone
    end_alone_case();
}

void test_alone_identify_on_a_stale_cc_requests_pdo1_and_waits() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::sink_vbus(0);
    for (int i = 0; i < 15; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }   // 300 ms: still attached
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    CHECK_EQ(fusb302::identify_start(false), true);       // alone with the line still attached (a stale CC): presents Rd, never Err::NoCaps
    CHECK_EQ(usb_has("waiting for a Ready contract"), true);
    CHECK_EQ(request_on_the_wire(), false);
    CHECK_EQ(usb_has("TX type 15"), false);               // ... and the first VDM waits for Ready
    settle_ms(4100);
    CHECK_EQ(usb_has("no Ready contract"), true);         // RED: bounded timeout
    CHECK_EQ(usb_has("line released"), true);
    end_alone_case();
}

// Hardware 2026-11-10 (Pixel alone, stale CC): the acked caps' PDO 1 contract (held on hardware; in this fake the 30 s
// contract linger) kept the Rd gate on and VBUS at 5.05 V after "line released". The handback forgets that contract (no TX) and the Rd drops in the 300 ms
// linger, not the 30 s contract linger.
static void drive_to_ready();
void test_alone_identify_on_a_stale_cc_drops_rd_after_the_release() {
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 60 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::sink_vbus(0);
    for (int i = 0; i < 15; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);            // the stale CC: still attached, VBUS dark
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    CHECK_EQ(usb_has("waiting for a Ready contract"), true);
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }   // Rd is on before the phone's caps arrive
    drive_to_ready();
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    settle_ms(300);
    CHECK_EQ(usb_has("Ready contract after"), true);
    fusb302::identify_abort();
    settle_ms(50);
    CHECK_EQ(usb_has("line released"), true);
    CHECK_EQ(fusb302::sink_status().held, false);
    g_usb.clear();
    settle_ms(400);
    CHECK_EQ(usb_has("Rd off"), true);
    CHECK_EQ(fusb302::identify_current(), true);         // the result survives the release
    end_alone_case();
}

// Drive an armed alone-Identify wait to a Ready contract (caps, the run-start Request, Accept, PS_RDY).
static void drive_to_ready() {
    g_txfifo.clear();
    send_caps_5v_9v(0);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});   // Accept
    push_frame(0xE0, ctl_msg(6, 2), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
}

// Review finding 1 (k2-review on k2/identify-dualrole): the deferred Identify start must re-check its premise
// while waiting. RED: today the wait's ready-condition knows nothing of the inline latch or of the verdict, and
// neither set_inline(true) nor the detach path clears an armed wait.
void test_alone_identify_wait_refuses_when_inline_latches() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    drive_to_ready();
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::set_inline(true);                            // a real sink behind the K2: the alone premise is gone
    settle_ms(400);                                       // past the 200 ms settle: still no VDM
    CHECK_EQ(usb_has("TX type 15"), false);               // RED: today the sequencer starts on the settled Ready
    CHECK_EQ(usb_has("no Ready contract"), true);         // RED: the armed wait is refused, not left running
    CHECK_EQ(usb_has("line released"), true);             // RED: the line is handed back on this exit too
    CHECK_EQ(fusb302::identify_current(), false);
    fusb302::set_inline(false);
    end_alone_case();
}

void test_alone_identify_wait_refuses_on_detach() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    fusb302::sink_vbus(5000); fusb302::poll();           // one reading above 3 V, so a low one counts as a detach
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }   // dark > 1 s: detach
    CHECK_EQ(fusb302::active_cc(), 0);
    settle_ms(100);
    CHECK_EQ(usb_has("no Ready contract"), true);         // RED: today the wait stays armed through the detach
    CHECK_EQ(usb_has("line released"), true);             // RED: the line goes back on this exit too
    CHECK_EQ(usb_has("TX type 15"), false);
    CHECK_EQ(fusb302::identify_current(), false);
    end_alone_case();
}

// Hardware (OP15 alone, v1.0-364): the wait verdict leaves DualRolePort once the phone sources VBUS, i.e. exactly
// when the contract goes Ready, so a wait gated on the verdict always timed out. The verdict is checked once at
// identify_start; an unplug while waiting is the detach path (test_alone_identify_wait_refuses_on_detach).
void test_alone_identify_wait_starts_after_the_verdict_changes() {
    attach_phone_alone_detached();
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::identify_start(false), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    drive_to_ready();
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    fusb302::set_wait_kind(raguard::WaitKind::NoSource);  // VBUS up: the Rp trace no longer reads as toggling
    settle_ms(400);                                       // past the settle with a Ready contract: the VDM goes
    CHECK_EQ(usb_has("TX type 15"), true);
    CHECK_EQ(usb_has("Ready contract after"), true);
    CHECK_EQ(usb_has("no Ready contract"), false);
    end_alone_case();
}

// Guarding reread_housekeeping() with !ident_running() && !ident_wait keeps a lingering Charger wake from dropping Rd mid-Identify.
void test_reread_housekeeping_holds_rd_while_identify_runs() {
    attach_phone_alone_detached();
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    drive_to_ready();
    for (int i = 0; i < 80 && fusb302::reread_status().state == pd::RereadState::Running; i++) {
        g_ms += 100;
        fusb302::service();
    }
    CHECK_EQ(fusb302::reread_own_hold(), true);
    settle_ms(29000);
    g_auto_txsent = true;
    CHECK_EQ(fusb302::identify_start(false), true);
    CHECK_EQ(fusb302::identify_busy(), true);
    g_usb.clear();
    settle_ms(1500);   // past the 30 s reread linger while Identify is still running
    CHECK_EQ(fusb302::identify_busy(), true);
    CHECK_EQ(usb_has("[REREAD] attach released"), false);
    CHECK_EQ(fusb302::rd_for_run_on(), true);
    fusb302::identify_abort();
    settle_ms(100);
    CHECK_EQ(usb_has("[REREAD] attach released"), true);
    g_auto_txsent = false;
    end_alone_case();
    settle_ms(1000);
    end_start_test();
}

// Alone Identify captures SVIDs into identify_svids(), suppresses Charger capture via identify_alone_active(), clears
// engine.vdm/ext on handback, and keeps identify_current() alive across a subsequent Charger wake on the same DRP.
void test_identify_svids_and_alone_hold_preserved_across_charger_wake() {
    attach_phone_alone_detached();
    CHECK_EQ(fusb302::identify_start(false), true);
    CHECK_EQ(fusb302::identify_alone_active(), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    drive_to_ready();
    settle_ms(250);
    CHECK_EQ(fusb302::identify_busy(), true);
    // Reply to Discover Identity (ACK) and Discover SVIDs (0xFF01 DisplayPort) as DRP Source (bit 8 = 1).
    const std::uint16_t src_vdm_hdr = std::uint16_t((2u << 6) | (1u << 8) | pd::kMsgVendorDefined);
    push_frame(0xE0, std::uint16_t(src_vdm_hdr | (4u << 12)), {0xFF00A041u, 0x040018D1u, 0u, 0x4EE70001u});
    settle_ms(20);
    push_frame(0xE0, std::uint16_t(src_vdm_hdr | (2u << 12)), {0xFF00A042u, 0xFF010000u});
    settle_ms(20);
    fusb302::identify_abort();
    settle_ms(50);
    CHECK_EQ(fusb302::identify_current(), true);
    CHECK_EQ(fusb302::identify_identity().valid, true);
    CHECK_EQ(fusb302::identify_identity().vid, 0x18D1u);
    CHECK_EQ(fusb302::identify_svids().size(), 1u);
    CHECK_EQ(fusb302::identify_svids()[0], 0xFF01u);
    CHECK_EQ(fusb302::vdm().identity.valid, false);   // alone Identify never polluted Charger engine.vdm
    // Simulate detach back to toggling DualRolePort, then wake via Charger -> Reset & re-read (new Source_Capabilities session).
    fusb302::set_wait_kind(raguard::WaitKind::DualRolePort);
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::identify_alone_active(), false);
    g_reg[0x40] = 0x20;
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), true);
    for (int i = 0; i < 60 && fusb302::active_cc() == 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    drive_to_ready();
    CHECK_EQ(fusb302::identify_current(), true);   // ident_alone_hold kept Sink result across Charger wake!
    CHECK_EQ(fusb302::identify_svids().size(), 1u);
    fusb302::reread_abort();
    fusb302::set_wait_kind(raguard::WaitKind::NoSource);
    settle_ms(2100);
    CHECK_EQ(fusb302::identify_current(), false);
    end_alone_case();
    settle_ms(1000);
    end_start_test();
}

// The phase-1 lab hand-back's driver steps (`k2_remote.py pd handback --confirm`, k2::handback): with the link
// latched inline, dropping the Rd and then the one lab Hard Reset must reach the chip - the reset on the wire
// (CONTROL3 SEND_HARD_RESET) and SWITCHES0 without any pull-down bit (a sink behind the K2 has its own Rd on the
// line; ours would be a second sink).
void test_inline_handback_drops_rd_and_the_reset_reaches_the_chip() {
    attach_inline();
    fusb302::rd_for_run(false);                          // the hand-back's step (2): drop the Rd
    CHECK_EQ(fusb302::sink_hard_reset(true), true);      // step (3): the one Hard Reset, lab-inline driver path
    for (int i = 0; i < 10 && !hard_reset_written(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(hard_reset_written(), true);                // the reset reached the chip, not only a fake backend
    bool rd_on_sw0 = false;
    for (const std::string& s : g_log)
        if (s.rfind("W 01=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & 0x03u) != 0) rd_on_sw0 = true;
    CHECK_EQ(rd_on_sw0, false);                          // no PDWN bit in any SWITCHES0 write while inline
    end_inline_case();
}

void test_inline_identify_refused_even_confirmed() {
    attach_inline();
    CHECK_EQ(fusb302::identify_start(true), false);      // confirm must not override the inline refusal
    CHECK_EQ(usb_has("refused"), true);
    check_no_tx();
    end_inline_case();
}

void test_inline_get_source_caps_refused_even_confirmed() {
    attach_inline();
    CHECK_EQ(fusb302::get_source_caps(true), false);
    check_no_tx();
    CHECK_EQ(usb_has("sending Get_Source_Cap"), false);
    end_inline_case();
}

void test_inline_vconn_scan_refused_even_confirmed() {
    attach_inline();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(true, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(g_cable.tx_seen, 0);
    CHECK_EQ(find_from("PC13=1"), -1);                   // VCONN never went on
    CHECK_EQ(usb_has("Refused"), true);
    end_inline_case();
}

void test_inline_cable_session_refused_even_confirmed() {
    attach_inline();
    SessionProbe s;
    g_cable.vendor = true;
    CHECK_EQ(fusb302::cable_session(true, &session_body, &s), false);   // the cable read over SOP' is refused too
    CHECK_EQ(s.calls, 0);
    CHECK_EQ(g_cable.tx_seen, 0);
    CHECK_EQ(find_from("PC13=1"), -1);
    end_inline_case();
}

void test_inline_full_cable_scan_refused() {
    attach_inline();
    g_cable.full = true;
    CHECK_EQ(fusb302::cable_scan_full(true), false);
    CHECK_EQ(fusb302::cable_extra().valid, false);
    CHECK_EQ(g_cable.tx_seen, 0);
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(usb_has("Refused"), true);
    end_inline_case();
}

void test_inline_vdm_probe_refused() {
    attach_inline();
    CHECK_EQ(fusb302::probe_start(), false);             // the VDM probe sequencer: already refused inline, locked in
    check_no_tx();
    end_inline_case();
}

void test_sniffed_caps_while_inline_are_stored_and_a_capless_request_is_never_guessed();
void test_request_period_is_tracked_and_reset_with_the_attach();
void test_inline_interrogation_asks_once_per_question_without_auto_crc();
void test_inline_interrogation_spoof_answers_only_inside_the_charger_query_window();
void test_inline_interrogation_never_answers_a_device_vconn_swap();
void test_inline_interrogation_spoof_answers_the_devices_cable_query();
void test_inline_pd_limiter_injects_the_clamped_list_and_sees_the_sink_obey();
void test_pd_limiter_waits_through_a_replug_and_acts_on_a_far_request();
void test_pd_limiter_arm_without_a_heard_list_and_unseeded();
void test_pd_limiter_tx_hr_clears_watch_and_rx_nonempty_guards_tx();
void test_pd_limiter_off_keeps_track_of_the_forged_list_until_the_reset();
void test_stress_soft_reset_goes_out_and_keeps_rd_when_the_source_answers();
void test_stress_soft_reset_to_a_silent_source_asks_for_the_caps_with_rd_kept();
void test_the_list_is_left_once_the_unused_contract_took_the_rd_off();
void test_the_prepared_request_is_matched_by_offer();
void test_the_prepared_request_keeps_its_offer();
void test_a_request_is_answered_in_the_service_pass_that_reads_it();
void test_listen_attach_hears_every_frame_and_transmits_nothing();
void test_listen_attach_ends_by_timeout_stop_or_another_owner_and_leaves_rd_off();
void test_listen_attach_refusals_touch_nothing();
void test_listen_attach_forces_a_detach_before_rd_comes_on();
void test_listen_attach_detach_times_out_and_no_detach_skips_it();
void test_listen_attach_dropping_phase_ends_cleanly_and_sends_nothing();
#if K2_OPPO_PROBE
void test_oppo_dr_swap_mirrors_the_data_role_into_switches1();
#endif
// ---- Settings > Wake sleeping port (pattern slow-rp-wake, idle path): opt-in, default off ----
// A sleeping source's port reads ~3.3 V open on one line (CC2 here), nothing on the other, VBUS dark. With the setting off the
// idle K2 stays exactly what the invariants say (I1/H2: no Rd at idle, a waiting charger stays passive); only with it on does it
// hold its one Rd on that line for the dwell.
void idle_wake_world() {
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reset_world();
    g_line_mv = 0;                                           // nothing the passive scan could attach to
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
}
// Idle for `ms` with the standby level on CC2; returns the union of the Rd bits SWITCHES0 showed after any tick.
unsigned idle_rd_union(unsigned ms) {
    unsigned seen = 0;
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20; fusb302::sink_vbus(78); fusb302::sink_cc(0, 3300); fusb302::poll(); fusb302::service();
        seen |= sw0_rd();
    }
    return seen;
}
void test_idle_wake_off_by_default_never_presents_rd_on_a_standby_line() {
    idle_wake_world();
    CHECK_EQ(fusb302::idle_wake(), false);
    CHECK_EQ(idle_rd_union(6000), 0u);                       // I1 / H2: no Rd on either line, for as long as it idles
    CHECK_EQ(find_from("Idle wake"), -1);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_idle_wake_on_holds_one_rd_on_the_standby_line_and_off_releases_it() {
    idle_wake_world();
    fusb302::set_idle_wake(true);
    CHECK_EQ(fusb302::idle_wake(), true);
    const unsigned seen = idle_rd_union(500);
    CHECK_EQ(seen, 2u);                                      // Rd on CC2 only, never a pair
    for (int i = 0; i < 90; i++) {                           // a steady hold: the Rd is not blinking inside the dwell
        g_ms += 20; fusb302::sink_vbus(78); fusb302::sink_cc(0, 3300); fusb302::poll(); fusb302::service();
        CHECK_EQ(sw0_rd(), 2u);
    }
    CHECK_EQ(never_rd_on_both_lines(0), true);
    CHECK_EQ(usb_has("Idle wake: Rd on CC2"), true);
    fusb302::set_idle_wake(false);                           // off again: the hold ends at once, no reboot needed
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(idle_rd_union(3000), 0u);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
void test_idle_wake_off_after_on_leaves_nothing_behind() {
    idle_wake_world();
    fusb302::set_idle_wake(true);
    idle_rd_union(400);
    fusb302::set_idle_wake(false);
    idle_rd_union(3000);
    CHECK_EQ(sw0_rd(), 0u);
    CHECK_EQ(never_rd_on_both_lines(0), true);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// ---- the 2026-11-10 bench rig: IQ4 -> 2-way splitter -> K2 top plug, VBUS dark ----
// The chip's scan reads the splitter's Rp (BC_LVL 3) on CC2 and the standby level (above the 2.6 V VCONN filter) on CC1; the ADC
// agrees with the standby net (cc1 3039 mV, cc2 ~2 mV). The passive scan attaches on CC2 with VBUS never coming up and no PD
// message: nothing detaches that (the comparator keeps seeing the line), and an attach used to hold the idle wake off for good.
void rig_world(bool wake_on) {
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
    g_line_mv_cc[0] = 3300;                                  // CC1: the standby level, rejected by the scan's VCONN filter
    g_line_mv_cc[1] = 1600;                                  // CC2: an Rp the comparator sees
    g_reg[0x40] = 0x23;                                      // COMP + BC_LVL 3 whenever the measured line is above the MDAC threshold
    fusb302::set_idle_wake(wake_on);
}
// `ms` of the rig with `vbus` mV; returns the union of the Rd bits SWITCHES0 showed after any tick.
unsigned rig_run(unsigned ms, std::int32_t vbus = 0) {
    unsigned seen = 0;
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20; fusb302::sink_vbus(vbus); fusb302::sink_cc(3039, 2); fusb302::poll(); fusb302::service();
        seen |= sw0_rd();
    }
    return seen;
}
void rig_end() {                                             // the source goes away: detach, setting off, clean statics
    g_reg[0x40] = 0x00;
    g_line_mv_cc[0] = g_line_mv_cc[1] = -1;
    g_line_mv = 0;
    fusb302::set_idle_wake(false);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::sink_cc(0, 0); fusb302::poll(); fusb302::service(); }
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
// The rig's own sequence: the setting was off, the passive scan attached on CC2 (dark), then the setting went on.
void test_rig_dark_attach_does_not_block_the_idle_wake_turned_on_afterwards() {
    rig_world(false);
    CHECK_EQ(rig_run(2000), 0u);
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);      // the dark passive attach, as on the bench
    CHECK_EQ(rig_run(5000), 0u);                             // setting off: it stays attached, no Rd, exactly as before
    CHECK_EQ(usb_has("Detach"), false);
    fusb302::set_idle_wake(true);
    const unsigned seen = rig_run(8000);
    CHECK_EQ(seen != 0u, true);                              // the dark attach is released and the hold presents an Rd ...
    CHECK_EQ((seen & 3u) == 3u, false);                      // ... on one line at a time
    CHECK_EQ(usb_has("dark attach"), true);
    CHECK_EQ(usb_has("Idle wake: Rd on CC1"), true);         // the line whose open reading is the standby level
    CHECK_EQ(never_rd_on_both_lines(0), true);
    rig_end();
}
// The same rig with the setting on from the start: the first scan attaches on CC2 while the hold is already on CC1.
void test_rig_with_the_setting_on_releases_the_dark_attach_and_keeps_one_rd() {
    rig_world(true);
    const unsigned seen = rig_run(10000);
    CHECK_EQ(usb_has("Idle wake: Rd on CC1"), true);
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(usb_has("dark attach"), true);
    CHECK_EQ(seen, 1u);                                      // Rd on CC1 only, never both
    CHECK_EQ(never_rd_on_both_lines(0), true);
    rig_end();
}
// Setting off is untouched: the dark attach stays for as long as the comparator sees the line, with no Rd and no detach.
void test_rig_with_the_setting_off_keeps_the_dark_attach_as_before() {
    rig_world(false);
    CHECK_EQ(rig_run(12000), 0u);
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(usb_has("dark attach"), false);
    CHECK_EQ(usb_has("Detach"), false);
    CHECK_EQ(usb_has("Idle wake"), false);
    CHECK_EQ(sw0_rd(), 0u);
    rig_end();
}
// A live VBUS is not dark: a source that is up but PD-silent (a legacy 5 V port) is never released by the wake.
void test_rig_with_vbus_up_is_not_a_dark_attach() {
    rig_world(true);
    rig_run(10000, 5000);
    CHECK_EQ(usb_has("Active CC detected: CC2"), true);
    CHECK_EQ(usb_has("dark attach"), false);
    CHECK_EQ(usb_has("Detach"), false);
    rig_end();
}

// ---- idle-wake-2: the splitter replay (bench 2026-11-10) ----
// IQ4 -> 2-way splitter (other output empty, port asleep) -> K2 top plug. The sleeping port reads its standby level (3040 mV)
// open on one line and collapses under our Rd until ~1.1 s of one steady Rd wake it; the board's CC2 net idles at ~1.7 V with
// nothing on it (the PLUS-key bias net: a 3 A Rp over a sink's Rd reads the same) and spikes to 3.28 V for a tick once a
// second. The ADC levels reach sink_cc() one tick late, so the tick after an Rd change still shows the old Rd's state.
struct Sp {
    unsigned line = 1;               // the line the splitter sits on (1 / 2)
    unsigned wake_ms = 1100;         // steady Rd on that line this long wakes it (Rp shows over the Rd)
    unsigned prev_rd = 0;            // SWITCHES0 Rd bits as of the previous tick (the ADC lags one tick)
    std::uint32_t rd_since = 0;
};
Sp g_sp;
// Lines as the chip's comparator sees them: g_lvl_rd (under our Rd) / g_lvl_nord (open). The ADC feed derives from the same.
void sp_levels() {
    g_rd_model = true;
    g_lvl_nord[0] = g_lvl_nord[1] = g_lvl_rd[0] = g_lvl_rd[1] = 0;
    g_lvl_nord[1] = 1700;                                    // the CC2 bias net (when the splitter is not on it)
    g_lvl_nord[g_sp.line - 1] = 3040;                        // the sleeping port's standby level, open
}
std::int32_t sp_adc(unsigned i, std::uint32_t now) {         // the lagged ADC level of line index i
    if ((g_sp.prev_rd & (1u << i)) != 0) return g_lvl_rd[i] == 0 ? (i == 0 ? 6 : 3) : g_lvl_rd[i];
    if (i == 1 && g_sp.line != 2 && now % 1000 < 20) return 3284;   // CC2's ~1 Hz measurement-pulse spike
    return g_lvl_nord[i];
}
void sp_world(unsigned line, bool wake_on, unsigned wake_ms = 1100) {
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reset_world();
    g_sp = Sp{};
    g_sp.line = line;
    g_sp.wake_ms = wake_ms;
    sp_levels();
    g_reg[0x40] = 0x23;                                      // COMP + BC_LVL 3 whenever the measured line is above the threshold
    fusb302::init();
    fusb302::set_proactive_discover(false);
    g_auto_txsent = true;
    fusb302::set_idle_wake(wake_on);
    // the UI feeds levels long before the first scan on a running K2: settle + a stable pair, no poll in between
    for (unsigned t = 0; t < 300; t += 20) { g_ms += 20; fusb302::sink_vbus(78); fusb302::sink_cc(sp_adc(0, g_ms), sp_adc(1, g_ms)); }
}
unsigned sp_run(unsigned ms, std::int32_t vbus = 78) {       // returns the union of the Rd bits SWITCHES0 showed after any tick
    unsigned seen = 0;
    for (unsigned t = 0; t < ms; t += 20) {
        g_ms += 20;
        fusb302::sink_vbus(vbus);
        fusb302::sink_cc(sp_adc(0, g_ms), sp_adc(1, g_ms));
        fusb302::poll();
        fusb302::service();
        const unsigned rd = sw0_rd();
        seen |= rd;
        const unsigned bit = 1u << (g_sp.line - 1);
        if (rd & bit) {                                      // the awake line shows its Rp over a steady Rd
            if (g_sp.rd_since == 0) g_sp.rd_since = g_ms;
            if (g_ms - g_sp.rd_since >= g_sp.wake_ms) g_lvl_rd[g_sp.line - 1] = 1600;
        } else {
            g_sp.rd_since = 0;
            g_lvl_rd[g_sp.line - 1] = 0;
        }
        g_sp.prev_rd = rd;
    }
    return seen;
}
bool rd_ever_written_on(unsigned bit) {                      // any SWITCHES0 write that put an Rd on that line
    for (const auto& s : g_log)
        if (s.rfind("W 02=", 0) == 0 && (std::stoul(s.substr(5), nullptr, 16) & bit) != 0) return true;
    return false;
}
// The boot's first scan runs before the open levels are known and may attach the bias line (dark, VBUS never comes); the wake
// releases that after kDarkAttachMs and takes the line. Run to the first hold on `line`, then start the logs clean: what the
// test asserts is the behaviour DURING the hold.
void sp_until_hold(unsigned line) {
    const std::string needle = "Idle wake: Rd on CC" + std::to_string(line);
    for (unsigned t = 0; t < 8000 && !usb_has(needle.c_str()); t += 20) sp_run(20);
    CHECK_EQ(usb_has(needle.c_str()), true);
    g_usb.clear();
    g_log.clear();
}
void sp_end() {
    g_reg[0x40] = 0x00;
    g_rd_model = false;
    g_lvl_rd[0] = g_lvl_rd[1] = g_lvl_nord[0] = g_lvl_nord[1] = 0;
    g_lvl_ra1 = -1;
    fusb302::set_idle_wake(false);
    fusb302::set_run_owner(false);
    fusb302::rd_for_run(false);
    for (int i = 0; i < 100; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::sink_cc(0, 0); fusb302::poll(); fusb302::service(); }
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
// Fix 1: the scan during the hold must not take the bias line (CC2, 1.7 V open, comparator-true) while the hold has our Rd on CC1;
// the hold stays steady until the splitter's Rp shows on CC1, and the scan then attaches on the held line.
void test_wake2_the_scan_during_the_hold_never_attaches_the_bias_line() {
    sp_world(1, true);
    sp_until_hold(1);
    const unsigned seen = sp_run(4000);
    CHECK_EQ(usb_has("Active CC detected: CC2"), false);     // the false passive attach on the 1.7 V net
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);      // the splitter woke after ~1.1 s of one steady Rd: its line is taken
    CHECK_EQ(seen & 2u, 0u);                                 // Rd never on CC2 ...
    CHECK_EQ(rd_ever_written_on(2u), false);                 // ... not even for a moment inside a scan
    CHECK_EQ(never_rd_on_both_lines(0), true);
    sp_end();
}
// Fix 2: the tick after the Rd came off still carries the old Rd's state (cc1 = 6 mV under our Rd, cc2 = a measurement spike):
// those levels are no open levels, and the wake must not pick the spiked line from them.
void test_wake2_levels_fed_right_after_an_rd_release_are_not_open_levels() {
    sp_world(1, true, 1000000);                              // the splitter never wakes: the hold only dwells
    sp_until_hold(1);
    sp_run(600);
    CHECK_EQ(sw0_rd(), 1u);                                  // Rd on CC1, the splitter's line
    fusb302::set_idle_wake(false);                           // the Rd goes off now (SWITCHES0 = 0) ...
    CHECK_EQ(sw0_rd(), 0u);
    for (int i = 0; i < 3; i++) { g_ms += 20; fusb302::sink_vbus(78); fusb302::sink_cc(6, 3284); fusb302::poll(); }   // ... and the late feed shows the old state
    fusb302::set_idle_wake(true);
    g_sp.prev_rd = 0;
    const unsigned seen = sp_run(400);
    CHECK_EQ(usb_has("Idle wake: Rd on CC2"), false);        // the spike is not CC2's standby signature
    CHECK_EQ(seen & 2u, 0u);
    CHECK_EQ(sw0_rd(), 1u);                                  // back on the line that really read the signature
    sp_end();
}
// Fix 2 (no Rd under our own divider): while the hold has our Rd on CC1, nothing it reads there changes the open levels,
// so a long hold never walks the decision away from the line that read the signature before the Rd went on.
void test_wake2_the_open_level_of_the_held_line_is_not_overwritten_under_our_rd() {
    sp_world(1, true, 1000000);
    sp_until_hold(1);
    sp_run(5000);                                            // two dwells of CC1 reading 6 mV under our own Rd
    CHECK_EQ(usb_has("Idle wake: Rd on CC2"), false);
    sp_end();
}
// Fix 3: the splitter moved to the other line while the hold sat on the old one (a flipped cable): after two dwells with no Rp the
// hold releases Rd, re-reads the open levels and goes to the line that now reads the signature - never re-arming the same line.
void test_wake2_an_unanswered_hold_re_reads_and_follows_the_signature_to_the_other_line() {
    sp_world(2, true, 1000000);                              // the splitter sits on CC2 and does not wake
    sp_until_hold(2);
    sp_run(1000);
    CHECK_EQ(sw0_rd(), 2u);                                  // the hold is on CC2
    g_sp.line = 1;                                           // the cable is flipped: the standby level is on CC1 now ...
    g_sp.wake_ms = 1100;
    sp_levels();                                             // ... and CC2 is the bias net
    const unsigned seen = sp_run(8000);
    CHECK_EQ(usb_has("re-read the open levels"), true);      // the Rd came off for the read window
    CHECK_EQ(usb_has("Idle wake: Rd on CC1"), true);         // and the hold moved to the line that reads the signature
    CHECK_EQ((seen & 1u) != 0u, true);
    CHECK_EQ(usb_has("Active CC detected: CC1"), true);      // where the splitter then woke
    CHECK_EQ(usb_has("Active CC detected: CC2"), false);     // the bias net was never taken, not even in the read window
    CHECK_EQ(never_rd_on_both_lines(0), true);
    sp_end();
}

// ---- wake-vs-test: the idle wake against a charger-test run (bench 2026-11-10) ----
// A normal charger direct on the plug (CC2): the wake's Rd made the attach, VBUS came up, caps were heard. Then a charger test
// ran its unit cycle: unit_detach() drops the run's Rd but leaves the attach, the PD bookkeeping is cleared, VBUS goes dark -
// and the wake read that as a dark port, released the attach and put its own Rd back, every unit, so no row ever saw PD.
void wk_attach(unsigned line) {
    sp_world(line, true, 600);
    sp_until_hold(line);
    const std::string up = "Active CC detected: CC" + std::to_string(line);
    for (unsigned t = 0; t < 4000 && !usb_has(up.c_str()); t += 20) sp_run(20);
    CHECK_EQ(usb_has(up.c_str()), true);                     // the wake's Rd made this attach
    sp_run(200, 5100);                                       // the source answers: VBUS up
    push_frame(0xE0, 0x1001 | (2u << 6), {0x0801912Cu});    // Source_Capabilities
    sp_run(3600, 5100);                                      // ... and the attach is older than the dark limit
    CHECK_EQ(fusb302::pd_traffic(), true);
    g_usb.clear();
    g_log.clear();
}
// Fix 1: with the run owning the line the wake never acts, in the unit gaps (Rd off, VBUS dark) for as long as they last.
void test_wake_vs_test_the_run_owner_keeps_the_wake_off_through_the_unit_gaps() {
    wk_attach(2);
    fusb302::set_run_owner(true);
    for (int unit = 0; unit < 3; unit++) {
        fusb302::unit_detach();
        g_log.clear();                                       // what the run's own detach wrote is not the wake's
        const unsigned dark = sp_run(8000, 60);              // the source drops its output: VBUS ~60 mV, no Rd of ours on the line
        CHECK_EQ(dark, 0u);
        CHECK_EQ(usb_has("dark attach"), false);
        CHECK_EQ(usb_has("Idle wake"), false);
        CHECK_EQ(rd_ever_written_on(3u), false);             // no Rd write of the wake's, on either line
        fusb302::unit_attach(false);                         // the run's own Rd for the next unit
        sp_run(1000, 5100);
        CHECK_EQ(usb_has("dark attach"), false);
        CHECK_EQ(usb_has("Idle wake"), false);
    }
    sp_end();
}
// Fix 1 (idle): with the run owner set before anything attached, the hold itself never starts; released, the wake works again.
void test_wake_vs_test_run_owner_blocks_the_hold_and_releases_it_at_the_end() {
    sp_world(2, true);
    fusb302::set_run_owner(true);
    CHECK_EQ(sp_run(9000), 0u);                              // not one Rd bit: no hold, and a dark attach is not released
    CHECK_EQ(usb_has("Idle wake"), false);
    CHECK_EQ(usb_has("dark attach"), false);
    fusb302::set_run_owner(false);                           // the run is over: the sleeping-port wake is back
    sp_run(9000);
    CHECK_EQ(usb_has("Idle wake: Rd on CC2"), true);
    sp_end();
}
// Fix 3: no PD heard for N ms counts from the last PD or the unit's own reset, not from an attach long past: with no owner set
// (a tool's unit_hold / unit_attach) a wake-made attach with caps heard is not dark the moment the unit clears its bookkeeping.
void test_wake_vs_test_a_wake_made_attach_with_caps_is_not_dark_after_the_units_reset() {
    wk_attach(2);
    fusb302::unit_detach();
    sp_run(2500, 60);                                        // VBUS dark, but the quiet time starts at the unit's reset
    CHECK_EQ(usb_has("dark attach"), false);
    sp_run(1500, 60);                                        // a port that stays dark and silent for 3 s is still released
    CHECK_EQ(usb_has("dark attach"), true);
    sp_end();
}
// Fix 2: Wake OFF releases the Rd the wake left on the line and drops its attach back to passive, at once (bench: CC2 stayed
// 1.62 V and VBUS 5.10 V until a reboot).
void test_wake_vs_test_turning_the_setting_off_drops_a_wake_made_attach() {
    wk_attach(2);
    CHECK_EQ(sw0_rd(), 2u);                                  // the attach kept the wake's Rd
    fusb302::set_idle_wake(false);
    CHECK_EQ(sw0_rd(), 0u);                                  // gone now, not at the next scan
    CHECK_EQ(usb_has("Detach"), true);                       // the wake-made attach is released
    CHECK_EQ(sp_run(3000), 0u);                              // and nothing puts an Rd back
    sp_end();
}
// Fix 2 (negative): an Rd that is not the wake's stays when the setting goes off.
void test_wake_vs_test_setting_off_leaves_a_run_start_rd_alone() {
    sp_world(2, true);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    sp_run(1500);
    CHECK_EQ(sw0_rd() != 0u, true);
    fusb302::set_idle_wake(false);
    CHECK_EQ(sw0_rd() != 0u, true);
    sp_end();
}

// ---- the scan with a source attached (k2/emk-attached) ----
// Hardware 2026-11-11: a cable whose chip lives on the charger's supply acknowledged the K2's first Discover Identity and
// then starved, because the scan dropped the K2's Rd (SWITCHES0 0x24 / 0x18 carry no PDWN) and the charger took VBUS away.
// With a source attached the scan keeps the Rd on the live line, tries only the orientation of that line and never puts
// VCONN on it. SWITCHES0 0x24 (VCONN_CC2 + MEAS_CC1) with active_cc = 2 put VCONN on the live CC2 wire.

// Every SWITCHES0 value written from log index `from` on.
std::vector<unsigned> sw0_writes(std::size_t from) {
    std::vector<unsigned> v;
    for (std::size_t i = from; i < g_log.size(); i++)
        if (g_log[i].rfind("W 02=", 0) == 0) v.push_back(unsigned(std::stoul(g_log[i].substr(5), nullptr, 16)));
    return v;
}

// A source attached on CC1 with the K2's Rd and a Ready 5 V contract, as measured on hardware 2026-11-11 (NOVOO behind
// the Baseus 100 W cable, after `pd attach`): SWITCHES0 0x05, the chip's STATUS0.VBUSOK reads 0 with 5.02 V on VBUS, the
// power monitor reads 5023 mV, the caps are valid and the sink engine is Ready.
void attached_source_on_cc1() {
    start_attach_to_ready();
    g_auto_txsent = false;
    g_reg[0x40] = 0x20;                                          // COMP only: VBUSOK stays 0
    fusb302::sink_vbus(5023);                                    // the power monitor's reading (the UI feeds it every tick)
    g_cable.cc = 1;
    g_cable.only_pd3_svdm1 = true;                               // the second variant answers
}

void test_attached_scan_keeps_rd_and_the_attach_and_tries_one_orientation() {
    attached_source_on_cc1();
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    const std::vector<unsigned> w = sw0_writes(from);
    CHECK_EQ(w.empty(), false);
    for (unsigned v : w) {
        CHECK_EQ(v & 0x01u, 0x01u);                              // Rd (PDWN1) up in every write, the scan's and the restore's
        CHECK_EQ(v & 0x10u, 0u);                                 // VCONN never on CC1, the live line
    }
    CHECK_EQ(find_from("W 02=24", from), -1);                    // today's orientation A
    CHECK_EQ(find_from("W 02=18", from), -1);                    // today's orientation B: no second orientation
    CHECK_EQ(find_from("W 02=25", from) > 0, true);              // PDWN1 + MEAS_CC1 + VCONN_CC2
    CHECK_EQ(usb_has("Response on Orientation A"), true);
    CHECK_EQ(int(fusb302::cable_answered().attempt), 2);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Attached));
    // The attach survives: Rd up, no Hard Reset, the contract and the caps still valid, VBUS up all the way.
    CHECK_EQ(sw0_rd(), 1u);
    CHECK_EQ(usb_has("Hard Reset"), false);
    CHECK_EQ(usb_has("Hard reset"), false);
    settle_ms(100);
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(sw0_rd(), 1u);
    clean_up_rd_tests();
}

void test_attached_scan_on_cc2_never_puts_vconn_on_cc2() {
    attached_source_on_cc1();
    // The same attach on the other line: the fake chip's active line is the one the passive scan chose; force CC2.
    clean_up_rd_tests();
    reread_style_boot();
    fusb302::set_force_line(2);
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::sink_vbus(5023);
    g_cable.cc = 2;
    g_cable.only_pd3_svdm1 = true;
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    for (unsigned v : sw0_writes(from)) {
        CHECK_EQ(v & 0x02u, 0x02u);                              // Rd (PDWN2) up
        CHECK_EQ(v & 0x20u, 0u);                                 // VCONN never on CC2, the live line
    }
    CHECK_EQ(find_from("W 02=24", from), -1);
    CHECK_EQ(find_from("W 02=1A", from) > 0, true);              // PDWN2 + MEAS_CC2 + VCONN_CC1
    CHECK_EQ(usb_has("Response on Orientation B"), true);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Attached));
    clean_up_rd_tests();
}

void test_attached_scan_with_a_cable_on_the_idle_orientation_finds_nothing_and_keeps_the_attach() {
    attached_source_on_cc1();
    g_cable.cc = 2;                                              // the e-marker sits on CC2: that orientation would put VCONN on the live CC2
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    for (unsigned v : sw0_writes(from)) CHECK_EQ(v & 0x01u, 0x01u);
    CHECK_EQ(find_from("W 02=18", from), -1);                    // never tried
    CHECK_EQ(g_cable.answered, 0);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Attached));
    CHECK_EQ(fusb302::last_cable_read().acked_no_answer(false), false);
    CHECK_EQ(sw0_rd(), 1u);
    clean_up_rd_tests();
}

void test_attached_scan_logs_a_variant_that_was_acked_but_not_answered_and_tries_the_next() {
    attached_source_on_cc1();
    g_cable.only_pd3_svdm1 = false;
    g_cable.ack_only = true;                                     // a chip that GoodCRCs each variant and never answers
    const int tx0 = g_cable.tx_seen;                             // the attach's own Request counts too
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(g_cable.tx_seen - tx0, 3);                                // each variant got its full window, one after the other
    CHECK_EQ(usb_has("attempt 0 (PD 3.0, SVDM 2.0): acked, no answer"), true);
    CHECK_EQ(usb_has("attempt 1 (PD 3.0, SVDM 1.0): acked, no answer"), true);
    CHECK_EQ(usb_has("attempt 2 (PD 2.0, SVDM 1.0): acked, no answer"), true);
    CHECK_EQ(int(fusb302::last_cable_read().acks), 3);
    CHECK_EQ(fusb302::last_cable_read().acked_no_answer(false), true);
    CHECK_EQ(fusb302::cable_answered().valid(), false);
    CHECK_EQ(sw0_rd(), 1u);
    clean_up_rd_tests();
}

void test_attached_scan_waits_the_full_window_for_an_acked_variant() {
    attached_source_on_cc1();
    g_cable.only_pd3_svdm1 = false;
    g_cable.ack_only = true;
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    // 40 ms VCONN settle + 3 windows of 2 ms flush + 80 ms polling, never cut short by the ack.
    CHECK_EQ(g_ms - t0 >= 40u + 3u * 82u, true);
    clean_up_rd_tests();
}

void test_attached_scan_stops_on_a_hard_reset_from_the_source_and_latches_it() {
    attached_source_on_cc1();
    g_cable.only_pd3_svdm1 = false;
    g_reg[0x3E] = 0x01;                                          // INTERRUPTA HARDRST (clear-on-read in the chip)
    const int tx0 = g_cable.tx_seen;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(g_cable.tx_seen - tx0, 0);                        // the source is power-cycling: the scan does not go on
    g_reg[0x3E] = 0;
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(usb_has("Hard reset received from the source"), true);   // the latch reached service()
    clean_up_rd_tests();
}

// The state the first inputs missed (hardware 2026-11-11): STATUS0 VBUSOK 0, the passive contract flag unset, VBUS 5023 mV on
// the power monitor, caps valid, the sink Ready. The mode is Attached and the line names every input.
void test_attached_is_selected_from_the_power_monitor_caps_and_sink_when_vbusok_reads_zero() {
    attached_source_on_cc1();
    CHECK_EQ(g_reg[0x40] & 0x80, 0);                             // the chip's comparator says no
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Attached));
    CHECK_EQ(usb_has("[EMK] scan mode attached: active_cc=1 vbus_mv=5023 caps=1 sink="), true);
    CHECK_EQ(usb_has("diag vbus_ok=0"), true);
    clean_up_rd_tests();
}

void test_alone_scan_records_its_mode() {
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
    reset_world();
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
    CHECK_EQ(int(fusb302::last_cable_read().acks), 0);
    // The cable alone still drops Rd and tries both orientations (the sequence the older tests pin).
    CHECK_EQ(find_from("W 02=24") > 0, true);
    CHECK_EQ(find_from("W 02=18") > 0, true);
}

// A refused read ran nothing: last_cable_read() must not keep the previous read's mode and acks (hardware review
// 2026-11-11: the host printed "read: cable alone" beside an inline refusal).
void test_refused_read_clears_the_last_read() {
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::None));
    CHECK_EQ(int(fusb302::last_cable_read().acks), 0);
    fusb302::set_inline(false);
}

// ---- the silent-cable-chip probe (fusb302::ra_probe): a cable alone, VBUS dark, no Rd of ours ----
// The wire sequence and the restore against the fake chip and the AdcWorld model; the refusal order and the plan numbers are
// in tests/test_ra_probe.cpp. The ADC levels are the 2026-11-11 hardware numbers where measured, assumptions where labelled.
int g_rp_vbus_mv;            // what the power monitor callback reports
int g_rp_vbus_rise_ms = -1;  // from this g_ms on the monitor reads 5 V
int g_rp_flag_ms = -1;       // from this g_ms on the chip's own VBUS flag (STATUS0 bit 7) is set
int g_rp_bus_dies_ms = -1;   // from this g_ms on every chip access fails
std::int32_t rp_vbus() {
    if (g_rp_bus_dies_ms >= 0 && int(g_ms) >= g_rp_bus_dies_ms) g_i2c_fail = true;
    if (g_rp_flag_ms >= 0 && int(g_ms) >= g_rp_flag_ms) g_reg[0x40] |= 0x80;
    if (g_rp_vbus_rise_ms >= 0 && int(g_ms) >= g_rp_vbus_rise_ms) return 5000;
    return g_rp_vbus_mv;
}
void rp_world() {   // a passive, empty port with the ADC model on
    power_cycle_forget_pin();
    fusb302::set_force_line(0);
    reread_style_boot();
    g_adc = AdcWorld{};
    g_adc.on = true;
    g_rp_vbus_mv = 0;
    g_rp_vbus_rise_ms = g_rp_flag_ms = g_rp_bus_dies_ms = -1;
    g_log.clear();
}
void rp_cleanup() {
    g_adc = AdcWorld{};
    g_i2c_fail = false;
    g_rp_vbus_rise_ms = g_rp_flag_ms = g_rp_bus_dies_ms = -1;
    fusb302::set_inline(false);
    fusb302::ra_set(false);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}
// Every SWITCHES0 value written since the log was cleared, in order.
std::vector<unsigned> sw0_writes() {
    std::vector<unsigned> v;
    for (const auto& s : g_log) if (s.rfind("W 02=", 0) == 0) v.push_back(unsigned(std::stoul(s.substr(5), nullptr, 16)));
    return v;
}
bool rp_nothing_driven() {   // no SWITCHES0 write, no CC switch pin write, no transmit
    for (const auto& s : g_log)
        if (s.rfind("W 02=", 0) == 0 || s.rfind("PC1", 0) == 0 || s.rfind("FIFO", 0) == 0 || s.rfind("W 06=", 0) == 0) return false;
    return true;
}
raprobe::Refusal rp_run(raprobe::Result& r, const raprobe::Args& a = raprobe::Args{}) {
    return fusb302::ra_probe(a, rp_vbus, r);
}
std::uint16_t raw_mv(int mv) { return adc_raw(mv); }

void test_ra_probe_empty_port_runs_the_plan_and_restores_everything() {
    rp_world();
    CHECK_EQ(sw0_rd(), 0u);                                   // the precondition: no Rd of ours
    const unsigned sw0 = g_reg[0x02], sw1 = g_reg[0x03];
    const bool p0 = g_pin[0], p1 = g_pin[1], p2 = g_pin[2];
    const std::uint32_t t0 = g_ms;
    raprobe::Result r;
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::None));
    CHECK_EQ(int(r.refusal), 0);
    CHECK_EQ(int(r.n), 9);
    CHECK_EQ(int(r.flags), int(raprobe::kFlagRestored));
    CHECK_EQ(int(r.sw0), int(sw0));
    CHECK_EQ(int(r.sw1), int(sw1));
    CHECK_EQ(int(r.pc), (p0 ? 1 : 0) | (p1 ? 2 : 0) | (p2 ? 4 : 0));
    CHECK_EQ(int(r.vconn_pc), 0);
    // The empty port (measured): CC1 6 mV, the CC2 bias 1692 mV. VCONN on a bare CC1 reads 2870 mV with CC2 still at the bias;
    // VCONN on a bare CC2 reads 3275 mV (a different level from CC1's).
    for (int i = 0; i < 3; i++) {
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseIdle, i)].cc1_raw), int(raw_mv(6)));
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseIdle, i)].cc2_raw), int(raw_mv(1692)));
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseVconn1, i)].cc1_raw), int(raw_mv(2870)));
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseVconn1, i)].cc2_raw), int(raw_mv(1692)));
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseVconn2, i)].cc1_raw), int(raw_mv(6)));
        CHECK_EQ(int(r.s[raprobe::sample_index(raprobe::kPhaseVconn2, i)].cc2_raw), int(raw_mv(3275)));
    }
    // Whole run: three phases of 100 ms and one settle gap (the fake clock only moves in the waits).
    CHECK_EQ(g_ms - t0 >= raprobe::total_ms() && g_ms - t0 <= raprobe::total_ms() + 10, true);
    // SWITCHES0: VCONN on CC1 only (0x10), back, VCONN on CC2 only (0x20), back; never a pull-down, pull-up or measure bit.
    const std::vector<unsigned> w = sw0_writes();
    CHECK_EQ(w.size() >= 4, true);
    int n10 = 0, n20 = 0, first10 = -1, first20 = -1;
    for (std::size_t i = 0; i < w.size(); i++) {
        if (w[i] == 0x10) { n10++; if (first10 < 0) first10 = int(i); }
        else if (w[i] == 0x20) { n20++; if (first20 < 0) first20 = int(i); }
        else CHECK_EQ(w[i], sw0);                             // everything else is the snapshot value
    }
    CHECK_EQ(n10, 1);
    CHECK_EQ(n20, 1);
    CHECK_EQ(first10 < first20, true);
    CHECK_EQ(w.front(), 0x10u);                               // the idle phase changes nothing
    CHECK_EQ(w.back(), sw0);
    // The restore: chip and pins read back as the snapshot.
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    CHECK_EQ(g_pin[0], p0);
    CHECK_EQ(g_pin[1], p1);
    CHECK_EQ(g_pin[2], p2);
    // The default VCONN condition (the measured one): PC13 low, PC14 and PC15 low, the Ra on the CC1 net never on.
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(find_from("PC14=0") > 0, true);
    CHECK_EQ(find_from("PC15=0") > 0, true);
    // Never a transmit: no TX FIFO load, no TX_START.
    for (const auto& s : g_log) { CHECK_EQ(s.rfind("FIFO", 0) == 0, false); CHECK_EQ(s.rfind("W 06=", 0) == 0, false); }
    rp_cleanup();
}

void test_ra_probe_samples_follow_the_ra_and_report_raw_values_only() {
    // A cable chip's Ra on CC2: the CC2 bias collapses at idle and VCONN on CC2 droops (measured numbers); CC1 VCONN is bare.
    rp_world();
    g_adc.pulldown = 2;
    raprobe::Result r;
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.n), 9);
    CHECK_EQ(int(r.s[2].cc2_raw), int(raw_mv(0)));
    CHECK_EQ(int(r.s[5].cc1_raw), int(raw_mv(2870)));
    CHECK_EQ(int(r.s[8].cc2_raw), int(raw_mv(2644)));
    rp_cleanup();
    // The same on CC1 (measured, Baseus and CUKTECH cables): idle CC1 stays 0, VCONN on CC1 droops, bare CC2 reads 3275.
    rp_world();
    g_adc.pulldown = 1;
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.s[2].cc1_raw), int(raw_mv(0)));
    CHECK_EQ(int(r.s[2].cc2_raw), int(raw_mv(1692)));
    CHECK_EQ(int(r.s[5].cc1_raw), int(raw_mv(2644)));
    CHECK_EQ(int(r.s[8].cc2_raw), int(raw_mv(3275)));
    rp_cleanup();
    // PLUS held: the CC2 net is clamped at idle (looks like a collapsed bias) and VCONN on CC2 droops only a little (assumed).
    rp_world();
    g_adc.plus_held = true;
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.s[2].cc2_raw), int(raw_mv(2)));
    CHECK_EQ(int(r.s[8].cc2_raw), int(raw_mv(3275 - 47)));
    rp_cleanup();
}

void test_ra_probe_can_keep_pc14_and_pc15_closed_for_the_vconn_phases() {
    rp_world();
    raprobe::Result r;
    CHECK_EQ(int(rp_run(r, raprobe::Args{6})), 0);
    CHECK_EQ(int(r.vconn_pc), 6);
    CHECK_EQ(find_from("PC14=0"), -1);                         // the switches never open
    CHECK_EQ(find_from("PC15=0"), -1);
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(int(r.flags & raprobe::kFlagRestored), int(raprobe::kFlagRestored));
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(g_pin[1], true);
    CHECK_EQ(g_pin[2], true);
    // An argument that would put PC13 high (an Ra on the CC1 net) next to VCONN is masked off, never driven.
    rp_world();
    CHECK_EQ(int(rp_run(r, raprobe::Args{7})), 0);
    CHECK_EQ(int(r.vconn_pc), 6);
    CHECK_EQ(find_from("PC13=1"), -1);
    rp_cleanup();
}

void test_ra_probe_refusals_drive_nothing_and_name_their_reason() {
    raprobe::Result r;
    rp_world();                                                // a real sink downstream
    fusb302::set_inline(true);
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::Inline));
    CHECK_EQ(int(r.refusal), int(raprobe::Refusal::Inline));
    CHECK_EQ(rp_nothing_driven(), true);
    CHECK_EQ(int(r.n), 0);
    rp_cleanup();

    rp_world();                                                // an Rd on a line (a boot-mode pin, a run's Rd, the chip's default)
    g_reg[0x02] = 0x01;
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::Rd));
    CHECK_EQ(rp_nothing_driven(), true);
    rp_cleanup();

    rp_world();                                                // the Ra mode (PC13 held high)
    CHECK_EQ(fusb302::ra_set(true), true);
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::RaMode));
    CHECK_EQ(rp_nothing_driven(), true);
    rp_cleanup();

    rp_world();                                                // no power monitor
    g_log.clear();
    CHECK_EQ(int(fusb302::ra_probe(raprobe::Args{}, nullptr, r)), int(raprobe::Refusal::VbusUnknown));
    CHECK_EQ(rp_nothing_driven(), true);

    rp_world();                                                // VBUS on the monitor
    g_rp_vbus_mv = 5000;
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::VbusHigh));
    CHECK_EQ(rp_nothing_driven(), true);

    rp_world();                                                // the chip's own VBUS flag, the monitor says 0
    g_reg[0x40] = 0x80;
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::VbusHigh));
    CHECK_EQ(rp_nothing_driven(), true);
    rp_cleanup();

    rp_world();                                                // the chip does not answer
    g_i2c_fail = true;
    g_log.clear();
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::Bus));
    CHECK_EQ(int(r.refusal), int(raprobe::Refusal::Bus));
    CHECK_EQ(rp_nothing_driven(), true);
    rp_cleanup();
}

void test_ra_probe_never_puts_vconn_on_a_line_a_source_sits_on() {
    raprobe::Result r;
    const int rp1[] = {3294, 900, -1, -1};                     // CC1: an open Rp, an Rp over a cable Ra
    const int rp2[] = {-1, -1, 3294, 900};                     // CC2: the same
    for (int i = 0; i < 4; i++) {
        rp_world();
        g_adc.rp1 = rp1[i];
        g_adc.rp2 = rp2[i];
        const unsigned sw0 = g_reg[0x02];
        CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::SourceLevel));
        CHECK_EQ(int(r.refusal), int(raprobe::Refusal::SourceLevel));
        CHECK_EQ(int(r.n), 3);                                 // the idle samples that named it
        CHECK_EQ(rp_nothing_driven(), true);                   // no VCONN, no pin change
        CHECK_EQ(unsigned(g_reg[0x02]), sw0);
        rp_cleanup();
    }
}

void test_ra_probe_a_charger_appearing_mid_probe_switches_vconn_off_at_once() {
    raprobe::Result r;
    // The monitor sees VBUS 50 ms into the CC1 VCONN phase (phase starts 100 ms in): the switch goes off, the CC2 phase never runs.
    rp_world();
    const unsigned sw0 = g_reg[0x02];
    const std::uint32_t t0 = g_ms;
    g_rp_vbus_rise_ms = int(t0) + 150;
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.flags & raprobe::kFlagAborted), int(raprobe::kFlagAborted));
    CHECK_EQ(int(r.flags & raprobe::kFlagRestored), int(raprobe::kFlagRestored));
    CHECK_EQ(int(r.n), 5);                                     // idle x3, then the 2 ms and 10 ms VCONN1 samples
    const std::vector<unsigned> w = sw0_writes();
    CHECK_EQ(w.size() >= 2, true);
    CHECK_EQ(w[0], 0x10u);
    CHECK_EQ(w[1], sw0);                                       // the very next write takes it off
    CHECK_EQ(find_from("W 02=20"), -1);
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(g_ms - t0 < raprobe::total_ms(), true);           // it did not run the rest of the plan
    rp_cleanup();
    // The chip's own VBUS flag does the same when the monitor stays at 0.
    rp_world();
    g_rp_flag_ms = int(g_ms) + 150;
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.flags & raprobe::kFlagAborted), int(raprobe::kFlagAborted));
    CHECK_EQ(find_from("W 02=20"), -1);
    CHECK_EQ(unsigned(g_reg[0x02]) & 0x30u, 0u);
    rp_cleanup();
    // A source that shows its Rp after the first VCONN phase (the settle gap): the CC2 phase is not entered either.
    rp_world();
    g_rp_vbus_rise_ms = int(g_ms) + 215;                       // in the settle gap before the CC2 phase (200..230 ms)
    CHECK_EQ(int(rp_run(r)), 0);
    CHECK_EQ(int(r.flags & raprobe::kFlagAborted), int(raprobe::kFlagAborted));
    CHECK_EQ(find_from("W 02=20"), -1);
    rp_cleanup();
}

void test_ra_probe_reports_a_restore_that_did_not_land() {
    // The bus dies during the CC1 VCONN phase: the restore cannot be written or read back, the flag stays clear.
    raprobe::Result r;
    rp_world();
    g_rp_bus_dies_ms = int(g_ms) + 150;
    CHECK_EQ(int(rp_run(r)), 0);                               // it still returns (no wait on a dead bus)
    CHECK_EQ(int(r.flags & raprobe::kFlagRestored), 0);
    g_i2c_fail = false;
    rp_cleanup();
}

// ---- the pull-down verdict attached to a cable read (fusb302::pull_down): an alone scan that finds no identity runs the probe once ----
// A silent cable on the passive world: both orientations get no answer, then the probe senses the chip's Ra.
void silent_cable_world(int pulldown) {
    rp_world();
    g_cable = Cable{};
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    g_adc.pulldown = pulldown;
    fusb302::set_vbus_source(rp_vbus);
}
void rp_scan_cleanup() {
    fusb302::set_vbus_source(nullptr);
    g_cable = Cable{};
    rp_cleanup();
}
int silent_scan() { fusb302::read_emarker(false, pd::EmarkerMode::Vconn); return int(fusb302::pull_down()); }

void test_silent_cable_alone_reports_where_the_chips_pull_down_is() {
    silent_cable_world(2);
    const unsigned sw0 = g_reg[0x02], sw1 = g_reg[0x03];
    const bool p0 = g_pin[0], p1 = g_pin[1], p2 = g_pin[2];
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));   // nothing read yet
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::Cc2));
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
    CHECK_EQ(usb_has("pull-down probe: verdict=cc2"), true);
    // Everything is back after scan and probe together.
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    CHECK_EQ(g_pin[0], p0);
    CHECK_EQ(g_pin[1], p1);
    CHECK_EQ(g_pin[2], p2);
    CHECK_EQ(sw0_rd(), 0u);
    rp_scan_cleanup();
    silent_cable_world(1);
    CHECK_EQ(silent_scan(), int(raclass::PullDown::Cc1));
    rp_scan_cleanup();
}

void test_a_chipless_cable_and_an_empty_port_get_none_and_a_held_key_is_unclear() {
    silent_cable_world(0);
    CHECK_EQ(silent_scan(), int(raclass::PullDown::None));
    CHECK_EQ(usb_has("pull-down probe: verdict=none"), true);
    rp_scan_cleanup();
    silent_cable_world(0);
    g_adc.bias2 = 1673;                                          // the chipless cable's measured idle level
    CHECK_EQ(silent_scan(), int(raclass::PullDown::None));
    rp_scan_cleanup();
    silent_cable_world(0);
    g_adc.plus_held = true;                                      // the PLUS key's clamp: a collapse with almost no droop
    CHECK_EQ(silent_scan(), int(raclass::PullDown::Unclear));
    rp_scan_cleanup();
}

void test_the_verdict_is_not_probed_when_it_cannot_or_need_not_be_taken() {
    // A cable that answers is not probed, even with a pull-down present.
    silent_cable_world(2);
    g_cable.answers_pd3 = true;
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));
    // The next silent read replaces it, and the read after that (a found cable) clears it again.
    g_cable.answers_pd3 = false;
    CHECK_EQ(silent_scan(), int(raclass::PullDown::Cc2));
    g_cable.answers_pd3 = true;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));
    rp_scan_cleanup();
    // No VBUS source registered: the probe refuses (VBUS unknown) and the verdict stays "not probed".
    silent_cable_world(2);
    fusb302::set_vbus_source(nullptr);
    CHECK_EQ(silent_scan(), int(raclass::PullDown::NotProbed));
    rp_scan_cleanup();
    // VBUS present on the monitor: refused.
    silent_cable_world(2);
    g_rp_vbus_mv = 5000;
    CHECK_EQ(silent_scan(), int(raclass::PullDown::NotProbed));
    CHECK_EQ(usb_has("pull-down probe: refused"), true);
    rp_scan_cleanup();
    // A source attached: the scan keeps Rd and the probe never runs (nothing may drive the live line).
    attached_source_on_cc1();
    fusb302::set_vbus_source(rp_vbus);
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    g_cable.only_pd3_svdm1 = false;
    g_adc.on = true;
    g_adc.pulldown = 2;
    g_rp_vbus_mv = 5000;
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Attached));
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));
    for (unsigned v : sw0_writes(from)) CHECK_EQ(v & 0x01u, 0x01u);   // Rd up in every write
    rp_scan_cleanup();
    clean_up_rd_tests();
}

// ---- FUSB302 error bits (k2/pd/fusb_err.hpp) ----

// A shorted cable: the chip's VCONN switch trips (I_OCP_TEMP latched, STATUS1 OCP). The read stops at once, the driver opens the
// switch, logs it and files the reason with the read; the other orientation never powers VCONN.
void test_vconn_ocp_cuts_the_cable_read() {
    reset_world();
    g_cable.cc = 1;
    g_vconn_fault_st1 = 0x01;                                // STATUS1 OCP while the switch is closed
    const pd::fusberr::Counters before = fusb302::error_counts();
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().fault), int(pd::VconnFault::Ocp));
    CHECK_EQ(int(fusb302::vconn_fault()), int(pd::VconnFault::Ocp));
    CHECK_EQ(int(fusb302::error_counts().vconn_ocp), before.vconn_ocp + 1);
    CHECK_EQ(int(fusb302::error_counts().vconn_ovrtemp), int(before.vconn_ovrtemp));
    CHECK_EQ(usb_fmt_has("[PD] VCONN OCP: VCONN overcurrent, VCONN off\n"), true);
    CHECK_EQ(g_cable.answered, 0);
    CHECK_EQ(g_txfifo.empty(), true);                        // the trip came before the first Discover Identity
    int closes = 0, opened_after = -1;
    const std::vector<unsigned> w = sw0_writes(from);
    for (std::size_t i = 0; i < w.size(); i++) {
        if (w[i] & 0x30) closes++;
        else if (closes == 1 && opened_after < 0) opened_after = int(i);
    }
    CHECK_EQ(closes, 1);                                     // one orientation powered VCONN, never again after the trip
    CHECK_EQ(opened_after >= 0, true);                       // and the trip's write opened the switch
    CHECK_EQ(int(cablefact::classify(false, fusb302::last_cable_read(), fusb302::pull_down())), int(cablefact::Fact::VconnOcp));
    // The next clean read clears the reason.
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(int(fusb302::last_cable_read().fault), int(pd::VconnFault::None));
    CHECK_EQ(int(fusb302::vconn_fault()), int(pd::VconnFault::None));
}

// The die overheats with VCONN on: STATUS1 OVRTEMP names it, whatever else is set.
void test_vconn_overtemp_cuts_the_cable_read() {
    reset_world();
    g_cable.cc = 2;
    g_vconn_fault_st1 = 0x03;                                // OCP and OVRTEMP: overtemp wins
    const pd::fusberr::Counters before = fusb302::error_counts();
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().fault), int(pd::VconnFault::OverTemp));
    CHECK_EQ(int(fusb302::error_counts().vconn_ovrtemp), before.vconn_ovrtemp + 1);
    CHECK_EQ(usb_fmt_has("[PD] VCONN OVRTEMP: PD chip overtemp, VCONN off\n"), true);
    CHECK_EQ(int(cablefact::classify(false, fusb302::last_cable_read(), fusb302::pull_down())), int(cablefact::Fact::ChipHot));
}

// STATUS1 OCP / OVRTEMP with the VCONN switch open trips nothing (no VCONN, nothing to cut).
void test_status1_fault_bits_without_vconn_trip_nothing() {
    passive_attach();
    g_st1_extra = 0x03;
    const pd::fusberr::Counters before = fusb302::error_counts();
    for (int i = 0; i < 20; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::error_counts().vconn_ocp), int(before.vconn_ocp));
    CHECK_EQ(int(fusb302::error_counts().vconn_ovrtemp), int(before.vconn_ovrtemp));
    g_st1_extra = 0;
    end_start_test();
}

// A TX the chip could not send (CC busy: I_COLLISION, neither TXSENT nor RETRYFAIL) counts as a timeout and a collision, and the
// id rule is the timeout's. RX_FULL counts once per rising edge of the STATUS1 reads the service loop makes anyway.
void test_collision_and_rx_full_are_counted() {
    start_attach_to_ready();
    g_auto_txsent = false;
    g_collide_tx = true;
    const pd::fusberr::Counters before = fusb302::error_counts();
    fusb302::sink_set_cap(20000);
    settle_ms(6000);
    fusb302::sink_request({2, 9000, 3000}, true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    const pd::fusberr::Counters after = fusb302::error_counts();
    CHECK_EQ(after.collisions > before.collisions, true);
    CHECK_EQ(after.tx_timeout > before.tx_timeout, true);
    CHECK_EQ(int(after.retry_fail), int(before.retry_fail));
    g_collide_tx = false;
    g_st1_extra = 0x10;                                      // RX FIFO full, seen by several passes
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    g_st1_extra = 0;
    for (int i = 0; i < 2; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::error_counts().rx_full), before.rx_full + 1);
    clean_up_rd_tests();
}

// ---- the fast bus timing's boot check (fusb302_cold.cpp bus_check) ----

int fast_timing_fail_lines() {
    int n = 0;
    for (const auto& s : g_usb) if (s.find("I2C fast timing failed") != std::string::npos) n++;
    return n;
}
void boot_bus_check_world() {
    reset_world();
    i2c::g_speed = i2c::FusbSpeed::Unchecked;
    g_reg[0x01] = 0x91;                                      // DEVICE_ID
    g_reg[0x0A] = 0x55;                                      // a MASK the probe must give back
}

// The bus works at the fast timing: it stays Fast, nothing is logged, MASK is as it was, and the second boot step does not probe again.
void test_bus_check_keeps_the_fast_timing() {
    boot_bus_check_world();
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Fast));
    CHECK_EQ(fast_timing_fail_lines(), 0);
    CHECK_EQ(int(g_reg[0x0A]), 0x55);
    const std::size_t from = g_log.size();
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    for (std::size_t i = from; i < g_log.size(); i++) CHECK_EQ(g_log[i].rfind("W 0A", 0) == 0, false);
    reset_world();
}

// The fast timing does not work on this board (NAK, or a bit reads back wrong): the bus drops to the old timing, logs once and
// the chip's registers are intact afterwards.
void test_bus_check_falls_back_on_a_nak() {
    boot_bus_check_world();
    i2c::g_slow_only_fail = 1;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Slow));
    CHECK_EQ(fast_timing_fail_lines(), 1);
    CHECK_EQ(int(g_reg[0x0A]), 0x55);
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(fast_timing_fail_lines(), 1);                   // once per boot
    reset_world();
}

void test_bus_check_falls_back_on_a_readback_mismatch() {
    boot_bus_check_world();
    i2c::g_slow_only_fail = 2;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Slow));
    CHECK_EQ(fast_timing_fail_lines(), 1);
    CHECK_EQ(int(g_reg[0x0A]), 0x55);
    reset_world();
}

// A chip that is dead at both timings is not a timing fault: no fallback, no line (init() reports the chip).
void test_bus_check_leaves_a_dead_chip_alone() {
    boot_bus_check_world();
    g_i2c_fail = true;
    fusb302::self_power_early(bootmode::Mode::Plain, false);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Fast));
    CHECK_EQ(fast_timing_fail_lines(), 0);
    reset_world();
}

// An I2C NACK reading STATUS1 (Rx::Fail) must not spin all 8 service() passes, update g_st.last_rx_ms
// (poisoning quiet_since), or emit fake TRACE POLL records. Consecutive Rx::Fail bursts recover the
// bus once per cooldown window and step Fast -> Slow once (logging once), resetting on any good read.
void test_service_rx_fail_no_spin_and_nack_recovery() {
    reset_world();
    g_reg[0x01] = 0x91;
    fusb302::init();
    pdtrace::init();
    pdtrace::clear();
    // Establish a clean baseline quiet_since, then advance 500 ms before injecting I2C NACKs.
    fusb302::service();
    g_ms += 500;
    const std::uint32_t quiet_before = fusb302::pd_quiet_ms();
    CHECK_EQ(quiet_before >= 500, true);

    g_i2c_fail = true;
    const unsigned reads_before = i2c::g_read_calls;
    const std::uint32_t ring_before = pdtrace::live_ring().head();
    fusb302::service();
    // Single pass only (1 STATUS1 read when g_st.active_cc == 0), no 8x spin, no poll_gap, quiet_ms preserved.
    CHECK_EQ(i2c::g_read_calls - reads_before, 1u);
    CHECK_EQ(pdtrace::live_ring().head(), ring_before);
    CHECK_EQ(fusb302::pd_quiet_ms(), quiet_before);
    CHECK_EQ(i2c::g_recover_calls, 0u);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Fast));

    // Remaining fails up to threshold - 1 still do not recover.
    for (int i = 1; i < i2c::retry::NackGuard::kThreshold - 1; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 0u);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Fast));

    // Threshold reached: steps Fast -> Slow BEFORE recover(), recovers bus, logs once.
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(i2c::g_recover_calls, 1u);
    CHECK_EQ(int(i2c::g_speed_at_recover), int(i2c::FusbSpeed::Slow));
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Slow));
    auto burst_logs = [] {
        int n = 0;
        for (const auto& s : g_usb) if (s.find("I2C NACK burst: recovered bus") != std::string::npos) n++;
        return n;
    };
    CHECK_EQ(burst_logs(), 1);

    // Rate-limited within cooldown: 20 more fails (< 100 ms) do not re-trigger recover().
    for (int i = 0; i < 20; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 1u);
    CHECK_EQ(burst_logs(), 1);

    // After cooldown elapses, another fail recovers again, without re-logging the Fast->Slow transition.
    g_ms += i2c::retry::NackGuard::kCooldownMs;
    fusb302::service();
    CHECK_EQ(i2c::g_recover_calls, 2u);
    CHECK_EQ(burst_logs(), 1);

    // One successful read resets the consecutive-NACK streak.
    g_i2c_fail = false;
    g_ms += 1;
    fusb302::service();
    g_ms += i2c::retry::NackGuard::kCooldownMs;
    g_i2c_fail = true;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold - 1; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 2u);
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(i2c::g_recover_calls, 3u);
    reset_world();
}

// After i2c::recover() frees the bus, bus_nack_recover() checks POWER for a silent VDD brownout POR
// (POWER=0x01) and restores registers without clobbering active session flags. Only a POR flushes the RX FIFO: a STATUS1 NACK
// never started a FIFO read, so what waits there is a whole frame the chip already acknowledged (an Accept, a PS_RDY).
void test_nack_recovery_restores_por_and_flushes_rx() {
    // 1. Non-POR recovery: POWER stays 0x0F, no POR log, the waiting frame stays in the RX FIFO.
    start_attach_to_ready(1);
    const std::uint8_t sw0_before = g_reg[0x02];
    const std::uint8_t sw1_before = g_reg[0x03];
    CHECK_EQ(g_reg[0x0B], std::uint8_t(0x0F));
    g_rx = {0xE0, 0x61, 0x11};
    g_i2c_fail = true;
    i2c::g_recover_clears_fail = true;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 1u);
    CHECK_EQ(int(i2c::g_speed_at_recover), int(i2c::FusbSpeed::Slow));
    CHECK_EQ(g_rx.size(), std::size_t(3));
    CHECK_EQ(usb_has("POR"), false);
    CHECK_EQ(g_reg[0x02], sw0_before);
    CHECK_EQ(g_reg[0x03], sw1_before);

    // 2. Silent VDD brownout POR (datasheet defaults: POWER=0x01, SWITCHES0=0x03, SWITCHES1=0x20,
    // CONTROL0=0x24 INT_MASK=1, CONTROL1=0x00): recovery restores all registers and active CC/Rd/SW1
    // without clobbering active session flags, and flushes RX FIFO.
    g_reg[0x0B] = 0x01;
    g_reg[0x02] = 0x03;
    g_reg[0x03] = 0x20;
    g_reg[0x06] = 0x24;
    g_reg[0x07] = 0x00;
    g_rx = {0xE0, 0xAA};
    g_ms += i2c::retry::NackGuard::kCooldownMs;
    g_i2c_fail = true;
    i2c::g_recover_clears_fail = true;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 2u);
    CHECK_EQ(g_reg[0x0B], std::uint8_t(0x0F));
    CHECK_EQ(g_reg[0x06], std::uint8_t(0x00));
    CHECK_EQ(g_reg[0x02], sw0_before);
    CHECK_EQ(g_reg[0x03], sw1_before);
    CHECK_EQ(g_rx.empty(), true);
    CHECK_EQ(fusb302::rd_for_run_on(), true);
    CHECK_EQ(usb_has("POWER=0x01 (POR), restored registers"), true);
    fusb302::rd_for_run(false);
    reset_world();
}

// A bus that still answers INTERRUPTA but NACKs STATUS1 is a NACK streak too: the good read of another register must not hide it.
void test_status1_nack_streak_counts_beside_good_reads() {
    start_attach_to_ready(1);
    i2c::g_fail_reg = 0x41;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold; i++) {
        g_ms += 1;
        fusb302::service();
    }
    CHECK_EQ(i2c::g_recover_calls, 1u);
    i2c::g_fail_reg = -1;
    fusb302::rd_for_run(false);
    reset_world();
}

// Every recovery counts in error_counts() (the heartbeat's rec=), also the silent ones after the step-down; the slow timing
// goes back to fast once the bus has read clean for kCleanOks polls.
void test_nack_recovery_counts_and_returns_to_fast() {
    reset_world();
    g_reg[0x01] = 0x91;
    fusb302::init();
    const unsigned rec0 = fusb302::error_counts().bus_recover;
    g_i2c_fail = true;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold; i++) { g_ms += 1; fusb302::service(); }
    g_ms += i2c::retry::NackGuard::kCooldownMs;
    for (int i = 0; i < i2c::retry::NackGuard::kThreshold; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(i2c::g_recover_calls, 2u);
    CHECK_EQ(unsigned(fusb302::error_counts().bus_recover), rec0 + 2);
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Slow));
    g_i2c_fail = false;
    for (int i = 0; i < i2c::retry::NackGuard::kCleanOks - 1; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Slow));
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(int(i2c::fusb_speed()), int(i2c::FusbSpeed::Fast));
    CHECK_EQ(usb_has("fast timing again"), true);
    reset_world();
}

// Every wake that presents the Rd (unit_attach = `pd attach`, rd_for_run = the twin's and START's, reread_start = the wake press) ends in
// the one inline guard: with a load downstream none of them puts an Rd on the line, whichever entry the caller picks.
void test_inline_no_wake_entry_presents_rd() {
    reset_world();
    fusb302::set_inline(true);
    g_log.clear();
    fusb302::unit_attach(false);
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    CHECK_EQ(fusb302::rd_for_run(true), false);
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    CHECK_EQ(fusb302::reread_start(), false);
    CHECK_EQ(fusb302::rd_for_run_on(), false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(sw0_rd()), 0);
    fusb302::set_inline(false);
}

// ---- the cable-alone read retry (k2/pd/emk_retry.hpp) ----

unsigned chip_ops() {   // I2C transactions so far: every read, every register / FIFO write
    unsigned w = 0;
    for (const auto& s : g_log) if (s.rfind("W ", 0) == 0 || s.rfind("FIFO", 0) == 0) w++;
    return i2c::g_read_calls + w;
}

// The main loop around the retry for `ms`: service() each ms, poll() and the paint-time scan_service() as they run; the most chip
// operations one pass made goes to `worst`.
void retry_loop(std::uint32_t ms, unsigned* worst = nullptr) {
    for (std::uint32_t i = 0; i < ms; i++) {
        g_ms++;
        const unsigned before = chip_ops();
        fusb302::service();
        if (worst && chip_ops() - before > *worst) *worst = chip_ops() - before;
        if (g_ms % 20 == 0) fusb302::poll();
        if (g_ms % 10 == 0) fusb302::scan_service(-1);
        if (fusb302::cable_retry_poll() != emk_retry::State::Running) return;
    }
}

void silent_alone_miss() {
    reset_world();
    fusb302::detail::g_st.read_info = {};
    g_cable.answers_pd3 = false;
    g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
}

void check_restored() {
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Off));
    CHECK_EQ(g_reg[0x02], 0x03);   // the pre-retry Rd, no VCONN
    CHECK_EQ(g_reg[0x03], 0x20);   // passive, Auto-CRC off
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(fusb302::detail::g_st.cable_read, false);
}

void test_retry_starts_only_after_an_alone_miss() {
    reset_world();
    fusb302::detail::g_st.read_info = {};
    CHECK_EQ(fusb302::cable_retry_start(), false);           // no read yet
    reset_world();
    g_cable.cc = 1;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), true);
    CHECK_EQ(fusb302::cable_retry_start(), false);           // it read
    silent_alone_miss();
    fusb302::detail::g_st.read_info.fault = pd::VconnFault::Ocp;
    CHECK_EQ(fusb302::cable_retry_start(), false);           // the read tripped VCONN: never again on its own
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Running));
    CHECK_EQ(fusb302::cable_retry_start(), false);           // one at a time
    fusb302::cable_retry_stop();
    check_restored();
}

void test_retry_reads_a_cable_that_makes_contact_without_blocking() {
    for (int cc = 1; cc <= 2; cc++) {
        silent_alone_miss();
        g_cable.cc = cc;
        const unsigned probes = unsigned(std::count_if(g_usb.begin(), g_usb.end(), [](const std::string& s) { return s.find("pull-down probe") != std::string::npos; }));
        const unsigned delays = g_delay_ms_calls;
        CHECK_EQ(fusb302::cable_retry_start(), true);
        unsigned worst = 0;
        retry_loop(3000, &worst);                             // a silent cable: three seconds of asking, the main loop still turning
        CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Running));
        CHECK_EQ(fusb302::cable_retry_tries() > 20, true);    // the fake's silent cable raises no RETRYFAIL: 80 ms a query
        CHECK_EQ(worst <= 6u, true);                          // one slice: a query's TX is the biggest (3 IRQ reads, FIFO, TX_START)
        g_cable.answers_pd3 = true;                           // the wiggle makes contact
        g_cable.answers_pd2 = true;
        retry_loop(1500, &worst);
        CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Found));
        CHECK_EQ(worst <= 11u, true);                         // the answering pass: INTERRUPTA + two frames (GoodCRC, identity)
        CHECK_EQ(g_delay_ms_calls, delays);                   // no delay_ms while stepping
        CHECK_EQ(fusb302::cable_retry_finish(), true);
        CHECK_EQ(fusb302::emarker().valid, true);
        CHECK_EQ(unsigned(fusb302::cable_answered().orientation), unsigned(cc));
        CHECK_EQ(unsigned(fusb302::cable_answered().attempt), 1u);
        CHECK_EQ(int(fusb302::last_cable_read().mode), int(emk_attached::Mode::Alone));
        check_restored();
        CHECK_EQ(unsigned(std::count_if(g_usb.begin(), g_usb.end(), [](const std::string& s) { return s.find("pull-down probe") != std::string::npos; })), probes);   // the probe ran once, after the first miss
        CHECK_EQ(fusb302::cable_retry_finish(), false);
    }
}

void test_retry_stop_restores_the_chip() {
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_running(), false);
    CHECK_EQ(fusb302::cable_retry_start(), true);
    CHECK_EQ(fusb302::cable_retry_running(), true);           // the idle timer reads it: the screen stays awake
    retry_loop(250);
    CHECK_EQ((g_reg[0x02] & 0x30) != 0, true);               // VCONN up between passes
    fusb302::cable_retry_stop();
    check_restored();
    CHECK_EQ(fusb302::cable_retry_running(), false);
    fusb302::cable_retry_stop();                              // idempotent
}

void test_retry_ends_on_vbus_inline_and_a_vconn_fault() {
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    retry_loop(150);
    fusb302::sink_vbus(5000);
    retry_loop(5);
    check_restored();
    fusb302::sink_vbus(0);

    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    retry_loop(150);
    fusb302::set_inline(true);
    retry_loop(5);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Off));
    CHECK_EQ((g_reg[0x02] & 0x30), 0);                      // VCONN off (the inline Rd is the inline path's own)
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(fusb302::detail::g_st.cable_read, false);
    fusb302::set_inline(false);

    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    g_vconn_fault_st1 = 0x01;                                 // the switch trips (OCP)
    retry_loop(400);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Off));
    CHECK_EQ(int(fusb302::last_cable_read().fault) != int(pd::VconnFault::None), true);
    g_vconn_fault_st1 = 0;
    CHECK_EQ(g_pin[0], false);
}

// The ADC's CC levels under the retry's VCONN read like a source: they must not reach the CC recheck, which would take the chip
// and end the retry (HW 2026-12-07: "chip taken by cc_window_recheck" after 33 tries, the page said "Failed to read").
void test_cc_levels_under_the_retry_leave_it_running() {
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    fusb302::detail::g_st.active_cc = 2;                      // the dark attach on the CC2 bias
    for (int i = 0; i < 40; i++) {
        retry_loop(50);
        fusb302::sink_cc(9, 3040);
        (void)fusb302::cable_retry_poll();
    }
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Running));
    fusb302::cable_retry_stop();
    check_restored();
    fusb302::detail::g_st.active_cc = 0;
}

void test_an_unpolled_retry_ends_by_itself() {
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    for (std::uint32_t i = 0; i < emk_retry::kOwnerMs + 5; i++) { g_ms++; fusb302::service(); (void)fusb302::cable_retry_running(); }   // nobody polls (the idle reader is no owner)
    check_restored();

    silent_alone_miss();                                      // also once the answer is in and nobody finishes it
    CHECK_EQ(fusb302::cable_retry_start(), true);
    g_cable.answers_pd3 = g_cable.answers_pd2 = true;
    retry_loop(1500);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Found));
    for (std::uint32_t i = 0; i < emk_retry::kOwnerMs + 5; i++) { g_ms++; fusb302::service(); }
    check_restored();
}

// On hardware an unanswered query ends with RETRYFAIL after a few ms: the retry asks again at once, not after the 80 ms window.
void test_retryfail_ends_a_query_early() {
    silent_alone_miss();
    g_retryfail = true;
    CHECK_EQ(fusb302::cable_retry_start(), true);
    unsigned worst = 0;
    retry_loop(3000, &worst);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Running));
    CHECK_EQ(fusb302::cable_retry_tries() > 250, true);      // ~7 ms a query (5 ms flush wait + the 2 ms look), minus the power-ups
    CHECK_EQ(worst <= 6u, true);
    g_cable.answers_pd3 = g_cable.answers_pd2 = true;
    retry_loop(1000);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Found));
    CHECK_EQ(fusb302::cable_retry_finish(), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    check_restored();
}

void test_any_other_chip_access_ends_the_retry_first() {
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    retry_loop(250);
    CHECK_EQ((g_reg[0x02] & 0x30) != 0, true);
    // A remote one-shot read while the retry holds VCONN: the retry restores before the read takes its snapshot.
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    CHECK_EQ(usb_has("chip taken by"), true);
    check_restored();
}

// ---- the stepped one-shot read (k2/pd/emk_scan.hpp): the blocking read's wire sequence, without the blocking ----

// What the cable and the source see from `from`: register and FIFO writes, CC pin edges.
std::vector<std::string> wire_from(std::size_t from) {
    std::vector<std::string> v;
    for (std::size_t i = from; i < g_log.size(); i++) {
        const std::string& e = g_log[i];
        if (e.rfind("W ", 0) == 0 || e.rfind("FIFO", 0) == 0 || e.rfind("PC1", 0) == 0 || e.rfind("PIN", 0) == 0) v.push_back(e);
    }
    return v;
}

// The read's log lines from `from`, the times masked ("after 8 ms" -> "after # ms").
std::vector<std::string> emk_lines_from(std::size_t from) {
    std::vector<std::string> v;
    for (std::size_t i = from; i < g_usb.size(); i++) {
        std::string e = g_usb[i];
        if (e.rfind("[EM", 0) != 0) continue;
        if (const std::size_t c = e.find("cable_acks="); c != std::string::npos) e.erase(c + 11);   // a counter since boot
        const std::size_t a = e.find("after ");
        if (a != std::string::npos) {
            std::size_t b = a + 6;
            while (b < e.size() && e[b] >= '0' && e[b] <= '9') b++;
            e.replace(a + 6, b - (a + 6), "#");
        }
        v.push_back(e);
    }
    return v;
}

struct ScanRun {
    bool found = false;
    std::vector<std::string> wire, lines;
    std::uint32_t ms = 0;
    unsigned delays = 0;   // delay_ms calls while stepping (the stepped run only)
    unsigned worst = 0;    // the most chip operations in one service() pass (the stepped run only)
    std::uint8_t acks = 0;
    int mode = 0;
    bool answered = false;
    unsigned orient = 0, attempt = 0;
    bool em_valid = false;
};

void scan_result(ScanRun& r, std::size_t from, std::size_t ufrom, std::uint32_t t0) {
    r.wire = wire_from(from);
    r.lines = emk_lines_from(ufrom);
    r.ms = g_ms - t0;
    r.acks = fusb302::last_cable_read().acks;
    r.mode = int(fusb302::last_cable_read().mode);
    r.answered = fusb302::cable_answered().valid();
    r.orient = fusb302::cable_answered().orientation;
    r.attempt = fusb302::cable_answered().attempt;
    r.em_valid = fusb302::emarker().valid;
}

ScanRun blocking_scan(void (*setup)(), bool full) {
    setup();
    ScanRun r;
    const std::size_t from = g_log.size(), ufrom = g_usb.size();
    const std::uint32_t t0 = g_ms;
    r.found = full ? fusb302::cable_scan_full(false) : fusb302::read_emarker(false, pd::EmarkerMode::Vconn);
    scan_result(r, from, ufrom, t0);
    return r;
}

// The main loop around the stepped read: service() each ms, poll() and the paint-time scan_service() as they run.
ScanRun stepped_scan(void (*setup)(), bool full) {
    setup();
    ScanRun r;
    const std::size_t from = g_log.size(), ufrom = g_usb.size();
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::cable_scan_start(full), true);
    const unsigned delays = g_delay_ms_calls;
    for (int i = 0; i < 5000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) {
        g_ms++;
        const unsigned before = chip_ops();
        fusb302::service();
        if (chip_ops() - before > r.worst) r.worst = chip_ops() - before;
        if (g_ms % 20 == 0) fusb302::poll();
        if (g_ms % 10 == 0) fusb302::scan_service(-1);
    }
    r.delays = g_delay_ms_calls - delays;
    CHECK_EQ(int(fusb302::cable_scan_poll()), int(emk_scan::State::Done));
    r.found = fusb302::cable_scan_finish();
    CHECK_EQ(int(fusb302::cable_scan_poll()), int(emk_scan::State::Off));
    scan_result(r, from, ufrom, t0);
    return r;
}

void check_same_scan(const char* name, void (*setup)(), bool full, void (*cleanup)() = nullptr) {
    const ScanRun b = blocking_scan(setup, full);
    if (cleanup) cleanup();
    const ScanRun s = stepped_scan(setup, full);
    if (cleanup) cleanup();
    if (s.wire != b.wire || s.lines != b.lines) {
        std::printf("  %s: stepped differs from blocking\n", name);
        const std::size_t n = std::max(s.wire.size(), b.wire.size());
        for (std::size_t i = 0; i < n; i++) {
            const std::string x = i < b.wire.size() ? b.wire[i] : "-", y = i < s.wire.size() ? s.wire[i] : "-";
            if (x != y) { std::printf("    wire %zu: blocking '%s' stepped '%s'\n", i, x.c_str(), y.c_str()); break; }
        }
        const std::size_t m = std::max(s.lines.size(), b.lines.size());
        for (std::size_t i = 0; i < m; i++) {
            const std::string x = i < b.lines.size() ? b.lines[i] : "-", y = i < s.lines.size() ? s.lines[i] : "-";
            if (x != y) { std::printf("    log %zu: blocking '%s' stepped '%s'\n", i, x.c_str(), y.c_str()); break; }
        }
    }
    CHECK_EQ(s.wire == b.wire, true);
    CHECK_EQ(s.lines == b.lines, true);
    CHECK_EQ(s.found, b.found);
    CHECK_EQ(unsigned(s.acks), unsigned(b.acks));
    CHECK_EQ(s.mode, b.mode);
    CHECK_EQ(s.answered, b.answered);
    CHECK_EQ(s.orient, b.orient);
    CHECK_EQ(s.attempt, b.attempt);
    CHECK_EQ(s.em_valid, b.em_valid);
    CHECK_EQ(s.delays, 0u);                                     // no blocking wait while stepping
    CHECK_EQ(s.worst <= 14u, true);                              // one short slice a pass
    CHECK_EQ(s.ms + 20u >= b.ms && s.ms <= b.ms + 20u, true);    // the same waits
    std::printf("  %s: found=%d blocking %u ms, stepped %u ms, worst pass %u chip ops\n", name, int(s.found), unsigned(b.ms),
                unsigned(s.ms), s.worst);
}

void setup_alone_cc1() { reset_world(); g_cable.cc = 1; }
void setup_alone_cc2() { reset_world(); g_cable.cc = 2; }
void setup_alone_silent() { reset_world(); g_cable.answers_pd3 = g_cable.answers_pd2 = false; }
void setup_alone_silent_retryfail() { setup_alone_silent(); g_retryfail = true; }
void setup_alone_fallback() { reset_world(); g_cable.cc = 1; g_cable.only_pd3_svdm1 = true; }
void setup_alone_tbt() { reset_world(); tbt_cable(); }
void setup_wake_rp() { reset_world(); fusb302::init(); fusb302::sink_cc(6, 2728); g_reg[0x40] = 0x02; g_cable.cc = 1; }
void setup_wake_floating() { reset_world(); fusb302::init(); fusb302::sink_cc(6, 1680); g_reg[0x40] = 0x00; g_cable.cc = 1; }
void setup_attached_cable() { attached_source_on_cc1(); }
void setup_attached_none() { attached_source_on_cc1(); g_cable.cc = 2; g_retryfail = true; }   // the hardware case: no cable answers on the live line
void setup_attached_ack_only() { attached_source_on_cc1(); g_cable.only_pd3_svdm1 = false; g_cable.ack_only = true; }
void setup_attached_hard_reset() { attached_source_on_cc1(); g_cable.only_pd3_svdm1 = false; g_reg[0x3E] = 0x01; }
void cleanup_attached() { g_reg[0x3E] = 0; g_retryfail = false; clean_up_rd_tests(); }

void test_stepped_scan_matches_the_blocking_scan() {
    check_same_scan("alone cc1", setup_alone_cc1, false);
    check_same_scan("alone cc2", setup_alone_cc2, false);
    check_same_scan("alone silent", setup_alone_silent, false);
    check_same_scan("alone silent retryfail", setup_alone_silent_retryfail, false, [] { g_retryfail = false; });
    check_same_scan("alone fallback re-ask", setup_alone_fallback, false);
    check_same_scan("alone tbt full", setup_alone_tbt, true);
    check_same_scan("wake-sniff rp", setup_wake_rp, false);
    check_same_scan("wake-sniff floating", setup_wake_floating, false);
    check_same_scan("attached cable", setup_attached_cable, true, cleanup_attached);
    check_same_scan("attached no cable", setup_attached_none, true, cleanup_attached);
    check_same_scan("attached ack only", setup_attached_ack_only, true, cleanup_attached);
    check_same_scan("attached hard reset", setup_attached_hard_reset, true, cleanup_attached);
}

// The stepped read's alone miss: the pull-down probe after it steps from service() too (it held the loop ~360 ms after the scan):
// the same wire, log and verdict as the blocking read, no delay_ms, a few chip operations a pass. Another chip user ends it
// first, everything put back, the verdict unclear.
void test_stepped_read_steps_the_alone_miss_probe() {
    silent_cable_world(2);
    std::size_t from = g_log.size(), ufrom = g_usb.size();
    std::uint32_t t0 = g_ms;
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);
    const std::vector<std::string> bw = wire_from(from), bl = emk_lines_from(ufrom);
    const std::uint32_t bms = g_ms - t0;
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::Cc2));
    rp_scan_cleanup();

    silent_cable_world(2);
    const unsigned sw0 = g_reg[0x02], sw1 = g_reg[0x03];
    const bool p0 = g_pin[0], p1 = g_pin[1], p2 = g_pin[2];
    from = g_log.size();
    ufrom = g_usb.size();
    t0 = g_ms;
    const unsigned delays = g_delay_ms_calls;
    unsigned worst = 0;
    const auto pass = [&] {
        g_ms++;
        const unsigned before = chip_ops();
        fusb302::service();
        if (chip_ops() - before > worst) worst = chip_ops() - before;
        if (g_ms % 20 == 0) fusb302::poll();
        if (g_ms % 10 == 0) fusb302::scan_service(-1);
    };
    CHECK_EQ(fusb302::cable_scan_start(false), true);
    for (int i = 0; i < 5000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) pass();
    CHECK_EQ(fusb302::cable_scan_finish(), false);
    CHECK_EQ(fusb302::ra_probe_running(), true);                  // the verdict is not in yet: the read is not over
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));
    for (int i = 0; i < 2000 && fusb302::ra_probe_running(); i++) pass();
    CHECK_EQ(fusb302::ra_probe_running(), false);
    CHECK_EQ(g_delay_ms_calls - delays, 0u);
    CHECK_EQ(worst <= 12u, true);
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::Cc2));
    const std::vector<std::string> sw = wire_from(from), sl = emk_lines_from(ufrom);
    CHECK_EQ(sw == bw, true);
    CHECK_EQ(sl == bl, true);
    const std::uint32_t sms = g_ms - t0;
    CHECK_EQ(sms + 20u >= bms && sms <= bms + 20u, true);
    std::printf("  alone miss + probe: blocking %u ms, stepped %u ms, worst pass %u chip ops\n", unsigned(bms), unsigned(sms), worst);
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    CHECK_EQ(g_pin[0], p0);
    CHECK_EQ(g_pin[1], p1);
    CHECK_EQ(g_pin[2], p2);
    rp_scan_cleanup();

    silent_cable_world(2);   // a foreign chip access mid-probe (the remote's blocking probe): put back first, unclear
    CHECK_EQ(fusb302::cable_scan_start(false), true);
    for (int i = 0; i < 5000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) pass();
    CHECK_EQ(fusb302::cable_scan_finish(), false);
    for (int i = 0; i < 150; i++) pass();                          // into the VCONN1 phase
    CHECK_EQ((g_reg[0x02] & 0x30) != 0, true);
    raprobe::Result r;
    CHECK_EQ(int(rp_run(r)), int(raprobe::Refusal::None));
    CHECK_EQ(usb_has("pull-down probe: ended early, chip taken by"), true);
    CHECK_EQ(usb_has("pull-down probe: verdict=unclear"), true);
    CHECK_EQ(int(r.n), 9);                                       // the foreign probe ran whole
    CHECK_EQ(fusb302::ra_probe_running(), false);
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    CHECK_EQ(g_pin[0], p0);
    CHECK_EQ(g_pin[1], p1);
    CHECK_EQ(g_pin[2], p2);
    rp_scan_cleanup();
}

// The Link page's presence pulse steps too (it blocked ~410 ms every 3 s): the probe plus an 80 ms tail with nothing driven, the
// verdict only at the end, no delay_ms. Read cable takes the chip from a pulse in flight (put back, the check unclear).
void test_presence_pulse_steps() {
    silent_cable_world(2);
    const unsigned sw0 = g_reg[0x02], sw1 = g_reg[0x03];
    const bool p0 = g_pin[0], p1 = g_pin[1], p2 = g_pin[2];
    const unsigned delays = g_delay_ms_calls;
    const std::uint32_t t0 = g_ms;
    unsigned worst = 0;
    CHECK_EQ(fusb302::presence_start(), true);
    CHECK_EQ(int(fusb302::presence_verdict()), int(raclass::PullDown::NotProbed));   // nothing yet
    for (int i = 0; i < 2000 && fusb302::ra_probe_running(); i++) {
        g_ms++;
        const unsigned before = chip_ops();
        fusb302::service();
        if (chip_ops() - before > worst) worst = chip_ops() - before;
    }
    CHECK_EQ(fusb302::ra_probe_running(), false);
    CHECK_EQ(int(fusb302::presence_verdict()), int(raclass::PullDown::Cc2));
    CHECK_EQ(g_delay_ms_calls - delays, 0u);
    CHECK_EQ(worst <= 12u, true);
    CHECK_EQ(g_ms - t0 >= raprobe::total_ms() + 80u && g_ms - t0 <= raprobe::total_ms() + 100u, true);
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::NotProbed));   // quiet: the read's own fact is left alone
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    CHECK_EQ(g_pin[0], p0);
    CHECK_EQ(g_pin[1], p1);
    CHECK_EQ(g_pin[2], p2);
    rp_scan_cleanup();

    silent_cable_world(2);
    CHECK_EQ(fusb302::presence_start(), true);
    for (int i = 0; i < 150; i++) { g_ms++; fusb302::service(); }
    CHECK_EQ((g_reg[0x02] & 0x30) != 0, true);                   // VCONN of the pulse
    CHECK_EQ(fusb302::cable_scan_start(false), true);            // Read cable wins
    CHECK_EQ(int(fusb302::presence_verdict()), int(raclass::PullDown::Unclear));
    for (int i = 0; i < 5000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) { g_ms++; fusb302::service(); }
    CHECK_EQ(fusb302::cable_scan_finish(), false);
    for (int i = 0; i < 2000 && fusb302::ra_probe_running(); i++) { g_ms++; fusb302::service(); }
    CHECK_EQ(int(fusb302::pull_down()), int(raclass::PullDown::Cc2));
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(unsigned(g_reg[0x03]), sw1);
    rp_scan_cleanup();
}

void test_stepped_scan_refusals_and_the_retry() {
    reset_world();
    fusb302::set_inline(true);
    CHECK_EQ(fusb302::cable_scan_start(true), false);            // inline: refused as the blocking read
    CHECK_EQ(usb_has("Refused: inline"), true);
    fusb302::set_inline(false);
    CHECK_EQ(int(fusb302::cable_scan_poll()), int(emk_scan::State::Off));
    // The Link page's retry holds VCONN: Read cable ends it first, then reads.
    silent_alone_miss();
    CHECK_EQ(fusb302::cable_retry_start(), true);
    retry_loop(150);
    g_cable.answers_pd3 = g_cable.answers_pd2 = true;
    CHECK_EQ(fusb302::cable_scan_start(false), true);
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Off));
    CHECK_EQ(fusb302::cable_scan_start(false), false);           // one at a time
    CHECK_EQ(fusb302::cable_retry_start(), false);
    for (int i = 0; i < 2000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) { g_ms++; fusb302::service(); }
    CHECK_EQ(fusb302::cable_scan_finish(), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    check_restored();
}

static void test_direct_retry_attached_keeps_rd_and_hr_arms_sniff() {
    // 1. Direct retry in attached mode keeps Rd on active CC, reads cable without dropping VBUS/contract.
    start_attach_to_ready(1);
    g_cable.answers_pd3 = g_cable.answers_pd2 = true;
    CHECK_EQ(fusb302::cable_retry_start(true), true);
    CHECK_EQ((g_reg[0x02] & 0x03u) != 0, true);   // Rd kept on active CC1
    for (int i = 0; i < 400 && fusb302::cable_retry_poll() == emk_retry::State::Running; i++) {
        g_ms++;
        fusb302::service();
    }
    CHECK_EQ(int(fusb302::cable_retry_poll()), int(emk_retry::State::Found));
    CHECK_EQ(fusb302::cable_retry_finish(), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));

    // 2. sink_hard_reset(false) re-arms forced attach-sniff on the post-reset re-attach so SOP' is caught even if caps precede it later.
    g_cable.answers_pd3 = false;
    g_txfifo.clear();
    CHECK_EQ(fusb302::sink_hard_reset(false), true);
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(auto_crc(), false);   // attach-sniff held Auto-CRC off after tool Hard Reset
    // Source sends SOP' Discover Identity (0xC0 SOP', header msgType=15 num_do=1) before caps -> decoded cleanly.
    push_frame(0xC0, std::uint16_t(0x110Fu | (2u << 6)), {0xFF008001u});
    // Cable reply (ACK Discover Identity with PD3 passive VDOs)
    push_frame(0xC0, std::uint16_t(0x510Fu | (2u << 6)), {0xFF008041u, 0x18002E87u, 0x00000000u, 0x11082068u, 0x00000000u});
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(fusb302::physical_cable().observed, true);
    end_start_test();
}

void test_any_other_chip_access_ends_the_stepped_scan() {
    reset_world();
    g_cable.answers_pd3 = g_cable.answers_pd2 = false;
    CHECK_EQ(fusb302::cable_scan_start(true), true);
    for (int i = 0; i < 150; i++) { g_ms++; fusb302::service(); }
    CHECK_EQ((g_reg[0x02] & 0x30) != 0, true);                   // VCONN up between passes
    CHECK_EQ(fusb302::read_emarker(false, pd::EmarkerMode::Vconn), false);   // a foreign access (a blocking read): the scan restores first
    CHECK_EQ(usb_has("[EMK] scan: interrupted by"), true);
    CHECK_EQ(fusb302::cable_retry_running(), false);              // the taker has the chip
    CHECK_EQ(fusb302::cable_scan_finish(), false);
    check_restored();
}

// A PD transmit (a PPS keep-alive, here a raw SOP' frame) lands mid-read: the read restores, waits until the link is quiet, then
// starts over and still reads the cable. A fourth take ends it with the reason (3 restarts) and the chip restored.
static emk_scan::State run_scan_ms(std::uint32_t ms, int take_at = -1) {
    emk_scan::State st = emk_scan::State::Running;
    const std::array<std::uint8_t, 10> tokens = {0x12, 0x12, 0x1B, 0x1B, 0x82, 0x43, 0x01, 0xFF, 0x14, 0xFE};
    for (std::uint32_t i = 0; i < ms && st == emk_scan::State::Running; i++) {
        g_ms++;
        fusb302::service();
        if (int(i) == take_at) fusb302::send_sop_prime_frame(tokens);
        if (g_ms % 20 == 0) { fusb302::poll(); st = fusb302::cable_scan_poll(); }
    }
    return st;
}
void test_a_transmit_mid_read_restarts_it() {
    setup_attached_cable();
    CHECK_EQ(fusb302::cable_scan_start(true), true);
    CHECK_EQ(int(run_scan_ms(3000, 50)), int(emk_scan::State::Done));   // the take at 50 ms, then the restart reads the cable
    CHECK_EQ(usb_has("[EMK] scan: interrupted by"), true);
    CHECK_EQ(usb_has("[EMK] scan: restart 1 of 3 after"), true);
    CHECK_EQ(fusb302::cable_scan_finish(), true);
    CHECK_EQ(fusb302::emarker().valid, true);
    CHECK_EQ(int(fusb302::cable_scan_cut()), int(emk_scan::Cut::None));
    CHECK_EQ(fusb302::detail::g_st.cable_read, false);
    cleanup_attached();

    setup_attached_cable();
    CHECK_EQ(fusb302::cable_scan_start(true), true);
    emk_scan::State st = emk_scan::State::Running;
    for (int k = 0; k < 5 && st == emk_scan::State::Running; k++) {   // taken 40 ms into every start
        while (!fusb302::cable_retry_running() && st == emk_scan::State::Running) st = run_scan_ms(1);
        if (st == emk_scan::State::Running) st = run_scan_ms(60, 40);
        while (fusb302::cable_retry_running() && st == emk_scan::State::Running) st = run_scan_ms(1);
    }
    while (st == emk_scan::State::Running) st = run_scan_ms(20);
    CHECK_EQ(int(st), int(emk_scan::State::Off));
    CHECK_EQ(usb_has("[EMK] scan: restart 3 of 3 after"), true);
    CHECK_EQ(usb_has("[EMK] scan: gave up after 3 restarts, interrupted by"), true);
    CHECK_EQ(int(fusb302::cable_scan_cut()), int(emk_scan::Cut::Interrupted));
    CHECK_EQ(fusb302::cable_scan_finish(), false);
    CHECK_EQ(fusb302::cable_retry_running(), false);
    CHECK_EQ(fusb302::detail::g_st.cable_read, false);
    cleanup_attached();
}

// The attached miss's CC cycle: both switches open for the gap while the main loop turns, then the path back and the attach
// sniff armed, as cc_open() + arm_attach_sniff() left it.
void test_cc_cycle_gap_does_not_block() {
    attached_source_on_cc1();
    const std::size_t from = g_log.size();
    CHECK_EQ(fusb302::cable_gap_start(300), true);
    CHECK_EQ(g_pin[1], false);
    CHECK_EQ(g_pin[2], false);
    CHECK_EQ(fusb302::cable_gap_running(), true);
    CHECK_EQ(fusb302::cable_gap_start(300), false);
    CHECK_EQ(fusb302::cable_scan_start(true), false);
    const unsigned delays = g_delay_ms_calls;
    const std::uint32_t t0 = g_ms;
    while (fusb302::cable_gap_running() && g_ms - t0 < 1000) {
        g_ms++;
        fusb302::service();
        if (g_ms % 20 == 0) fusb302::poll();
    }
    CHECK_EQ(g_ms - t0, 300u);
    CHECK_EQ(g_delay_ms_calls, delays);
    CHECK_EQ(g_pin[1], true);
    CHECK_EQ(g_pin[2], true);
    const std::vector<std::string> w = wire_from(from);
    CHECK_EQ(w.size() >= 4u, true);
    if (w.size() >= 4u) {   // the switches open, nothing else until the gap's end
        CHECK_EQ(w[0] == "PC14=0", true);
        CHECK_EQ(w[1] == "PC15=0", true);
        CHECK_EQ(w[2] == "PC14=1", true);
        CHECK_EQ(w[3] == "PC15=1", true);
    }
    CHECK_EQ(usb_has("[PD] CC open 300 ms"), true);
    cleanup_attached();
}

// Runs the main loop until the rescan is over; how long that took.
unsigned rescan_out(unsigned limit = 1000) {
    const std::uint32_t t0 = g_ms;
    while (fusb302::rescan_running() && g_ms - t0 < limit) {
        g_ms++;
        fusb302::service();
        fusb302::scan_continue();
        if (g_ms % 20 == 0) fusb302::poll();
    }
    return g_ms - t0;
}

// The rescan's CC cycle runs from the main loop (opening Trigger held the loop 450 ms, 48 V K2, 2026-12-23): both switches open at the
// call, closed 300 ms later, 150 ms of settle, and nothing else on the chip in between: what the charger sees is the blocking plan's.
void test_rescan_does_not_block() {
    attached_source_on_cc1();
    const std::size_t from = g_log.size();
    const unsigned delays = g_delay_ms_calls;
    const std::uint32_t t0 = g_ms;
    fusb302::rescan();
    CHECK_EQ(g_ms - t0 <= 1u, true);
    CHECK_EQ(fusb302::rescan_running(), true);
    CHECK_EQ(fusb302::cable_gap_running(), false);    // the e-marker read's gap is another one
    CHECK_EQ(g_pin[1] || g_pin[2], false);
    unsigned open = 0;
    while (!g_pin[1] && open < 1000) { g_ms++; open++; fusb302::service(); if (g_ms % 20 == 0) fusb302::poll(); }
    CHECK_EQ(open >= 300u && open <= 303u, true);
    CHECK_EQ(g_pin[2], true);
    fusb302::rescan();                                // a second press does not start it again
    const unsigned settle = rescan_out();
    CHECK_EQ(settle >= 150u && settle <= 152u, true);
    CHECK_EQ(g_delay_ms_calls, delays);
    const std::vector<std::string> w = wire_from(from);
    CHECK_EQ(w.size() >= 4u, true);
    if (w.size() >= 4u) {
        CHECK_EQ(w[0] == "PC14=0", true);
        CHECK_EQ(w[1] == "PC15=0", true);
        CHECK_EQ(w[2] == "PC14=1", true);
        CHECK_EQ(w[3] == "PC15=1", true);
    }
    cleanup_attached();
}

// Anyone who takes the chip in the middle gets it after the whole cycle, as after the blocking one: the open is never cut short.
void test_rescan_is_never_cut_short() {
    attached_source_on_cc1();
    const std::uint32_t t0 = g_ms;
    fusb302::rescan();
    for (int i = 0; i < 100; i++) { g_ms++; fusb302::service(); }
    CHECK_EQ(g_pin[1], false);
    const std::size_t from = g_log.size();
    fusb302::cc_detach();                             // writes SWITCHES0
    CHECK_EQ(fusb302::rescan_running(), false);
    CHECK_EQ(g_ms - t0 >= 450u, true);
    const std::vector<std::string> w = wire_from(from);
    CHECK_EQ(!w.empty() && w[0] == "PC14=1", true);   // the path back before the taker's first write
    cleanup_attached();
}

// ---- `pd detach` (fusb302::cmd_detach): the Rd and the CC path off and held until a run or `pd attach` takes the Rd ----

unsigned sw0_pdwn() { return g_reg[0x02] & 0x03u; }
bool path_open() { return !g_pin[0] && !g_pin[1] && !g_pin[2]; }   // PC13 (Ra), PC14, PC15 all low
// Nothing from the K2 on the wire since the logs were cleared: no frame in the FIFO, no TX_START, no Hard Reset (CONTROL3 bit 6).
bool sent_nothing() {
    for (const auto& e : g_log) {
        if (e.rfind("FIFO", 0) == 0 || e.rfind("W 06=01", 0) == 0) return false;
        if (e.rfind("W 09=", 0) == 0 && (std::stoul(e.substr(5), nullptr, 16) & 0x40u)) return false;
    }
    return g_txfifo.empty();
}
// `pd attach` from passive to a held 5 V, then a fixed 20 V request (Accept, PS_RDY).
void cmd_attach_20v() {
    g_reg[0x40] = 0x20;
    fusb302::sink_cc(1600, 1600);                     // the source's Rp is back on the levels, 5 V on the output
    fusb302::sink_vbus(5000);
    g_usb.clear();
    fusb302::unit_attach(false);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::service();
    push_frame(0xE0, std::uint16_t(0x2001 | (2u << 6)), {0x0801912Cu, 0x0006412Cu});   // fixed 5 V 3 A, fixed 20 V 3 A
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    fusb302::sink_set_cap(36000);
    for (int i = 0; i < 300; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_request({2, 20000, 3000}, true)), int(pd::Err::Ok));
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 3), {});
    push_frame(0xE0, ctl_msg(6, 4), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().mv), 20000);
    fusb302::sink_vbus(20000);
}
void cmd_world_20v() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    cmd_attach_20v();
}
// The main loop's pass with everything that could put the Rd back: the source's Rp still on the chip, its CC levels as a
// sleeping port shows them (the idle wake's cue), VBUS dark (the attach scan's and the wake's cue). Every step is checked.
void cmd_stays_off(int seconds) {
    bool off = true;
    for (int i = 0; i < seconds * 50; i++) {
        g_ms += 20;
        fusb302::sink_cc(3100, 3100);
        fusb302::sink_vbus(0);
        fusb302::scan_service(0);
        fusb302::attach_scan();
        fusb302::poll();
        fusb302::service();
        off = off && sw0_pdwn() == 0 && path_open() && fusb302::active_cc() == 0 && fusb302::cmd_detached();
    }
    CHECK_EQ(off, true);
}
void cmd_end_case() {
    if (fusb302::cmd_detached()) fusb302::rd_for_run(true);
    end_start_test();
}

void test_cmd_detach_from_20v_opens_the_line_sends_nothing_and_holds() {
    cmd_world_20v();
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    g_ms += 7;
    const std::uint32_t t = g_ms;
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    CHECK_EQ(fusb302::cmd_detached(), true);
    CHECK_EQ(fusb302::cmd_detached_ms() >= t && fusb302::cmd_detached_ms() <= t + 1, true);
    CHECK_EQ(path_open(), true);
    CHECK_EQ(sw0_pdwn(), 0u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Idle));
    CHECK_EQ(fusb302::sink_status().held, false);
    CHECK_EQ(usb_has("detach by command at"), true);
    cmd_stays_off(120);                  // past the Rd hold, the 30 s linger and any detach-gap expiry
    fusb302::sink_release();             // nothing is left to release
    cmd_stays_off(2);
    CHECK_EQ(sent_nothing(), true);      // no Request, no keep-alive, no Hard Reset
    cmd_end_case();
}

// Detached by command there is no Rd and no path to cycle: a rescan (the Trigger page opening) does nothing, at once.
void test_rescan_after_cmd_detach_does_nothing() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    g_log.clear(); g_usb.clear();
    const std::uint32_t t0 = g_ms;
    const unsigned delays = g_delay_ms_calls;
    fusb302::rescan();
    CHECK_EQ(fusb302::rescan_running(), false);
    CHECK_EQ(g_ms, t0);
    CHECK_EQ(g_delay_ms_calls, delays);
    CHECK_EQ(g_log.empty(), true);
    CHECK_EQ(path_open(), true);
    CHECK_EQ(usb_has("refused: detached by command"), true);
    cmd_stays_off(2);
    cmd_end_case();
}

// `pd detach` inside a rescan's open: the line stays open from there, no pulse of the path between.
void test_cmd_detach_ends_a_rescan() {
    cmd_world_20v();
    fusb302::rescan();
    for (int i = 0; i < 100; i++) { g_ms++; fusb302::service(); }
    g_log.clear();
    const std::uint32_t t0 = g_ms;
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    CHECK_EQ(g_ms - t0 < 20u, true);
    CHECK_EQ(find_from("PC14=1"), -1);
    CHECK_EQ(find_from("PC15=1"), -1);
    CHECK_EQ(fusb302::rescan_running(), false);
    cmd_stays_off(2);
    cmd_end_case();
}

void test_cmd_detach_twice_says_already_and_keeps_the_time() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    const std::uint32_t at = fusb302::cmd_detached_ms();
    g_ms += 5000;
    pd::CmdDetachFacts busy{};
    busy.busy = true;                    // already detached is answered first: there is nothing left to protect
    CHECK_EQ(int(fusb302::cmd_detach(busy)), int(pd::CmdDetach::Already));
    CHECK_EQ(fusb302::cmd_detached_ms(), at);
    CHECK_EQ(path_open(), true);
    cmd_end_case();
}

void check_refused(pd::CmdDetachFacts f, pd::CmdDetach want) {
    const unsigned sw0 = g_reg[0x02];
    const bool pins[3] = {g_pin[0], g_pin[1], g_pin[2]};
    const auto state = fusb302::sink_status().state;
    g_log.clear(); g_txfifo.clear();
    CHECK_EQ(int(fusb302::cmd_detach(f)), int(want));
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(unsigned(g_reg[0x02]), sw0);
    CHECK_EQ(g_pin[0] == pins[0] && g_pin[1] == pins[1] && g_pin[2] == pins[2], true);
    CHECK_EQ(int(fusb302::sink_status().state), int(state));
    CHECK_EQ(sent_nothing(), true);
}

void test_cmd_detach_refusals_change_nothing() {
    cmd_world_20v();
    pd::CmdDetachFacts f{};
    f.inline_link = true;
    check_refused(f, pd::CmdDetach::Inline);
    f = {}; f.busy = true;
    check_refused(f, pd::CmdDetach::Busy);
    f = {}; f.self_powered = true;
    check_refused(f, pd::CmdDetach::SelfPowered);
    f = {}; f.pinned = true;
    check_refused(f, pd::CmdDetach::Pinned);
    end_start_test();

    cmd_world_20v();                                 // the driver's own facts: a re-read on the wire
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), true);
    check_refused({}, pd::CmdDetach::Busy);
    fusb302::reread_abort();
    end_start_test();

    cmd_world_20v();                                 // and a boot / lab pinned Rd
    CHECK_EQ(fusb302::debug_pin(1), true);
    check_refused({}, pd::CmdDetach::Pinned);
    fusb302::debug_pin(0);
    end_start_test();

    attach_inline();                                 // and an inline K2
    check_refused({}, pd::CmdDetach::Inline);
    end_inline_case();
}

void test_pd_attach_after_cmd_detach_puts_one_rd_back_and_negotiates() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    cmd_stays_off(5);
    g_line_mv_cc[0] = 100; g_line_mv_cc[1] = 1600;   // the source's Rp is on CC2 now (the plug turned): the scan names it
    g_log.clear(); g_usb.clear();
    cmd_attach_20v();                                // the whole flow again: caps, 5 V, 20 V
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(usb_has("detach ended at"), true);
    CHECK_EQ(g_pin[1] && g_pin[2], true);
    CHECK_EQ(int(fusb302::active_cc()), 2);
    bool both = false;                               // never Rd on both lines: the Debug Accessory signature
    for (const auto& e : g_log)
        if (e.rfind("W 02=", 0) == 0) both = both || (std::stoul(e.substr(5), nullptr, 16) & 3u) == 3u;
    CHECK_EQ(both, false);
    end_start_test();
}

void test_pd_attach_after_cmd_detach_without_an_rp_keeps_the_line() {
    cmd_world_20v();
    const unsigned line = fusb302::active_cc();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    g_reg[0x40] = 0x00;                              // no Rp to be seen (a port that toggles, a source asleep)
    g_log.clear();
    fusb302::unit_attach(false);
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(int(fusb302::active_cc()), int(line));
    CHECK_EQ(sw0_pdwn(), line == 1 ? 0x01u : 0x02u);
    end_start_test();
}

// An EPR contract: 28 V capable list, EPR_Mode Enter, the EPR list, held with keep-alives; detach sends nothing and they stop.
void test_cmd_detach_from_epr_stops_the_keepalive() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    g_auto_txsent = true;
    fusb302::unit_attach(false);
    fusb302::sink_set_cap(36000);
    g_reg[0x40] = 0x20;
    g_usb.clear();
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::service();
    unsigned id = 0;
    auto run = [](unsigned ms) { for (unsigned i = 0; i < ms; i++) { g_ms += 1; fusb302::service(); } };
    auto msg = [&](unsigned type, const std::vector<std::uint32_t>& d, bool ext = false) {
        push_frame(0xE0, std::uint16_t((ext ? 0x8000u : 0u) | 0x0100u | type | (2u << 6) | ((id++ & 7u) << 9) | (unsigned(d.size()) << 12)), d);
        run(30);
    };
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0881912Cu});   // fixed 5 V 3 A, EPR capable
    id = 1;
    run(30);
    msg(3, {});                                   // Accept
    msg(6, {});                                   // PS_RDY
    for (int i = 0; i < 300; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_request({0, 0, 0}, true)), int(pd::Err::Ok));   // enter EPR and read the list
    run(30);
    msg(10, {2u << 24});                          // EPR_Mode Enter Acknowledged
    msg(10, {3u << 24});                          // EPR_Mode Enter Succeeded
    // EPR_Source_Capabilities, one chunk: data size 4 (fixed 5 V)
    msg(0x11, {std::uint32_t(0x8004u) | (0x912Cu << 16), 0x00000881u}, true);
    msg(3, {});
    msg(6, {});
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::sink_status().epr_mode, true);
    g_log.clear(); g_txfifo.clear();
    run(1000);
    CHECK_EQ(sent_nothing(), false);              // the premise: an EPR sink talks on a quiet contract
    g_log.clear(); g_txfifo.clear();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    CHECK_EQ(fusb302::sink_status().epr_mode, false);
    cmd_stays_off(10);
    CHECK_EQ(sent_nothing(), true);
    g_auto_txsent = false;
    cmd_end_case();
}

// What gives a CC path back elsewhere (a run's end, `stop`, PD Spec's detach gap) gives nothing back here.
void test_cmd_detach_survives_the_releases_that_close_a_detach_gap() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    fusb302::rd_for_run(false);
    fusb302::sink_release();
    CHECK_EQ(path_open(), true);
    fusb302::rd_gap_begin(100);
    fusb302::rd_gap_end();
    CHECK_EQ(path_open(), true);
    CHECK_EQ(sw0_pdwn(), 0u);
    fusb302::unit_detach();
    cmd_stays_off(15);                 // past a unit gap's own expiry
    cmd_end_case();
}

void test_cmd_detach_refuses_lone_reads_and_a_run_ends_it() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    CHECK_EQ(fusb302::reread_start(pd::kRereadGetCap), false);   // the UI's wake, the link-reset recovery, `pd-reread`
    CHECK_EQ(fusb302::identify_start(), false);
    CHECK_EQ(fusb302::read_emarker(), false);
    CHECK_EQ(fusb302::debug_pin(1), false);
    pd::ListenFacts lf{};
    CHECK_EQ(int(fusb302::listen_start(5, 0, lf)), int(pd::ListenRefusal::Busy));
    CHECK_EQ(usb_has("refused: detached by command"), true);
    cmd_stays_off(2);
    CHECK_EQ(sent_nothing(), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);    // a run takes the Rd: the detach is over
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(g_pin[1] && g_pin[2], true);
    CHECK_EQ(sw0_pdwn() != 0, true);
    end_start_test();
}

// ---- `pd detach` against the attach's auto read (the real core/survey.cpp) -------------------------------------------------
// core/survey.cpp's two neighbours, neither part of these cases.
namespace k2::rescan { bool active() { return false; } }
// The main loop's PD half: 10 ms passes, nothing blocking the auto read.
void svy_loop(unsigned ms) {
    for (unsigned i = 0; i < ms; i += 10) {
        g_ms += 10;
        fusb302::poll();
        fusb302::service();
        survey::poll(false, pd::SvWhy::None);
    }
}
template <class F> bool svy_until(F done, unsigned ms) {
    for (unsigned i = 0; i < ms && !done(); i += 10) svy_loop(10);
    return done();
}
// `pd attach` to a held 5 V on an EPR-capable PD3 source that GoodCRCs all the K2 says and answers none of its questions.
void svy_attach() {
    g_reg[0x40] = 0x20;
    fusb302::sink_cc(1600, 1600);
    fusb302::sink_vbus(5000);
    g_usb.clear();
    fusb302::unit_attach(false);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    fusb302::service();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x0881912Cu});   // fixed 5 V 3 A, EPR capable
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
}
void svy_world() {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));   // the survey forgets the case before this one
    survey::poll(false, pd::SvWhy::None);
    g_src.gcrc_rx = true;
    svy_attach();
}
// Detach now; nothing of the read survives it, nothing is sent in the 10 s that follow (or in the 2 s before a quick re-attach,
// inside AutoRead's kAutoLostMs), and the next attach is read again.
void svy_detach_and_reattach(unsigned off_ms) {
    g_log.clear(); g_txfifo.clear(); g_usb.clear();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    CHECK_EQ(fusb302::reread_status().state == pd::RereadState::Running, false);
    fusb302::sink_cc(3100, 3100);
    fusb302::sink_vbus(0);
    svy_loop(off_ms);
    CHECK_EQ(survey::running(), false);
    CHECK_EQ(survey::auto_due(), false);
    CHECK_EQ(survey::state().got() + survey::state().silent() + survey::state().planned(), 0u);
    CHECK_EQ(path_open(), true);
    CHECK_EQ(sent_nothing(), true);
    CHECK_EQ(usb_has("[SURVEY] auto read:"), false);
    svy_attach();                                  // `pd attach` ends the detach
    CHECK_EQ(fusb302::cmd_detached(), false);
    g_log.clear(); g_txfifo.clear();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    CHECK_EQ(usb_has("[SURVEY] auto read:"), true);
    svy_loop(100);
    CHECK_EQ(sent_nothing(), false);
}

void test_cmd_detach_ends_the_auto_read_before_it_starts() {
    svy_world();
    svy_loop(300);                                 // the contract is held, the read owed (kAutoSettleMs not over)
    CHECK_EQ(survey::auto_due(), true);
    svy_detach_and_reattach(2000);
    cmd_end_case();
}

void test_cmd_detach_ends_the_auto_read_before_its_first_message() {
    svy_world();
    g_txfifo.clear();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    CHECK_EQ(g_txfifo.empty(), true);
    svy_detach_and_reattach(10000);
    cmd_end_case();
}

void test_cmd_detach_ends_the_auto_read_waiting_for_an_answer() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    g_txfifo.clear();
    CHECK_EQ(svy_until([] { return !g_txfifo.empty(); }, 500), true);
    CHECK_EQ(survey::running(), true);
    CHECK_EQ(fusb302::reread_status().state == pd::RereadState::Running, true);
    svy_detach_and_reattach(2000);                 // a quick re-attach: the cut read must not count against this one
    CHECK_EQ(usb_has("[SURVEY] wire started"), true);
    cmd_end_case();
}

// An earlier cut of a running read (AutoRead skips a contract that comes back within kAutoLostMs): `pd detach` clears that too.
void test_cmd_detach_forgets_a_read_the_link_cut_before_it() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    const std::uint32_t before = fusb302::session();
    CHECK_EQ(fusb302::cc_detach(), true);           // the link is gone with a new session while the read runs: AutoRead marks it lost
    svy_loop(20);
    CHECK_EQ(fusb302::session() != before, true);
    CHECK_EQ(survey::running(), false);
    svy_detach_and_reattach(500);
    cmd_end_case();
}

void test_cmd_detach_ends_the_auto_read_between_epr_chunks() {
    svy_world();
    CHECK_EQ(svy_until([] { return fusb302::sink_status().epr_info != pd::EprInfo::None; }, 20000), true);   // the wire questions timed out
    svy_loop(20);
    // EPR_Source_Capabilities chunk 0 of a 32-byte list: the K2 asks for chunk 1.
    g_txfifo.clear();
    push_frame(0xE0, std::uint16_t(0x8000u | 0x0100u | 0x11u | (2u << 6) | (3u << 9) | (7u << 12)),
               {0x912C8020u, 0x912C0881u, 0x912C0002u, 0x912C0002u, 0x912C0002u, 0x912C0002u, 0x00000002u});
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(g_txfifo.empty(), false);             // the premise: the chunk request went out
    CHECK_EQ(survey::running(), true);
    push_frame(0xE0, std::uint16_t(0x8000u | 0x0100u | 0x11u | (2u << 6) | (4u << 9) | (2u << 12)), {0x00028820u, 0x00000000u});   // chunk 1 lands unread
    svy_detach_and_reattach(10000);
    cmd_end_case();
}

// The source answers nothing, so there is no SVID to ask Discover Modes about: never sent, so never "no answer" (QA 2026-12-24).
void test_the_survey_counts_no_answer_only_for_what_it_sent() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] done"); }, 30000), true);
    CHECK_EQ(usb_has("[SURVEY] done: 1 got, 0 not supported, 5 no answer, 1 blocked"), true);   // the caps held; ID, SVIDs, Ext, Mfr, EPR; Modes
    cmd_end_case();
}

void test_cmd_detach_still_refuses_what_the_user_or_host_started() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] done"); }, 30000), true);   // the auto read has been and gone
    svy_loop(3000);
    CHECK_EQ(fusb302::reread_start(pd::kRereadDefault), true);                  // `pd-reread`
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Busy));
    CHECK_EQ(fusb302::reread_status().state == pd::RereadState::Running, true);
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(path_open(), false);
    CHECK_EQ(svy_until([] { return fusb302::reread_status().state != pd::RereadState::Running; }, 20000), true);
    svy_loop(100);
    // A Refresh's survey (the user's press) runs the same questions on the same sequencer: still refused.
    survey::on_refresh(rescan::Result::Asked, false);
    g_usb.clear();
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6) | (5u << 9)), {0x0881912Cu});   // its Get_Source_Cap answered, and Requested again
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 6), {});
    push_frame(0xE0, ctl_msg(6, 7), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Busy));
    CHECK_EQ(survey::running(), true);
    CHECK_EQ(path_open(), false);
    cmd_end_case();
}

// A charger test on the read attach (hardware 2026-12-24, UGREEN 65W): its unit gap is too short for the driver to see a detach, so the
// attach session stays, and a cancel leaves the run's 5 V contract on it. The gap forgets what the source said: the view goes with it, and
// once the run is over the contract it left is read again.
void svy_test_loop(unsigned ms) {
    for (unsigned i = 0; i < ms; i += 10) {
        g_ms += 10;
        fusb302::poll();
        fusb302::service();
        survey::poll(true, pd::SvWhy::ChargerTest);
    }
}
void svy_unit() {
    fusb302::unit_detach();
    svy_test_loop(100);
    svy_attach();
    svy_test_loop(1500);
}
void test_a_charger_test_forgets_the_read_and_a_cancel_reads_it_again() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    g_txfifo.clear();
    CHECK_EQ(svy_until([] { return !g_txfifo.empty(); }, 500), true);
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(16, 3), {});          // Not_Supported to Discover Identity
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] done"); }, 30000), true);
    CHECK_EQ(int(survey::state().entry(pd::SvField::Identity).state), int(pd::SvState::NotSupported));
    const std::uint32_t session = fusb302::session();
    svy_unit();
    CHECK_EQ(fusb302::session(), session);         // the premise: no new attach session
    CHECK_EQ(int(survey::state().entry(pd::SvField::Identity).state), int(pd::SvState::NotAsked));
    CHECK_EQ(int(survey::state().entry(pd::SvField::CapsExt).state), int(pd::SvState::NotAsked));
    g_usb.clear(); g_txfifo.clear(); g_log.clear();
    svy_test_loop(3000);
    CHECK_EQ(usb_has("[SURVEY] auto read:"), false);   // never beside the run
    CHECK_EQ(sent_nothing(), true);
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] done"); }, 30000), true);
    g_usb.clear();
    svy_loop(20000);
    CHECK_EQ(usb_has("[SURVEY] auto read:"), false);   // once
    cmd_end_case();
}
// The run ends with the link not ours to ask (a device came inline, another tool): nothing is sent until it is free.
void test_the_read_after_a_charger_test_waits_for_a_free_link() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] done"); }, 30000), true);
    svy_unit();
    g_usb.clear(); g_txfifo.clear(); g_log.clear();
    for (int i = 0; i < 500; i++) { g_ms += 10; fusb302::poll(); fusb302::service(); survey::poll(false, pd::SvWhy::Inline); }
    CHECK_EQ(usb_has("[SURVEY] auto read:"), false);
    CHECK_EQ(sent_nothing(), true);
    cmd_end_case();
}
// START in the middle of the read: the fields left open were not refused and not unanswered, the test took the line.
void test_a_read_cut_by_start_does_not_say_no_answer() {
    svy_world();
    CHECK_EQ(svy_until([] { return usb_has("[SURVEY] wire started"); }, 3000), true);
    CHECK_EQ(survey::cancel_for_start(), true);
    CHECK_EQ(survey::state().silent() + survey::state().refused(), 0u);
    CHECK_EQ(int(survey::state().entry(pd::SvField::Identity).why), int(pd::SvWhy::ChargerTest));
    CHECK_EQ(survey::running(), false);
    cmd_end_case();
}

// Hardware 2026-12-30 (UGREEN 65W, a ThinkPad plugged in behind a K2 detached by `pd detach`): 5 V, then 20 V, inline by the load 0.7 s
// later, and no PD message in the 370 s until `pd attach`. The path now closes on the latch, never on levels, and only to listen.
void test_a_detached_k2_listens_behind_a_far_sink_and_opens_again() {
    cmd_world_20v();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    cmd_stays_off(5);
    g_log.clear(); g_usb.clear(); g_txfifo.clear();
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100; i++) {                                  // the laptop's 20 V and its Rd's level: no evidence
        g_ms += 20;
        fusb302::sink_vbus(i < 16 ? 5000 : 20090);
        fusb302::sink_cc(1670, 580);
        fusb302::poll();
        fusb302::service();
    }
    CHECK_EQ(path_open(), true);
    g_log.clear();
    fusb302::set_inline(true, true);                                 // the load
    for (int i = 0; i < 50 && fusb302::active_cc() == 0; i++) {
        g_ms += 20;
        fusb302::sink_vbus(20090);
        fusb302::poll();
        fusb302::service();
    }
    CHECK_EQ(g_pin[1] && g_pin[2] && !g_pin[0], true);
    CHECK_EQ(fusb302::active_cc() != 0, true);
    CHECK_EQ(find_from("W 02=00") >= 0 && find_from("W 02=00") < find_from("PC14=1"), true);   // no Rd behind the switches as they close
    CHECK_EQ(find_from("PC13=1"), -1);
    CHECK_EQ(fusb302::cmd_detached(), true);
    push_frame(0xE0, 0x41A1, kA120m45w);                             // the charger offers again, the laptop asks
    push_frame(0xE0, kLaptopAck, {});
    push_frame(0xE0, 0x1082, {0x43851545u});
    push_frame(0xE0, 0x0121, {});
    push_frame(0xE0, 0x03A3, {});
    push_frame(0xE0, 0x0241, {});
    push_frame(0xE0, 0x05A6, {});
    bool quiet = true;
    for (int i = 0; i < 1500; i++) {
        g_ms += 20;
        fusb302::sink_vbus(20090);
        fusb302::poll();
        fusb302::service();
        quiet = quiet && sw0_pdwn() == 0 && !auto_crc_on() && !path_open();
    }
    CHECK_EQ(quiet, true);
    CHECK_EQ(fusb302::contract().valid, true);
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(sent_nothing(), true);
    for (const std::string& s : g_log)                               // never an Rd or VCONN, not for one write
        if (s.rfind("W 02=", 0) == 0) CHECK_EQ(int(std::stoul(s.substr(5), nullptr, 16) & 0x33u), 0);
    CHECK_EQ(fusb302::rd_for_run(true), false);                      // still refused inline
    CHECK_EQ(fusb302::cmd_detached(), true);
    g_reg[0x40] = 0x00;                                              // the laptop is unplugged, the charger's output goes off
    fusb302::set_inline(false);
    for (int i = 0; i < 80; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(path_open(), true);
    g_reg[0x40] = 0x20;
    cmd_stays_off(10);                                               // the detach holds as before
    CHECK_EQ(sent_nothing(), true);
    cmd_attach_20v();                                                // and `pd attach` ends it
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));   // the held 20 V does not reach the next test
    cmd_end_case();
    fusb302::init();                                                 // a boot counts Requests from 0 on both sides; the statics here do not
    fusb302::detail::rebase_far_sink();
}

void test_cmd_detach_refuses_a_read_cable_in_steps() {
    svy_world();
    CHECK_EQ(fusb302::cable_scan_start(true), true);
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Busy));
    CHECK_EQ(path_open(), false);
    for (int i = 0; i < 3000 && fusb302::cable_scan_poll() == emk_scan::State::Running; i++) { g_ms += 1; fusb302::service(); }
    (void)fusb302::cable_scan_finish();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    cmd_end_case();
}

// ---- the port's cable (core/port_cable.hpp, `pd attach --cable`) ----
constexpr std::uint8_t kEprByte = std::uint8_t(emrec::kEprId + 1);
void port_poll() { port_cable::poll(g_ms, false); }
void port_loop(unsigned ms) {
    for (unsigned i = 0; i < ms; i += 10) {
        g_ms += 10;
        fusb302::poll();
        fusb302::service();
        port_poll();
    }
}
// A charger straight into the top plug: its Rp on both lines, about 0.33 V left of it on CC1 under our Ra.
void port_direct_plug() {
    g_rd_model = true;
    g_lvl_nord[0] = g_lvl_nord[1] = 3300;
    g_lvl_rd[0] = g_lvl_rd[1] = 1640;
    g_lvl_ra1 = 330;
    g_reg[0x40] = 0x21;
}
void port_world() {
    reset_world();
    port_cable::clear();
    emk_spoof::disarm();
    fusb302::init();
    fusb302::set_proactive_discover(false);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    port_direct_plug();
    fusb302::sink_cc(1600, 1600);
    fusb302::sink_vbus(5000);
    g_usb.clear();
    fusb302::unit_attach(false);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
}
// What Remote::pd_attach does with the cable byte (Remote is not built for the host).
pd::Err port_attach(std::uint8_t want, std::uint16_t seq = 0, const emrec::Record* saved = nullptr) {
    if (const pd::Err e = port_cable::check(want); e != pd::Err::Ok) return e;
    if (port_cable::differs({want, seq})) {
        const pd::CmdDetach d = fusb302::cmd_detach({});
        CHECK_EQ(d == pd::CmdDetach::Done || d == pd::CmdDetach::Already, true);
        const std::uint32_t at = fusb302::cmd_detached_ms() + pd::kRdHoldMs;
        CHECK_EQ(saved != nullptr ? port_cable::change_saved(seq, *saved, {}, at) : port_cable::change(want, at), true);
    }
    port_poll();
    if (!port_cable::pending() && fusb302::cmd_detached()) {
        CHECK_EQ(port_cable::present(), true);
        fusb302::unit_attach(false);
    }
    return pd::Err::Ok;
}
void port_end() {
    port_cable::clear();
    emk_spoof::disarm();
    fusb302::ra_set(false);
    fusb302::set_force_line(0);
    g_rd_model = false;
    cmd_end_case();
}
// The charger's list after the attach, and its yes to the K2's 5 V Request: a 5 A list, as one that saw the cable offers.
void port_contract() {
    push_frame(0xE0, std::uint16_t(0x1001 | (2u << 6)), {0x088191F4u});   // fixed 5 V 5 A, EPR capable
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    push_frame(0xE0, ctl_msg(3, 1), {});
    push_frame(0xE0, ctl_msg(6, 2), {});
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
}
void check_presented() {
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(fusb302::ra_port(), true);
    CHECK_EQ(g_pin[0] && g_pin[1] && g_pin[2], true);   // the Ra and both switches
    CHECK_EQ(sw0_pdwn(), 2u);                           // Rd on CC2 alone
    CHECK_EQ(int(port_cable::shown()), int(kEprByte));
}

void test_port_cable_on_an_attached_port_detaches_waits_and_attaches_with_the_ra_first() {
    port_world();
    CHECK_EQ(int(port_cable::shown()), 0);
    g_log.clear();
    CHECK_EQ(int(port_attach(kEprByte)), int(pd::Err::Ok));
    const std::uint32_t at = fusb302::cmd_detached_ms();
    CHECK_EQ(port_cable::pending(), true);
    CHECK_EQ(fusb302::cmd_detached(), true);
    CHECK_EQ(path_open(), true);                        // nothing on the CC lines
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(emk_spoof::active(), true);
    while (g_ms < at + pd::kRdHoldMs - 20) port_loop(10);
    CHECK_EQ(path_open(), true);                        // the whole detach gap
    g_log.clear();
    port_loop(100);
    CHECK_EQ(port_cable::pending(), false);
    check_presented();
    CHECK_EQ(fusb302::active_cc(), 2);
    const int pc13 = find_from("PC13=1");
    int rd = -1;
    for (std::size_t i = 0; i < g_log.size() && rd < 0; i++)
        if (g_log[i].rfind("W 02=", 0) == 0 && (std::stoi(g_log[i].substr(5), nullptr, 16) & 3) != 0) rd = int(i);
    CHECK_EQ(pc13 >= 0 && rd > pc13, true);             // the Ra is there before the Rd
    for (const auto& e : g_log)
        if (e.rfind("W 02=", 0) == 0) CHECK_EQ((std::stoi(e.substr(5), nullptr, 16) & 3) != 3, true);   // never Rd on both
    // The contract comes up under the Ra, and the K2's own read of the charger runs on it.
    port_contract();
    CHECK_EQ((g_reg[0x03] & 0x04) != 0, true);          // Auto-CRC
    g_usb.clear(); g_txfifo.clear();
    for (int i = 0; i < 300 && !usb_has("[SURVEY] wire started"); i++) { port_loop(10); survey::poll(false, pd::SvWhy::None); }
    CHECK_EQ(usb_has("[SURVEY] wire started"), true);
    for (int i = 0; i < 100; i++) { port_loop(10); survey::poll(false, pd::SvWhy::None); }
    CHECK_EQ(g_txfifo.empty(), false);
    check_presented();
    port_end();
}

void test_port_cable_stays_over_detach_and_attach_and_over_a_source_cut() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    check_presented();
    // `pd detach`: Ra, Rd and switches go together, the identity stays armed.
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    port_cable::cancel();
    CHECK_EQ(path_open(), true);
    CHECK_EQ(fusb302::ra_active(), false);
    fusb302::sink_cc(3100, 3100);
    fusb302::sink_vbus(0);
    port_loop(3000);
    CHECK_EQ(path_open(), true);
    CHECK_EQ(emk_spoof::active(), true);
    CHECK_EQ(int(port_cable::shown()), int(kEprByte));
    // A plain attach, then the same cable asked again: no second detach.
    fusb302::sink_cc(1600, 1600);
    fusb302::sink_vbus(5000);
    CHECK_EQ(int(port_attach(kEprByte)), int(pd::Err::Ok));
    CHECK_EQ(port_cable::pending(), false);
    port_loop(500);
    check_presented();
    CHECK_EQ(port_cable::differs({kEprByte}), false);
    // The charger lets VBUS and CC go (a re-balance): the Ra stays with the port.
    fusb302::sink_vbus(0);
    g_lvl_nord[0] = g_lvl_nord[1] = 0;
    g_lvl_rd[0] = g_lvl_rd[1] = 0;
    g_lvl_ra1 = 0;
    fusb302::sink_cc(0, 0);
    port_loop(3000);
    CHECK_EQ(fusb302::active_cc(), 0);                  // the driver saw the detach
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(port_cable::holds(), true);
    // The charger comes back: the same attach, the Ra already there.
    port_direct_plug();
    fusb302::sink_cc(1600, 1600);
    fusb302::sink_vbus(5000);
    g_usb.clear();
    for (int i = 0; i < 300 && !usb_has("Active CC detected"); i++) port_loop(20);
    CHECK_EQ(fusb302::active_cc(), 2);
    check_presented();
    port_end();
}

void test_port_cable_none_disarms_and_attaches_without_the_ra() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    CHECK_EQ(int(port_attach(0)), int(pd::Err::Ok));
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(int(port_cable::shown()), 0);
    CHECK_EQ(port_cable::pending(), true);
    fusb302::sink_vbus(5000);
    port_loop(2000);
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(port_cable::differs({0}), false);
    port_end();
}

void test_port_cable_leaves_a_spoof_the_user_armed() {
    port_world();
    CHECK_EQ(int(emk_spoof::arm(emrec::builtin_cable(emrec::kXiaomi6aId))), int(emk_spoof::Err::Ok));
    CHECK_EQ(int(port_cable::shown()), int(emrec::kXiaomi6aId + 1));
    CHECK_EQ(int(port_attach(kEprByte)), int(pd::Err::SpoofArmed));
    CHECK_EQ(int(port_attach(0)), int(pd::Err::SpoofArmed));
    CHECK_EQ(fusb302::cmd_detached(), false);           // refused before anything changed
    CHECK_EQ(emk_spoof::matches(emrec::builtin_cable(emrec::kXiaomi6aId)), true);
    emrec::Record own = emrec::builtin_cable(emrec::kEprId);
    const std::array<std::uint32_t, 5> v{emrec::vdo(own, 0), emrec::vdo(own, 1), emrec::vdo(own, 2), 0x1234, emrec::vdo(own, 4)};
    own = emrec::make(v, 2, "mine");
    CHECK_EQ(int(emk_spoof::arm(own)), int(emk_spoof::Err::Ok));
    CHECK_EQ(int(port_cable::shown()), int(port_cable::kOther));
    port_end();
}

// A saved clone goes on the port as a built-in does: the Ra before the Rd, kept over `pd detach`, its library id telling two apart.
void test_port_cable_saved_puts_the_ra_on() {
    port_world();
    const emrec::Record own = emrec::builtin_cable(emrec::kLenovoId), other = emrec::builtin_cable(emrec::kOnePlusId);
    CHECK_EQ(int(port_attach(port_cable::kSaved, 1, &own)), int(pd::Err::Ok));
    fusb302::sink_vbus(5000);
    port_loop(2000);
    CHECK_EQ(fusb302::cmd_detached(), false);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(g_pin[0], true);
    CHECK_EQ(port_cable::holds(), true);
    CHECK_EQ(emk_spoof::matches(own), true);
    CHECK_EQ(int(port_cable::shown()), int(port_cable::kOther));   // the status byte: not a built-in
    CHECK_EQ(int(port_cable::saved_seq()), 1);                     // its library id goes beside that byte
    CHECK_EQ(port_cable::differs({port_cable::kSaved, 1}), false);
    CHECK_EQ(port_cable::differs({port_cable::kSaved, 2}), true);
    CHECK_EQ(port_cable::differs({kEprByte}), true);
    CHECK_EQ(int(port_attach(port_cable::kSaved, 2, &other)), int(pd::Err::Ok));
    CHECK_EQ(emk_spoof::matches(other), true);
    CHECK_EQ(int(port_cable::saved_seq()), 2);
    CHECK_EQ(int(port_attach(0)), int(pd::Err::Ok));
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(int(port_cable::saved_seq()), 0);
    CHECK_EQ(int(port_attach(kEprByte)), int(pd::Err::Ok));
    CHECK_EQ(int(port_cable::saved_seq()), 0);                     // a built-in has no library id
    CHECK_EQ(int(port_attach(port_cable::kSaved, 1, &own)), int(pd::Err::Ok));
    const std::array<std::uint32_t, 5> v{emrec::vdo(own, 0), emrec::vdo(own, 1), emrec::vdo(own, 2), 0x1234, emrec::vdo(own, 4)};
    CHECK_EQ(int(emk_spoof::arm(emrec::make(v, 2, "mine"))), int(emk_spoof::Err::Ok));   // `emarker spoof` over it: nobody's saved clone
    CHECK_EQ(int(port_cable::shown()), int(port_cable::kOther));
    CHECK_EQ(int(port_cable::saved_seq()), 0);
    port_end();
}

// An arm from elsewhere (`emarker spoof`) keeps refusing a saved cable too.
void test_port_cable_saved_leaves_a_spoof_the_user_armed() {
    port_world();
    const emrec::Record own = emrec::builtin_cable(emrec::kLenovoId);
    CHECK_EQ(int(emk_spoof::arm(own)), int(emk_spoof::Err::Ok));
    CHECK_EQ(int(port_attach(port_cable::kSaved, 1, &own)), int(pd::Err::SpoofArmed));
    CHECK_EQ(fusb302::ra_active(), false);
    port_end();
}

// Seen on hardware 2026-12-22: a port cable set for an earlier charger stayed armed after it left, and a source plugged in later
// through a one-wire cable put its Rp on our own Ra: no attach until `stop`. Two ways out, both logged.
void port_levels(int cc1, int cc2, int vbus, unsigned ms) {
    for (unsigned i = 0; i < ms; i += 10) {
        fusb302::sink_cc(cc1, cc2);
        fusb302::sink_vbus(vbus);
        port_loop(10);
    }
}
void port_charger_leaves() {
    g_lvl_nord[0] = g_lvl_nord[1] = 0;
    g_lvl_rd[0] = g_lvl_rd[1] = 0;
    g_lvl_ra1 = 0;
}
void test_port_cable_is_dropped_on_a_port_left_empty() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    port_levels(330, 1600, 5000, 2000);                 // the direct charger: CC1 read alive under the Ra
    g_usb.clear();
    port_charger_leaves();
    port_levels(0, 0, 0, 20000);
    CHECK_EQ(port_cable::holds(), true);                // a replug or a charger's power cycle keeps it
    port_levels(0, 0, 0, 15000);
    CHECK_EQ(usb_has("[PD] port cable 2 dropped: port empty"), true);
    CHECK_EQ(port_cable::holds(), false);
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    port_end();
}
void test_port_cable_stays_over_a_long_pd_detach() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    g_usb.clear();
    port_charger_leaves();
    port_levels(0, 0, 0, 120000);
    CHECK_EQ(usb_has("dropped"), false);
    CHECK_EQ(port_cable::holds(), true);
    port_end();
}
void test_port_cable_is_dropped_when_a_source_sits_behind_its_ra() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    port_levels(330, 1600, 5000, 2000);                 // the direct charger: CC1 read alive under the Ra
    port_charger_leaves();
    port_levels(0, 0, 0, 3000);
    g_usb.clear();
    g_lvl_nord[0] = 3300;                               // a one-wire cable's source: Rp on our Ra, nothing on the Rd line
    g_lvl_ra1 = 330;
    port_levels(330, 6, 0, 1000);
    CHECK_EQ(port_cable::holds(), true);                // a plug going in touches one line first
    port_levels(330, 6, 0, 3000);
    CHECK_EQ(usb_has("[PD] port cable 2 dropped: source on Ra"), true);
    CHECK_EQ(port_cable::holds(), false);
    CHECK_EQ(fusb302::ra_active(), false);
    port_end();
}

void test_port_cable_is_dropped_on_a_one_wire_cable() {
    port_world();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    g_lvl_nord[1] = 6;                                  // the source's one wire is on CC1
    g_lvl_rd[1] = 0;
    fusb302::sink_cc(330, 6);
    fusb302::sink_vbus(0);
    g_ms += pd::kRdHoldMs;
    CHECK_EQ(int(port_attach(kEprByte)), int(pd::Err::Ok));
    CHECK_EQ(fusb302::ra_active(), true);
    g_usb.clear();
    port_loop(1500);
    CHECK_EQ(usb_has("[PD] port cable 2 dropped: one-wire"), true);
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(g_pin[0], false);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(int(port_cable::shown()), 0);
    port_end();
}

// ---- A whole attach's traffic, and the vendor question (k2/pd/vendor_auth.hpp) in it ------------------------------------------
struct Charger {
    std::vector<std::uint32_t> pdos;
    std::vector<std::uint32_t> identity, svids;   // the ACKs' words after the header; empty = Not_Supported
    std::uint32_t moto_word = 0;                  // the rating it answers Motorola's query with
    bool hard_resets = false;                     // its answer to that query is a Hard Reset
    unsigned id = 0;
    std::size_t seen = 0;
};
Charger g_chg;
void chg_send(unsigned type, const std::vector<std::uint32_t>& w) {
    push_frame(0xE0, std::uint16_t(0x0100 | type | (2u << 6) | ((g_chg.id++ & 7u) << 9) | (unsigned(w.size()) << 12)), w);
}
// The charger's answers to what the K2 sent since the last call.
void chg_step() {
    for (; g_chg.seen < g_rec.tx.size(); g_chg.seen++) {
        const std::vector<std::uint8_t> f = g_rec.tx[g_chg.seen].second;
        if (f.size() < 7 || f[0] != 0x12 || f[3] != 0x13) continue;   // SOP only
        const unsigned type = f[5] & 0x1F, n = (f[6] >> 4) & 7;
        const std::uint32_t w = n ? f[7] | (f[8] << 8) | (f[9] << 16) | (std::uint32_t(f[10]) << 24) : 0;
        const auto vdm = [](std::uint32_t head, std::vector<std::uint32_t> v) { v.insert(v.begin(), head); chg_send(0x0F, v); };
        if (n && type == 2) { chg_send(3, {}); chg_send(6, {}); }                          // Request: Accept, PS_RDY
        else if (!n && type == 7) chg_send(1, g_chg.pdos);                                 // Get_Source_Cap
        else if (n && type == 0x0F && (w & 0xFFFF001Fu) == 0xFF000001u && !g_chg.identity.empty()) vdm(0xFF00A041u, g_chg.identity);
        else if (n && type == 0x0F && (w & 0xFFFF001Fu) == 0xFF000002u && !g_chg.svids.empty()) vdm(0xFF00A042u, g_chg.svids);
        else if (n && w == 0x22B80101u && g_chg.hard_resets) g_reg[0x3E] |= 0x01;          // I_HARDRST
        else if (n && w == 0x22B80101u && g_chg.moto_word) vdm(0x22B80201u, {0x4D4F544Fu, g_chg.moto_word});
        else if (type != 1 || (f[6] & 0x80)) chg_send(16, {});                             // Not_Supported, GoodCRC aside
    }
}
void chg_loop(unsigned ms, bool test = false, pd::SvWhy why = pd::SvWhy::None) {
    for (unsigned i = 0; i < ms; i += 2) {
        g_ms += 2;
        fusb302::poll();
        fusb302::service();
        g_reg[0x3E] = 0x00;
        chg_step();
        if (i % 10 == 0) survey::poll(test, why);
    }
}
void chg_attach() {
    g_reg[0x40] = 0x20;
    fusb302::sink_cc(1600, 1600);
    fusb302::sink_vbus(5000);
    fusb302::unit_attach(false);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    chg_send(1, g_chg.pdos);
}
void chg_world(Charger c) {
    reset_world();
    fusb302::init();
    fusb302::set_proactive_discover(true);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); }
    for (int i = 0; i < 2; i++) { survey::poll(false, pd::SvWhy::None); g_ms += pd::VendorOnce::kUnplugMs; }   // no memory of the case before
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    survey::poll(false, pd::SvWhy::None);
    g_src.gcrc_rx = true;
    g_chg = std::move(c);
    g_rec = {true, {}};
    g_usb.clear();
    chg_attach();
}
void chg_end() {
    g_rec = {};
    fusb302::set_proactive_discover(false);
    cmd_end_case();
}
unsigned rec_count(std::uint32_t vdm) {   // the K2's VDMs with this header
    unsigned n = 0;
    for (const auto& [ms, f] : g_rec.tx)
        n += f.size() > 10 && (f[5] & 0x1F) == 0x0F && (f[7] | (f[8] << 8) | (f[9] << 16) | (std::uint32_t(f[10]) << 24)) == vdm;
    return n;
}
// The traffic as text: ms since the first message, then the bytes from the header on.
std::string rec_text() {
    std::string s;
    char b[16];
    for (const auto& [ms, f] : g_rec.tx) {
        std::snprintf(b, sizeof b, "%u:", unsigned(ms - g_rec.tx[0].first));
        s += b;
        for (std::size_t i = 5; i < f.size(); i++) { std::snprintf(b, sizeof b, "%02X", f[i]); s += b; }
        s += '\n';
    }
    return s;
}
const Charger kUgreen65{.pdos = {0x0801912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x00064145u, 0xC1A4213Cu}, .identity = {}, .svids = {}};
const Charger kBaseus140{.pdos = {0x0881912Cu, 0x0002D12Cu, 0x0003C12Cu, 0x0004B12Cu, 0x000641F4u}, .identity = {0x6C002B01u, 0, 0x00010001u}, .svids = {0xFF0105ACu}};
// A charger that lists none of our vendor protocols sees the traffic it saw before the vendor question existed, to the byte and the ms
// (since 2026-12-30 the auto read ends on Get_Source_Info and Get_Status).
void test_other_chargers_see_no_vendor_traffic() {
    chg_world(kUgreen65);
    chg_loop(12000);
    CHECK_STR(rec_text().c_str(), "0:82102CB10413FF14FE\n224:8F12028000FFFF14FE\n816:8F1401A000FFFF14FE\n1040:8F1602A000FFFF14FE\n"
                                  "1264:9108FF14FE\n1488:869A02800000FF14FE\n1712:970CFF14FE\n1936:920EFF14FE\n");
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    chg_end();
    chg_world(kBaseus140);
    chg_loop(12000);
    CHECK_STR(rec_text().c_str(), "0:82102CB14413FF14FE\n224:8F12028000FFFF14FE\n816:8F1401A000FFFF14FE\n1040:8F1602A000FFFF14FE\n"
                                  "1264:8F1803A001FFFF14FE\n1488:8F1A03A0AC05FF14FE\n1712:910CFF14FE\n1936:869E02800000FF14FE\n"
                                  "2160:9700FF14FE\n2384:9202FF14FE\n2612:909402800100FF14FE\n");
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    chg_end();
}

const Charger kMotorola{.pdos = {0x0801912Cu, 0x0002D12Cu}, .identity = {0x6C0022B8u, 0, 0x00010001u}, .svids = {0x22B80000u}, .moto_word = 0x30363841u};

void test_the_vendor_question_follows_the_auto_read() {
    chg_world(kMotorola);
    for (int i = 0; i < 5000 && !usb_has("[SURVEY] done"); i++) chg_loop(2);
    CHECK_EQ(usb_has("[SURVEY] done"), true);
    CHECK_EQ(rec_count(0x22B80101u), 0u);
    chg_loop(1000);
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    CHECK_EQ(fusb302::vdm().rating, 0x30363841u);
    const auto end = fusb302::vendor_login().result();
    CHECK_EQ(end != pd::vauth::End::None && end != pd::vauth::End::Running, true);
    chg_loop(10000);
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    chg_end();
    Charger mute = kMotorola;                       // answers Not_Supported: one line in the log, nothing more on the wire
    mute.moto_word = 0;
    chg_world(mute);
    chg_loop(12000);
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    CHECK_EQ(rec_count(0x22B80102u), 0u);
    CHECK_EQ(usb_has("[PD] SVID 22B8: refused"), true);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    chg_end();
}

// A charger test, a tool or a sink inline (the block), an asked level: the question waits for all of them.
void test_the_vendor_question_waits() {
    for (int why = 0; why < 3; why++) {
        chg_world(kMotorola);
        for (int i = 0; i < 5000 && !usb_has("[SURVEY] done"); i++) chg_loop(2);
        CHECK_EQ(usb_has("[SURVEY] done"), true);
        for (unsigned i = 0; i < 3000; i += 10) {
            survey::poll(why == 0, why == 1 ? pd::SvWhy::ChargerTest : pd::SvWhy::None, why == 2);
            g_ms += 10;
            fusb302::poll();
            fusb302::service();
            chg_step();
        }
        CHECK_EQ(rec_count(0x22B80101u), 0u);
        chg_loop(3000);
        CHECK_EQ(rec_count(0x22B80101u), 1u);        // and is asked once they are gone
        chg_end();
    }
}

// The charger's answer to the question is a Hard Reset: the 5 V contract comes back and the attach is not asked again, nor is the
// one a power cycle makes right after; a later replug is.
void test_a_hard_reset_on_the_vendor_question() {
    Charger c = kMotorola;
    c.hard_resets = true;
    chg_world(c);
    for (int i = 0; i < 1000 && rec_count(0x22B80101u) == 0; i++) chg_loop(10);
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    chg_loop(200);
    CHECK_EQ(usb_has("[PD] SVID 22B8: link reset"), true);
    chg_send(1, g_chg.pdos);
    chg_loop(12000);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    chg_end();
}

// The charger goes dark for `ms` (VBUS and Rp away) and comes back.
void chg_dark(unsigned ms) {
    g_line_mv = 0;
    g_reg[0x40] = 0;
    fusb302::sink_cc(0, 0);
    fusb302::sink_vbus(0);
    chg_loop(ms);
    g_line_mv = 1600;
    g_usb.clear();
    chg_attach();
}
// A charger that power-cycles on the question: the detach and the comeback each raise the attach's id. It is asked once, however often
// it comes back and whatever it drops the contract for next, until another charger is seen or the port was clearly empty.
void test_a_charger_that_power_cycles_on_the_vendor_question() {
    for (const bool hard_reset : {true, false}) {   // it resets the link first, or refuses and just goes dark
        Charger c = kMotorola;
        c.hard_resets = hard_reset;
        if (!hard_reset) c.moto_word = 0;
        chg_world(c);
        for (int i = 0; i < 1000 && rec_count(0x22B80101u) == 0; i++) chg_loop(10);
        CHECK_EQ(rec_count(0x22B80101u), 1u);
        for (int round = 0; round < 6; round++) {
            const std::uint32_t id = fusb302::session();
            chg_dark(1500);
            CHECK_EQ(fusb302::session(), id + 2);
            chg_loop(8000);
            CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
            CHECK_EQ(rec_count(0x22B80101u), 1u);
            CHECK_EQ(int(fusb302::vendor_login().result()), int(pd::vauth::End::Barred));
        }
        g_chg.identity[2] = 0x00020001u;                 // another product: it is asked, and loses its own question
        chg_dark(1500);
        for (int i = 0; i < 800 && rec_count(0x22B80101u) == 1; i++) chg_loop(10);
        CHECK_EQ(rec_count(0x22B80101u), 2u);
        chg_dark(1500);
        chg_loop(8000);
        CHECK_EQ(rec_count(0x22B80101u), 2u);
        chg_dark(pd::VendorOnce::kUnplugMs + 1000);      // the port was empty for good
        chg_loop(8000);
        CHECK_EQ(rec_count(0x22B80101u), 3u);
        chg_end();
    }
}
// A K2 fed by the charger (a key mode's Rd, one inherited over a warm reset, no USB host) would forget in the VBUS cut that it asked: it
// never asks, and says so. The auto read still runs.
void test_a_k2_fed_by_the_charger_never_asks() {
    for (int how = 0; how < 3; how++) {
        if (how < 2) {
            self_hold_boot(how == 0 ? 0 : 2);
            fusb302::set_proactive_discover(true);
            g_src.gcrc_rx = true;
            g_chg = kMotorola;
            g_chg.hard_resets = true;
            g_rec = {true, {}};
            fusb302::sink_vbus(5000);
            chg_send(1, g_chg.pdos);
        } else {
            g_bus_powered = true;
            chg_world(kMotorola);
        }
        CHECK_EQ(fusb302::self_powered(), how < 2);
        chg_loop(12000);
        CHECK_EQ(usb_has("[SURVEY] done"), true);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        CHECK_EQ(rec_count(0x22B80101u), 0u);
        CHECK_EQ(int(fusb302::vendor_login().result()), int(pd::vauth::End::SelfPowered));
        CHECK_EQ(usb_has("[PD] SVID 22B8: not asked, the K2 runs on this charger"), true);
        g_bus_powered = false;
        chg_end();
        if (how < 2) self_hold_end();
    }
}
// A charger that took the question well is asked again on a replug; so is one that went away long after.
void test_a_replug_is_asked_again() {
    chg_world(kMotorola);
    chg_loop(15000);
    CHECK_EQ(rec_count(0x22B80101u), 1u);
    chg_dark(1500);
    chg_loop(8000);
    CHECK_EQ(rec_count(0x22B80101u), 2u);
    chg_end();
}

// A charger test's probe window: the test asks there and nowhere else, its own unit gaps bar no charger, and a charger that drops
// on the question in the test is not asked again (in the test or after it).
void chg_test_poll(unsigned ms, bool window) {
    for (unsigned i = 0; i < ms; i += 2) {
        g_ms += 2;
        fusb302::poll();
        fusb302::service();
        g_reg[0x3E] = 0x00;
        chg_step();
        if (i % 10 == 0) survey::poll(true, pd::SvWhy::ChargerTest, false, window);
    }
}
void test_the_vendor_question_in_a_charger_test() {
    for (int cut = 0; cut < 3; cut++) {          // the test's own cut right after the question: unit gap, hold, Rd off
        chg_world(kMotorola);
        chg_test_poll(12000, false);
        CHECK_EQ(rec_count(0x22B80101u), 0u);    // no window, no question
        for (int i = 0; i < 1000 && rec_count(0x22B80101u) == 0; i++) chg_test_poll(10, true);
        CHECK_EQ(rec_count(0x22B80101u), 1u);
        CHECK_EQ(survey::vendor_open() && fusb302::vendor_pending(), false);
        chg_test_poll(100, true);
        if (cut == 0) fusb302::unit_detach();
        else if (cut == 1) fusb302::unit_hold(false);
        else (void)fusb302::rd_for_run(false);
        chg_test_poll(20, false);
        chg_dark(1500);
        chg_loop(8000);                          // the run is over
        CHECK_EQ(rec_count(0x22B80101u), 2u);
        chg_end();
    }
    for (const bool hard_reset : {true, false}) {   // the charger drops on it: the bar holds through the unit gaps that follow
        Charger c = kMotorola;
        c.hard_resets = hard_reset;
        if (!hard_reset) c.moto_word = 0;
        chg_world(c);
        chg_test_poll(12000, false);
        for (int i = 0; i < 1000 && rec_count(0x22B80101u) == 0; i++) chg_test_poll(10, true);
        CHECK_EQ(rec_count(0x22B80101u), 1u);
        if (hard_reset) chg_test_poll(200, true);
        else {
            chg_dark(1500);
        }
        fusb302::unit_detach();
        chg_test_poll(20, false);
        chg_attach();
        chg_test_poll(8000, true);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        CHECK_EQ(rec_count(0x22B80101u), 1u);
        CHECK_EQ(int(fusb302::vendor_login().result()), int(pd::vauth::End::Barred));
        CHECK_EQ(survey::vendor_open(), false);  // a barred charger costs the run nothing
        chg_end();
    }
}

// The tool's own Hard or Soft Reset soon after the question, or while its answer is out, ends the contract: not the charger's doing,
// which is asked again on the next attach.
void test_a_reset_of_our_own_does_not_bar_the_charger() {
    for (const bool hard : {true, false})
        for (const unsigned after : {0u, 1000u}) {
            chg_world(kMotorola);
            for (int i = 0; i < 1000 && rec_count(0x22B80101u) == 0; i++) chg_loop(10);
            CHECK_EQ(rec_count(0x22B80101u), 1u);
            chg_loop(after);
            CHECK_EQ(hard ? fusb302::sink_hard_reset() : fusb302::sink_soft_reset(), true);
            chg_loop(300);
            chg_send(1, g_chg.pdos);
            chg_loop(8000);
            CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
            CHECK_EQ(rec_count(0x22B80101u), 1u);        // the same attach is not asked again
            chg_dark(1500);
            chg_loop(8000);
            CHECK_EQ(rec_count(0x22B80101u), 2u);
            chg_end();
        }
}
// A VDM request of the charger's and the Accept of our own Request in one FIFO drain: the reply waits in the slot, the Accept is still the Request's.
void test_a_vdm_request_beside_the_accept() {
    for (const std::uint32_t vdm : {0u, 0xFF00A001u, 0xFF008002u, 0x27170201u}) {
        chg_world(kMotorola);
        chg_loop(15000);
        const std::size_t n0 = g_rec.tx.size();
        const auto resets = fusb302::sink_status().hard_resets;
        CHECK_EQ(int(fusb302::sink_request({1, 0, 0}, true)), int(pd::Err::Ok));
        const auto request_out = [&] {
            for (std::size_t k = n0; k < g_rec.tx.size(); k++) {
                const auto& f = g_rec.tx[k].second;
                if (f.size() > 10 && (f[5] & 0x1F) == pd::kDataRequest && ((f[6] >> 4) & 7)) return true;
            }
            return false;
        };
        for (int i = 0; i < 100 && !request_out(); i++) { g_ms += 1; fusb302::service(); }
        CHECK_EQ(request_out(), true);
        if (vdm) chg_send(0x0F, {vdm});
        chg_send(pd::kCtlAccept, {});
        chg_send(pd::kCtlPsRdy, {});
        g_ms += 5;
        fusb302::service();
        g_chg.seen = g_rec.tx.size();                    // answered above
        chg_loop(1500);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
        CHECK_EQ(int(fusb302::sink_status().result), int(pd::SinkResult::Ok));
        CHECK_EQ(int(fusb302::sink_status().hard_resets), int(resets));
        chg_end();
    }
}

// A VDM request beside a new list in one FIFO drain: both are answered, the VDM first, and the Request still leaves in time.
void test_a_vdm_request_beside_the_caps() {
    for (const std::uint32_t vdm : {0xFF00A001u, 0xFF008002u, 0x27170201u})
        for (const bool vdm_first : {true, false}) {
            chg_world(kUgreen65);
            chg_loop(12000);
            const std::size_t n0 = g_rec.tx.size();
            const auto resets = fusb302::sink_status().hard_resets;
            if (vdm_first) chg_send(0x0F, {vdm});
            chg_send(pd::kDataSourceCap, g_chg.pdos);
            if (!vdm_first) chg_send(0x0F, {vdm});
            const std::uint32_t t0 = g_ms;
            fusb302::service();                          // one pass: a stalled main loop costs the Request nothing
            CHECK_EQ(g_rec.tx.size() - n0, 2u);
            if (g_rec.tx.size() == n0 + 2) {
                CHECK_EQ(g_rec.tx[n0].second[5] & 0x1F, 0x0F);
                CHECK_EQ(g_rec.tx[n0 + 1].second[5] & 0x1F, int(pd::kDataRequest));
                CHECK_EQ(g_rec.tx[n0 + 1].first - t0 <= 5, true);
            }
            chg_loop(1500);
            CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
            CHECK_EQ(int(fusb302::sink_status().hard_resets), int(resets));
            chg_end();
        }
}

// The charger's caps or Soft_Reset land while the answer to its VDM is on the wire, a Request of ours waiting behind it (a wish of the
// user's, or the answer to a list): that Request is void. One Request goes, for the new caps, or the Accept first.
void test_what_lands_during_the_answer_is_read_before_the_request() {
    for (const bool answers_caps : {false, true})
        for (const bool soft : {false, true}) {
            chg_world(kUgreen65);
            chg_loop(12000);
            const std::size_t n0 = g_rec.tx.size();
            const auto resets = fusb302::sink_status().hard_resets;
            const auto type = [](std::size_t i) { return i < g_rec.tx.size() ? g_rec.tx[i].second[5] & 0x1F : -1; };
            if (answers_caps) chg_send(pd::kDataSourceCap, g_chg.pdos);
            else CHECK_EQ(int(fusb302::sink_request({2, 0, 0}, true)), int(pd::Err::Ok));
            chg_send(0x0F, {0xFF00A001u});
            if (soft) g_on_air = [] { chg_send(pd::kCtlSoftReset, {}); };
            else g_on_air = [] { chg_send(pd::kDataSourceCap, g_chg.pdos); };
            for (int i = 0; i < 6; i++) { g_ms += 1; fusb302::service(); }
            CHECK_EQ(g_on_air == nullptr, true);
            CHECK_EQ(g_rec.tx.size() - n0, 2u);
            CHECK_EQ(type(n0), 0x0F);
            CHECK_EQ(type(n0 + 1), soft ? int(pd::kCtlAccept) : int(pd::kDataRequest));
            if (soft) chg_send(pd::kDataSourceCap, g_chg.pdos);
            chg_loop(1500);
            CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
            CHECK_EQ(int(fusb302::sink_status().hard_resets), int(resets));
            g_on_air = nullptr;
            chg_end();
        }
}

// A Request that answers no caps leaves a pass after the answer; the charger may have more to say first.
void test_a_wish_waits_a_pass_behind_the_answer() {
    chg_world(kUgreen65);
    chg_loop(12000);
    const std::size_t n0 = g_rec.tx.size();
    CHECK_EQ(int(fusb302::sink_request({2, 0, 0}, true)), int(pd::Err::Ok));
    chg_send(0x0F, {0xFF00A001u});
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(g_rec.tx.size() - n0, 1u);
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(g_rec.tx.size() - n0, 2u);
    chg_end();
}

// Nothing comes back, not even a RETRYFAIL: each send blocks its pass for 40 ms. The repeat goes 50 ms after the send has ended.
void test_the_repeat_counts_from_the_end_of_the_send() {
    chg_world(kUgreen65);
    chg_loop(12000);
    const std::size_t n0 = g_rec.tx.size();
    g_src.gcrc_rx = g_retryfail = false;
    chg_send(0x0F, {0xFF00A001u});
    chg_send(pd::kDataSourceCap, g_chg.pdos);
    std::uint32_t ended = 0;
    for (int i = 0; i < 400 && g_rec.tx.size() < n0 + 3; i++) {
        g_ms += 1;
        fusb302::service();
        if (g_rec.tx.size() == n0 + 2 && !ended) ended = g_ms;
    }
    CHECK_EQ(g_rec.tx.size() - n0, 3u);
    if (g_rec.tx.size() == n0 + 3) {
        CHECK_EQ(g_rec.tx[n0 + 1].second[5] & 0x1F, int(pd::kDataRequest));
        CHECK_EQ(g_rec.tx[n0 + 2].second[5] & 0x1F, int(pd::kDataRequest));
        CHECK_EQ(g_rec.tx[n0 + 2].first - ended >= 50 && g_rec.tx[n0 + 2].first - ended <= 52, true);
    }
    g_src.gcrc_rx = true;
    chg_end();
}

// The MessageID after a send whose tries ran out: the charger may have heard it (its GoodCRC was lost), so only the repeat of that very
// message keeps the id; anything else with it would be dropped as a repeat.
void test_the_message_id_after_a_failed_send() {
    enum What { Repeat, Answer, AnswerFails, NewList, SoftReset };
    for (const int what : {Repeat, Answer, AnswerFails, NewList, SoftReset}) {
        chg_world(kUgreen65);
        chg_loop(12000);
        const auto id = [](std::size_t i) { return i < g_rec.tx.size() ? (g_rec.tx[i].second[6] >> 1) & 7 : -1; };
        const auto type = [](std::size_t i) { return i < g_rec.tx.size() ? g_rec.tx[i].second[5] & 0x1F : -1; };
        const auto hears = [](bool on) { g_src.gcrc_rx = on; g_retryfail = !on; };
        const auto pass = [](unsigned ms) { for (unsigned i = 0; i < ms; i++) { g_ms += 1; fusb302::service(); } };
        const std::size_t n0 = g_rec.tx.size();
        hears(false);
        CHECK_EQ(int(fusb302::sink_request({2, 0, 0}, true)), int(pd::Err::Ok));
        for (int i = 0; i < 100 && g_rec.tx.size() == n0; i++) pass(1);
        CHECK_EQ(type(n0), int(pd::kDataRequest));
        const int first = id(n0);
        hears(true);
        switch (what) {
            case Repeat: break;
            case Answer: chg_send(0x0F, {0xFF00A001u}); break;
            case AnswerFails: hears(false); chg_send(0x0F, {0xFF00A001u}); pass(2); hears(true); break;
            case NewList: chg_send(pd::kDataSourceCap, g_chg.pdos); break;   // the same Request, yet a new message
            case SoftReset: chg_send(pd::kCtlSoftReset, {}); break;
            default: break;
        }
        pass(70);
        if (what == Repeat || what == NewList) {
            CHECK_EQ(type(n0 + 1), int(pd::kDataRequest));
            CHECK_EQ(id(n0 + 1), what == Repeat ? first : (first + 1) & 7);
        } else if (what == SoftReset) {
            CHECK_EQ(type(n0 + 1), int(pd::kCtlAccept));
            CHECK_EQ(id(n0 + 1), 0);
        } else {
            CHECK_EQ(type(n0 + 1), 0x0F);
            CHECK_EQ(id(n0 + 1), (first + 1) & 7);
            CHECK_EQ(type(n0 + 2), int(pd::kDataRequest));
            CHECK_EQ(id(n0 + 2), (first + 2) & 7);
        }
        g_retryfail = false;
        chg_end();
    }
}

// ---- the charger test hands the port back from a PD-silent unit with a Soft_Reset (unit_hold), Rd kept ----
// hold_unanswered() below: proof that the source is deaf, not that it is slow.
// Nobody has GoodCRC'd the charger's list for the whole unit, so it is sent again every 100 to 200 ms, three copies ~1.5 ms apart each
// time. Soak 2026-12-24, 2 of 201 handovers: a copy got our GoodCRC as the Soft_Reset left.
int hold_type(std::size_t i) { return i < g_rec.tx.size() ? (g_rec.tx[i].second[5] & 0x1F) | (((g_rec.tx[i].second[6] >> 4) & 7) ? 0x100 : 0) : -1; }
int hold_id(std::size_t i) { return i < g_rec.tx.size() ? (g_rec.tx[i].second[6] >> 1) & 7 : -1; }
constexpr int kHoldRequest = 0x100 | pd::kDataRequest;
void hold_pass(unsigned ms) { for (unsigned i = 0; i < ms; i++) { g_ms += 1; fusb302::service(); } }
void hold_world() {
    chg_world(kUgreen65);
    g_auto_txsent = true;                       // TXSENT, and the GoodCRC in the RX FIFO as on the chip
    chg_loop(12000);
    fusb302::unit_hold(true);
    for (int i = 0; i < 1230; i++) {
        if (i % 150 == 149) chg_send(pd::kDataSourceCap, g_chg.pdos);
        if (i % 20 == 0) fusb302::poll();
        hold_pass(1);
    }
    CHECK_EQ(int(g_reg[0x03] & 0x04), 0);       // PD-silent: no GoodCRC
}
void hold_contract(unsigned accept_id) {        // the charger's Accept and PS_RDY make a contract, no reset from us
    push_frame(0xE0, ctl_msg(3, accept_id), {});
    hold_pass(3);
    push_frame(0xE0, ctl_msg(6, (accept_id + 1) & 7), {});
    hold_pass(100);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(hard_reset_written(), false);
}

// A copy with no GoodCRC as Auto-CRC goes on: the copy after it gets one. The link is alive: it is answered, no Soft_Reset cuts in,
// and our MessageID goes on from the last message the charger heard, so it cannot pass for a repeat of that one.
void test_a_list_acked_before_our_soft_reset_is_answered_instead() {
    for (const bool lands_after_the_drain : {false, true}) {
        hold_world();
        const std::size_t n0 = g_rec.tx.size();
        const int last = hold_id(n0 - 1);
        g_log.clear();
        fusb302::unit_hold(false);
        if (!lands_after_the_drain) chg_send(pd::kDataSourceCap, g_chg.pdos);
        else g_before_crc_on = [] { chg_send(pd::kDataSourceCap, g_chg.pdos); };
        hold_pass(12);
        g_before_crc_on = nullptr;
        CHECK_EQ(g_phy.sent >= 1, true);
        CHECK_EQ(g_rec.tx.size() - n0, 1u);
        CHECK_EQ(hold_type(n0), kHoldRequest);
        CHECK_EQ(hold_id(n0), (last + 1) & 7);
        hold_contract(5);
        CHECK_EQ(g_rec.tx.size() - n0, 1u);
        chg_end();
    }
}

// The copy was still arriving when Auto-CRC went on and ended before it: no GoodCRC, so its resend is the one to answer.
void test_a_list_that_ends_as_auto_crc_goes_on_waits_for_its_resend() {
    hold_world();
    const std::size_t n0 = g_rec.tx.size();
    g_log.clear();
    fusb302::unit_hold(false);
    chg_send(pd::kDataSourceCap, g_chg.pdos);
    g_crc_chk_script = {false};                 // the first look: not whole
    hold_pass(12);
    CHECK_EQ(g_phy.sent >= 1, true);
    CHECK_EQ(find_from("PHY RETRY") >= 0 && find_from("PHY RETRY") < find_from("W 06=01"), true);
    CHECK_EQ(g_rec.tx.size() - n0, 1u);
    CHECK_EQ(hold_type(n0), kHoldRequest);
    hold_contract(5);
    chg_end();
}

// The list starts between our last look and TX_START: the chip never sends the Soft_Reset and GoodCRCs the list. The Request leaves inside
// the source's 24 ms, not after the 40 ms the send waits for a TXSENT.
void test_a_soft_reset_the_chip_never_sent_gives_way_to_the_list() {
    hold_world();
    const std::size_t n0 = g_rec.tx.size();
    const int last = hold_id(n0 - 1);
    fusb302::unit_hold(false);
    g_collide_tx = true;
    g_on_air = [] { chg_send(pd::kDataSourceCap, g_chg.pdos); };
    const std::uint32_t t0 = g_ms;
    g_ms += 1; fusb302::service();
    CHECK_EQ(g_on_air == nullptr, true);
    g_collide_tx = false;
    hold_pass(3);
    CHECK_EQ(g_rec.tx.size() - n0, 1u);
    CHECK_EQ(hold_type(n0), kHoldRequest);
    CHECK_EQ(hold_id(n0), (last + 1) & 7);
    CHECK_EQ(g_rec.tx.size() > n0 && g_rec.tx[n0].first - t0 <= 15u, true);
    hold_contract(5);
    chg_end();
}

// A source with its PD off acknowledges neither the Soft_Reset nor the Get_Source_Cap 400 ms on. A GoodCRC, a send that ended with neither
// TXSENT nor RETRYFAIL (it may have arrived) and any frame of the source's say otherwise.
void test_hold_unanswered_needs_two_unacknowledged_sends() {
    enum Case { Deaf, Acked, TimedOut, SecondAcked };
    for (const Case c : {Deaf, Acked, TimedOut, SecondAcked}) {
        hold_world();
        const std::size_t n0 = g_rec.tx.size();
        const auto line = [](bool on) { g_auto_txsent = g_src.gcrc_rx = on; g_retryfail = !on; };
        line(c == Acked);
        if (c == TimedOut) g_retryfail = false;
        fusb302::unit_hold(false);
        CHECK_EQ(fusb302::hold_unanswered(), false);
        hold_pass(300);
        CHECK_EQ(hold_type(n0), int(pd::kCtlSoftReset));
        CHECK_EQ(fusb302::hold_unanswered(), false);        // one is no proof
        if (c == SecondAcked) line(true);
        hold_pass(200);
        CHECK_EQ(hold_type(n0 + 1), int(pd::kCtlGetSourceCap));
        CHECK_EQ(fusb302::hold_unanswered(), c == Deaf);
        line(true);
        chg_send(pd::kDataSourceCap, g_chg.pdos);           // it talks after all
        hold_pass(5);
        CHECK_EQ(fusb302::hold_unanswered(), false);
        chg_end();
    }
}

// That copy was the last of the three: nothing follows it, and the Soft_Reset leaves once the resend can no longer come.
void test_the_soft_reset_waits_for_the_resend_only() {
    for (const bool heard_one : {false, true}) {
        hold_world();
        const std::size_t n0 = g_rec.tx.size();
        fusb302::unit_hold(false);
        if (heard_one) chg_send(pd::kDataSourceCap, g_chg.pdos);
        g_phy.pending = false;
        const std::uint32_t t0 = g_ms;
        hold_pass(20);
        CHECK_EQ(hold_type(n0), int(pd::kCtlSoftReset));
        CHECK_EQ(hold_id(n0), 0);
        CHECK_EQ(g_rec.tx.size() > n0 && g_rec.tx[n0].first - t0 <= (heard_one ? 11u : 2u), true);
        chg_end();
    }
    hold_world();                               // the charger is talking: not into its message
    const std::size_t n0 = g_rec.tx.size();
    fusb302::unit_hold(false);
    g_reg[0x40] |= 0x40;                        // STATUS0 ACTIVITY
    hold_pass(5);
    CHECK_EQ(g_rec.tx.size(), n0);
    hold_pass(100);                             // a line that never goes quiet does not hold it for good
    CHECK_EQ(hold_type(n0), int(pd::kCtlSoftReset));
    chg_end();
}

// The list lands before the GoodCRC of our Soft_Reset: void. The Request is for the list after the Accept.
void test_a_list_from_before_our_soft_reset_is_not_answered() {
    hold_world();
    const std::size_t n0 = g_rec.tx.size();
    g_log.clear();
    fusb302::unit_hold(false);
    g_before_ack = true;
    g_on_air = [] { chg_send(pd::kDataSourceCap, g_chg.pdos); };
    hold_pass(4);
    CHECK_EQ(g_on_air == nullptr, true);
    CHECK_EQ(g_rec.tx.size() - n0, 1u);
    CHECK_EQ(hold_type(n0), int(pd::kCtlSoftReset));
    push_frame(0xE0, ctl_msg(3, 0), {});
    hold_pass(8);
    CHECK_EQ(g_rec.tx.size() - n0, 1u);
    g_chg.id = 1;
    chg_send(pd::kDataSourceCap, g_chg.pdos);
    hold_pass(3);
    CHECK_EQ(g_rec.tx.size() - n0, 2u);
    CHECK_EQ(hold_type(n0 + 1), kHoldRequest);
    CHECK_EQ(hold_id(n0 + 1), 1);
    hold_contract(2);
    chg_end();

    hold_world();                               // no list after the reset: asked for once, as before
    const std::size_t n1 = g_rec.tx.size();
    fusb302::unit_hold(false);
    g_before_ack = true;
    g_on_air = [] { chg_send(pd::kDataSourceCap, g_chg.pdos); };
    hold_pass(450);
    CHECK_EQ(g_rec.tx.size() - n1, 2u);
    CHECK_EQ(hold_type(n1 + 1), int(pd::kCtlGetSourceCap));
    chg_end();
}

// The Soft_Reset got no GoodCRC. Whether the charger heard it is not known: the Request that answers its list has neither the id of the
// Soft_Reset nor that of the last message before it.
void test_the_message_id_after_a_soft_reset_nobody_acked() {
    for (int extra = 0; extra < 8; extra++) {
        hold_world();
        for (int i = 0; i < extra; i++) fusb302::detail::g_st.msg_id = std::uint8_t((fusb302::detail::g_st.msg_id + 1) & 7);
        const int last = (fusb302::detail::g_st.msg_id + 7) & 7;
        const std::size_t n0 = g_rec.tx.size();
        fusb302::unit_hold(false);
        g_auto_txsent = false; g_src.gcrc_rx = false; g_retryfail = true;
        hold_pass(2);
        CHECK_EQ(hold_type(n0), int(pd::kCtlSoftReset));
        g_auto_txsent = g_src.gcrc_rx = true; g_retryfail = false;
        chg_send(pd::kDataSourceCap, g_chg.pdos);
        hold_pass(3);
        CHECK_EQ(hold_type(n0 + 1), kHoldRequest);
        CHECK_EQ(hold_id(n0 + 1) != last && hold_id(n0 + 1) != 0, true);
        chg_end();
    }
}

// The Accept is still arriving when the 8 ms poll looks: its token is in the FIFO, CRC_CHK is still the GoodCRC's before it. Read then,
// the FIFO gives that GoodCRC again and after it a piece of the list (header 0xD12C is the 9 V object), and the flush takes the Accept.
void test_a_frame_still_arriving_under_a_stale_crc_flag_is_not_read() {
    for (const int stale_looks : {0, 1}) {
        chg_world(kUgreen65);
        g_auto_txsent = true;
        chg_loop(12000);
        const std::size_t n0 = g_rec.tx.size();
        CHECK_EQ(int(fusb302::sink_request({2, 0, 0}, true)), int(pd::Err::Ok));
        hold_pass(3);
        CHECK_EQ(hold_type(n0), kHoldRequest);
        g_usb.clear();
        push_frame(0xE0, ctl_msg(1, unsigned(hold_id(n0))), {});
        std::vector<std::uint8_t> goodcrc(g_rx.begin(), g_rx.end());
        g_rx.clear();
        push_frame(0xE0, std::uint16_t(0x01A1 | (7u << 12)), {0x0801912Cu, 0x0002D12Cu, 0x0004B12Cu, 0x0006412Cu, 0xC8DC213Cu, 0xC9A4213Cu, 0u});
        std::vector<std::uint8_t> list(g_rx.begin(), g_rx.end());
        g_rx.clear();
        push_frame(0xE0, ctl_msg(3, 1), {});
        g_arr.frame.assign(g_rx.begin(), g_rx.end());
        g_rx.clear();
        g_phy.pending = false;
        g_arr.under = goodcrc;
        g_arr.rest = {0xB3};
        g_arr.rest.insert(g_arr.rest.end(), list.begin() + 7, list.end());
        g_arr.stale_looks = stale_looks;
        g_ms += 8;
        g_arr.done_ms = g_ms + 1;
        g_arr.on = true;
        fusb302::service();
        hold_pass(3);
        CHECK_EQ(usb_has("rx CRC bad"), false);
        CHECK_EQ(usb_has("RX Accept"), true);
        CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Transition));
        chg_end();
    }
}

// The main loop as main_loop.cpp runs it: the auto read's gate is the one Ui::auto_read_block asks (survey::attach_blocks).
void port_survey_loop(unsigned ms) {
    for (unsigned i = 0; i < ms; i += 10) {
        port_loop(10);
        survey::poll(false, survey::attach_blocks(false) ? pd::SvWhy::ChargerTest : pd::SvWhy::None);
    }
}
// Seen on hardware 2026-12-22: the charger asks the cable at every attach, the first Ready comes 70 ms after its last SOP'
// message, and the K2 never read the charger (no EPR list, so no 28 V).
void test_port_cable_the_auto_read_runs_after_the_chargers_cable_question() {
    port_world();
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    survey::poll(false, pd::SvWhy::None);   // the survey forgets the case before this one
    g_src.gcrc_rx = true;
    g_usb.clear();
    g_ms += pd::kRdHoldMs;
    port_attach(kEprByte);
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) port_survey_loop(10);
    CHECK_EQ(usb_has("Active CC detected"), true);
    port_survey_loop(550);
    push_frame(0xC0, 0x108F, {0xFF008001u});   // Discover Identity on SOP'
    port_survey_loop(10);
    CHECK_EQ(emk_spoof::frames(), 1u);
    port_contract();
    CHECK_EQ(survey::sop_quiet(), false);      // the first Ready falls inside the quiet window
    port_survey_loop(3000);
    CHECK_EQ(usb_has("[SURVEY] auto read:"), true);
    CHECK_EQ(usb_has("[SURVEY] wire started"), true);
    for (int i = 0; i < 2000 && !usb_has("[SURVEY] done"); i++) port_survey_loop(10);
    CHECK_EQ(usb_has("[SURVEY] done"), true);
    CHECK_EQ(int(survey::state().entry(pd::SvField::EprList).state) != int(pd::SvState::NotAsked), true);   // the EPR list was asked for
    check_presented();
    g_src.gcrc_rx = false;
    port_end();
}

// `pd release` (Ui::trigger_release: the idle charger test's release_run gives the run's Rd back, then the sink goes to 5 V).
void test_port_cable_stays_over_a_release() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    port_contract();
    g_usb.clear();
    fusb302::rd_for_run(false);
    fusb302::sink_release();
    port_loop(2000);
    CHECK_EQ(usb_has("dropped"), false);
    CHECK_EQ(port_cable::holds(), true);
    check_presented();
    port_end();
}

// The 30 s linger of a contract nobody holds: whatever the port does then, the cable stays chosen for the next attach.
void test_port_cable_stays_after_an_unused_contract_is_released() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    port_contract();
    g_usb.clear();
    fusb302::rd_for_run(false);
    fusb302::sink_release();
    port_loop(31000);
    // Rd off with the Ra on reads "a cable, no sink" to the charger: VBUS goes, its Rp stays. The main loop feeds both.
    for (int i = 0; i < 20; i++) { fusb302::sink_vbus(5000); port_loop(10); }
    for (int i = 0; i < 500; i++) { fusb302::sink_vbus(0); fusb302::sink_cc(330, 3100); port_loop(10); }
    CHECK_EQ(usb_has("dropped"), false);
    CHECK_EQ(port_cable::holds(), true);
    CHECK_EQ(int(port_cable::shown()), int(kEprByte));
    CHECK_EQ(int(fusb302::active_cc()), 0);    // the port has left
    CHECK_EQ(usb_has("[PD] Contract released: Rd off"), true);
    // The next plain `pd attach` (Remote: no caps held, unit_attach): the Ra is still there, the Rd goes on CC2.
    fusb302::unit_attach(false);
    for (int i = 0; i < 100; i++) { fusb302::sink_cc(330, 1600); fusb302::sink_vbus(5000); port_loop(10); }
    CHECK_EQ(int(fusb302::active_cc()), 2);
    CHECK_EQ(usb_has("dropped"), false);
    check_presented();
    port_end();
}

void test_port_cable_ends_when_something_else_takes_the_port() {
    // A run.
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    port_cable::poll(g_ms, true);
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(fusb302::ra_active(), false);
    CHECK_EQ(int(port_cable::shown()), 0);
    port_end();
    // The Ra taken off (`pd-reread --ra off`).
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    CHECK_EQ(fusb302::ra_set(false), true);
    port_poll();
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(port_cable::holds(), false);
    port_end();
    // Another identity armed: it and the Ra are the new owner's.
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    CHECK_EQ(int(emk_spoof::arm(emrec::builtin_cable(emrec::kOnePlusId))), int(emk_spoof::Err::Ok));
    port_poll();
    CHECK_EQ(emk_spoof::matches(emrec::builtin_cable(emrec::kOnePlusId)), true);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(fusb302::ra_port(), false);
    CHECK_EQ(int(port_cable::shown()), int(emrec::kOnePlusId + 1));
    port_end();
}

void test_port_cable_pending_attach_is_cancelled_by_detach_and_cleared_by_stop() {
    port_world();
    port_attach(kEprByte);
    port_cable::cancel();                               // `pd detach`
    port_loop(3000);
    CHECK_EQ(fusb302::cmd_detached(), true);
    CHECK_EQ(path_open(), true);
    CHECK_EQ(port_cable::holds(), true);
    port_cable::clear();                                // `stop`
    CHECK_EQ(emk_spoof::active(), false);
    CHECK_EQ(int(port_cable::shown()), 0);
    CHECK_EQ(fusb302::cmd_detached(), true);
    port_end();
}

void test_cable_asked_is_set_by_an_sop_prime_message_and_cleared_by_a_detach() {
    port_world();
    port_attach(kEprByte);
    port_loop(2000);
    CHECK_EQ(fusb302::cable_asked(), false);
    push_frame(0xC0, std::uint16_t(0x000F | (2u << 6) | (1u << 12)), {0xFF00A001u});   // SOP' Discover Identity
    port_loop(50);
    CHECK_EQ(fusb302::cable_asked(), true);
    CHECK_EQ(emk_spoof::requests(), 1u);
    CHECK_EQ(int(fusb302::cmd_detach({})), int(pd::CmdDetach::Done));
    CHECK_EQ(fusb302::cable_asked(), false);
    port_end();
}

// Link's Ask takes over a 5 V contract of the K2's own that nobody holds any more (hardware 2026-12-23: `pd attach`, the
// Charger test page passed in the ring, "[EMKRA] refused: contract"). Its release_run() is rd_for_run(false) with no run.
void test_ask_takes_over_a_leftover_5v_contract() {
    const auto attach = [] {
        reread_style_boot();
        fusb302::unit_attach(false);                     // `pd attach` with no list yet
        g_reg[0x40] = 0x20;
        ready_on_fresh_caps();                           // the K2's own Request for PDO 1
    };
    attach();
    CHECK_EQ(fusb302::sink_status().auto_hold, true);
    CHECK_EQ(fusb302::ra_set(true), true);               // while the Rd is the attach's: its own answer, no refusal
    attach();
    fusb302::rd_for_run(false);                          // the page is left
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::sink_status().held, false);
    CHECK_EQ(fusb302::ra_set(true), false);              // every other caller keeps the refusal
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    CHECK_EQ(fusb302::ra_set(true, true), true);
    CHECK_EQ(fusb302::ra_active(), true);
    CHECK_EQ(fusb302::ra_set(false), true);
    start_attach_to_ready(1);
    trigger_9v();                                        // a real owner: a level above 5 V
    CHECK_EQ(fusb302::ra_set(true, true), false);
    CHECK_EQ(int(fusb302::ra_refusal()), int(emkra::Refuse::Contract));
    CHECK_EQ(int(fusb302::sink_status().mv), 9000);
}

int main() {
    test_run_rd_survives_the_passive_scan();
    test_run_rd_is_on_one_line_and_finds_either();
    test_run_rd_stays_on_the_known_line_after_a_detach();
    test_run_rd_other_line_with_vbus_up();
    test_trigger_refused_after_a_foreign_request_without_inline();   // first: g_sink keeps state across tests
    test_pd_attach_desk_state_facts();
    test_cable_on_cc1_orientation_a();
    test_retry_starts_only_after_an_alone_miss();
    test_retry_reads_a_cable_that_makes_contact_without_blocking();
    test_retry_stop_restores_the_chip();
    test_retry_ends_on_vbus_inline_and_a_vconn_fault();
    test_cc_levels_under_the_retry_leave_it_running();
    test_an_unpolled_retry_ends_by_itself();
    test_retryfail_ends_a_query_early();
    test_any_other_chip_access_ends_the_retry_first();
    test_cable_on_cc2_orientation_b();
    test_pd2_only_cable_answers_the_retry();
    test_svdm1_only_cable_answers_the_second_variant();
    test_svdm1_only_cable_on_orientation_b();
    test_first_variant_cable_sees_one_request();
    test_attempt_log_names_header_revision_and_svdm_version();
    test_no_cable_scans_both_orientations_and_restores();
    test_vconn_needs_pc13_and_the_far_line();
    test_inline_gate_refuses_unconfirmed_vconn();
    test_inline_no_wake_entry_presents_rd();
    test_sniff_never_touches_cc_or_vconn();
    test_failed_scan_restores_the_pre_scan_state();
    test_detach_on_cc_loss_after_500ms();
    test_inline_listen_moves_to_the_line_that_carries_bmc();
    test_inline_ra_net_repicked_when_the_sink_appears();
    test_inline_listen_keeps_a_right_line_with_slow_caps();
    test_detach_on_low_vbus_after_1s();
    test_vbus_zero_throughout_is_no_detach();
    test_inline_drops_rd_and_detects_the_sink_leaving();
    test_inline_load_holds_the_attach_and_an_unplug_ends_it();
    test_inline_hard_reset_names_the_source_only_when_heard();
    test_inline_never_seeing_a_sink_is_not_a_detach();
    test_typec_only_source_after_one_second_without_caps();
    test_no_typec_only_with_pd_traffic_or_inline();
    test_inline_rd_stays_off_after_a_detach_then_comes_back();
    test_handback_silence_keeps_the_pin_off_until_a_real_detach();
    test_inline_hold_ends_with_rd_back_even_when_nothing_is_there();
    test_source_alone_gets_rd_back_after_a_detach();
    test_good_vbus_and_rp_keep_the_attach();
    test_rd_window_recheck_moves_a_wrongly_latched_line_on_fresh_levels();
    test_rd_window_recheck_ignores_ambiguous_levels_and_a_forced_line();
    test_rd_window_recheck_never_runs_after_pd_traffic();
    test_rd_window_recheck_moves_a_low_attached_line_to_the_live_net();
    test_a_no_rp_detach_rescans_on_the_next_poll();
    test_pd_attach_tries_the_other_line_once();
    test_a_vbus_low_detach_keeps_the_plain_scan_period();
    test_scan_service_attaches_on_a_vbus_rise_without_poll();
    test_vconn_level_line_is_not_an_active_cc_and_detach_never_soft_resets();
    test_rescan_is_only_the_cc_switch_cycle();
    test_service_drains_the_fifo_past_the_four_packet_pass();
    test_late_service_keeps_the_edge_stamp();
    test_service_leaves_a_frame_still_arriving();
    test_service_reads_a_good_frame_after_the_wait();
    test_service_drops_a_frame_with_a_bad_crc();
    test_passive_30v_physical_identity();
    test_emarker_reading_kept_across_k2_reattach();
    test_passive_physical_identity_and_source_revision_provenance();
    test_sink_request_goes_out_as_sop_not_sop_prime();
    test_run_start_presents_rd();
    test_run_start_rd_pause_keeps_the_scanned_cable();
    test_scanned_cable_survives_the_attach_after_rd();
    test_rp_on_line_sees_a_source_and_leaves_the_chip_alone();
    test_start_requests_pdo1_a_few_ms_after_the_caps_when_poll_attached();
    test_start_wait_loop_attaches_and_requests_without_poll();
    test_hard_reset_latched_by_the_post_packet_read_is_handled();
    test_hard_reset_seen_while_waiting_for_txsent_ends_the_wait();
    test_legacy_only_is_pd_silent();
    test_the_caps_after_the_sinks_own_hard_reset_get_a_request();
    test_reread_abort_drops_the_contract_and_rd();
    test_reread_waits_out_the_xiaomi_chain_before_its_first_message();
    test_reread_goes_on_right_behind_an_answered_reannounce();
    test_reread_end_drops_the_contract_and_rd_after_the_linger();
    test_survey_wire_abort_keeps_the_woken_attach();
    test_reread_abort_while_waiting_for_a_source_releases_rd();
    test_reread_abort_with_the_request_in_flight_releases_rd();
    test_reread_abort_inside_the_linger_releases_at_once();
    test_the_attach_questions_and_an_alert_on_the_wire();
    test_reread_wakes_a_bank_that_slept_after_a_hard_reset();
    test_reread_on_an_empty_port_ends_and_releases_rd();
    test_reread_release_leaves_a_held_contract_alone();
    test_reread_step_survives_a_tx_timeout_when_the_answer_arrives();
    test_tx_takes_the_goodcrc_in_the_rx_fifo_as_sent();
    test_tx_takes_a_goodcrc_that_was_still_arriving();
    test_tx_holds_another_frame_from_the_rx_fifo_for_service();
    test_ra_mode_holds_pc13_high_with_rd_on_cc2_only();
    test_ra_mode_refusals_and_explicit_off();
    test_a_one_cc_cable_on_the_ra_line_is_named_once_and_nothing_moves();
    test_a_direct_plug_is_never_a_one_wire_cable();
    test_a_one_cc_cable_on_the_rd_line_is_named_on_cc2();
    test_a_one_cc_cable_attaches_on_cc1_once_the_identity_is_off();
    test_a_plug_whose_cc1_goes_quiet_is_not_a_one_wire_cable();
    test_a_level_from_before_the_arming_does_not_veto_cc2();
    test_the_identity_off_on_cc2_keeps_the_attach();
    test_dark_source_giveup_restores_the_plain_sink();
    test_ra_takes_over_a_finished_runs_leftover_contract();
    test_ra_set_attached_keeps_the_source();
    test_port_cable_saved_puts_the_ra_on();
    test_port_cable_saved_leaves_a_spoof_the_user_armed();
    test_ra_take_over_after_a_spoofed_run_with_unit_cycles();
    test_ra_run_release_keeps_ra_until_a_real_detach();
    test_unit_detach_drops_rd_with_the_spoof_armed();
    test_sop_prime_reply_retries_after_a_fifo_nak();
    test_armed_spoof_alone_never_presents_rd();
    test_released_contract_lingers_then_drops_rd();
    test_released_contract_with_the_spoof_armed_drops_rd_keeps_crc();
    test_held_contract_keeps_rd();
    test_reread_abort_after_a_forced_line_releases_rd();
    test_reread_abort_with_the_spoof_armed_releases_rd();
    test_ra_off_then_abort_releases_rd();
    test_cc_detach_drops_rd_for_longer_than_the_debounce();
    test_rd_gap_detach_tracker_fires_inside_the_gap();
    test_emarker_read_inside_a_gap();
    test_unit_detach_pinned_keeps_the_path();
    test_cc_detach_refused_inline();
    test_warm_start_gap_after_pd_attach();
    test_warm_start_gap_after_a_finished_run();
    test_warm_gap_abandoned_restores_the_path();
    test_cc_detach_opens_the_path_for_the_hold();
    test_unit_detach_opens_the_path_and_unit_attach_restores_it();
    test_rd_gap_is_a_real_detach_for_a_free_k2();
    test_rd_gap_keeps_the_rd_only_gap_when_pinned_or_inline();
    test_trigger_on_the_rereads_own_pdo_stays_held();
    test_trigger_on_another_pdo_after_a_reread_stays_held();
    test_a_reread_nobody_took_over_still_releases_after_the_linger();
    test_a_request_then_a_soft_reset_after_a_reread_is_not_released();
    test_the_release_never_fires_while_a_run_owner_is_set();
    test_abort_after_pd_attach_on_the_rereads_pdo_ends_the_attach();
    test_abort_after_pd_attach_at_9v_returns_to_5v_and_ends_the_attach();
    test_abort_after_pd_attach_and_pd_release_ends_the_attach();
    test_abort_after_a_finished_reread_ends_the_attach_at_once();
    test_abort_with_nothing_held_is_a_no_op();
    test_abort_is_refused_while_a_run_owns_the_line();
    test_abort_is_refused_inline();
    test_cable_session_exchanges_run_with_vconn_up_and_restore_after();
    test_cable_session_without_a_cable_never_calls_the_body();
    test_cable_session_is_refused_like_the_scan();
    test_svdm1_cable_session_follow_ups_carry_their_variant();
    test_full_scan_of_a_passive_cable_keeps_the_identity_only();
    test_a_sniffed_identity_does_not_take_the_last_full_read();
    test_full_scan_of_a_tbt3_cable_asks_each_svid_for_its_modes();
    test_full_scan_of_an_active_cable_also_asks_sop_double_prime();
    test_full_scan_keeps_the_identity_when_svids_are_refused_or_silent();
    test_full_scan_of_an_active_cable_keeps_sop_prime_when_sop_double_prime_is_silent();
    test_the_plain_scan_asks_nothing_more_and_clears_the_full_read();
    test_answered_names_orientation_and_attempt();
    test_transient_miss_of_the_first_variant_is_asked_again();
    test_fallback_is_kept_when_the_re_ask_stays_silent();
    test_hid_cold_boot_is_passive_before_the_main_loop();      // last: they start from self_power_early and end with no pin
    test_hid_warm_reset_inherits_no_rd();
    test_hid_reread_abort_releases_rd();
    test_hid_reboot_during_a_reread_is_a_detach();
    test_charger_powered_pin_is_marked_and_survives_a_warm_reset();
    test_key_mode_never_presents_rd_on_both_lines();           // last: they start from self_power_early and end with no pin
    test_a_stale_pair_mark_boots_passive();
    test_self_power_move_moves_the_single_rd_once();
    test_acked_caps_get_a_request_when_a_reread_attaches_on_a_known_line();
    test_unacked_caps_stay_unanswered_in_the_passive_idle_path();
    test_unit_hold_keeps_the_pinned_rd_and_never_opens_cc();
    test_self_hold_boots_take_the_5v_contract_as_soon_as_caps_arrive();
    test_self_hold_source_never_reaches_its_give_up();
    test_self_hold_unanswered_request_never_sends_a_hard_reset();
    test_self_hold_source_without_caps_leaves_the_k2_silent();
    test_plain_boot_is_unchanged_by_self_hold();
    test_self_hold_yields_to_a_legacy_unit();
    test_self_hold_contract_then_unit_hold_soft_resets_from_the_live_contract();
    test_boot_ra_before_the_attach_then_the_5v_contract();
    test_cable_read_listens_on_sop_prime_and_sop_pp_with_auto_crc_on();
    test_sop_pp_frames_reach_the_hook_with_their_sop();
    test_legacy_unit_attach_is_pd_silent_with_cable_off(); test_pd_fresh_skips_only_unanswered_repeats();
    test_legacy_unit_attach_is_pd_silent_under_a_spoofed_run();
    test_passive_idle_stays_silent_through_a_source_hard_reset();
    test_finished_run_stays_silent_through_a_source_hard_reset();
    test_released_trigger_stays_silent_through_a_source_hard_reset();
    test_attach_sniff_window_decodes_cable_before_caps_and_spoof_keeps_autocrc();
    test_reread_attach_sniffs_cable_even_after_prior_vconn_scan();
    test_sop_prime_end_attach_sniff_does_not_flush_back_to_back_caps();
    test_reread_attach_on_a_dark_line_answers_only_the_caps_retry();
    test_run_start_attach_answers_only_the_caps_retry();
    test_run_start_drops_a_queued_unacked_retry_too();
    test_caps_still_arriving_at_the_sniff_end_is_answered();
    for (int late : {2, 3, 4, 5}) test_caps_acked_behind_the_backlog_are_answered(late);
    test_first_request_does_not_wait_for_the_sources_rp();
    test_a_goodcrc_to_something_else_never_answers_dropped_caps(false);
    test_a_goodcrc_to_something_else_never_answers_dropped_caps(true);
    test_a_soft_reset_inside_the_attach_sniff_is_answered();
    test_live_hard_reset_preserves_emarker_when_source_skips_sop_prime();
    test_reread_attach_on_passive_dark_line_sniffs_sop_prime_before_caps();
    test_wake_sniff_tries_passive_rd_on_rp_line_then_falls_back_to_vconn();
    test_finished_reread_stays_silent_through_a_source_hard_reset();
    test_aborted_reread_before_any_contract_stays_silent_through_a_source_hard_reset();
    test_held_trigger_still_resumes_after_a_source_hard_reset();
    test_release_after_a_source_hard_reset_cancels_the_resume();
    test_a_far_sinks_identity_request_and_soft_reset_get_no_sop_from_the_passive_k2();
    test_the_inline_latch_alone_silences_the_identity_and_soft_reset_replies();
    test_the_k2_as_the_only_sink_still_answers_identity_and_soft_reset();
    test_a_new_attach_forgets_the_far_sink();
    test_passive_cold_boot_never_transmits_on_a_live_link();
    test_comeback_boot_never_writes_a_rd_less_switches0_and_has_the_ra_first();
    test_comeback_release_gives_the_pin_and_the_early_ra_back();
    test_rd_glitch_drops_the_rd_keeps_the_ra_and_restores_the_pin();
    test_seek_world_floating_cc2_is_not_picked_and_the_run_rd_finds_cc1();   // last: each one ends with a detach / Rd off
    test_seek_world_with_no_rp_attaches_nothing();
    test_seek_moves_the_rd_to_the_line_that_answers_and_keeps_the_attach();
    test_seek_move_is_an_attach_not_a_detach();
    test_seek_is_bounded_and_ends_in_the_ordinary_detach();
    test_seek_ignores_an_attach_that_was_picked_with_rd_on();
    test_seek_never_runs_inline_in_the_ra_mode_or_on_a_forced_line();
    test_seek_never_moves_a_pinned_rd();
    test_direct_plug_dark_first_line_moves_the_rd_at_the_first_dwell();
    test_direct_plug_slow_waker_is_found_in_the_longer_pass();
    test_direct_plug_that_never_wakes_stays_on_the_last_line_after_the_schedule();
    test_a_vbus_cut_with_the_rp_kept_holds_the_rd_on_its_line();
    test_a_vbus_cut_hold_survives_the_idle_wake_setting();
    test_the_cut_hold_needs_the_rp_kept_and_no_pd();
    test_a_one_line_cable_keeps_the_old_behaviour_and_never_moves_for_the_fallback();
    test_vbus_up_on_the_first_line_never_moves();
    test_a_forced_or_pinned_line_is_never_moved_by_the_fallback();
    test_a_far_sinks_request_takes_the_pinned_rd_off_and_ends_the_k2s_requests();   // last: each one ends with a detach / Rd off
    test_a_far_sink_downstream_keeps_the_k2_off_the_line_for_vdms_and_resets();
    test_inline_survives_a_detach_and_the_pinned_rd_stays_off_until_the_link_clears_it();
    test_rescan_and_cc_open_are_passive_with_a_far_sink();
    test_the_far_sink_belongs_to_one_attach_for_the_rd_policy();
    test_a_far_sinks_goodcrc_to_the_offers_lets_the_line_go_before_our_request();
    test_a_far_sinks_goodcrc_ends_a_run_start_too();
    test_a_lone_k2_keeps_its_rd_after_an_unanswered_request_and_a_hard_reset();
    test_only_a_sinks_goodcrc_to_the_last_offer_counts();
    test_a_sink_band_level_without_rd_of_our_own_is_no_evidence();
    test_pinned_boot_never_soft_resets_so_no_rd_pair_at_sw_res();   // last: ends with a detach / Rd off
    test_plain_boot_opens_cc_switches_during_sw_res();
    test_a_far_sinks_control_message_is_a_far_pd_message_for_the_over_load_gate();   // last: ends with a detach / reset
    test_lab_pin_clears_when_the_far_end_detaches();            // last: each one ends with a detach / Rd off
    test_a_boot_pin_survives_the_far_end_detaching();
    test_idle_wake_off_by_default_never_presents_rd_on_a_standby_line();   // before the inline / sniff group: those leave a far-sink Request on record that only a detach rebases; each one ends with the setting off, a detach / Rd off
    test_idle_wake_on_holds_one_rd_on_the_standby_line_and_off_releases_it();
    test_idle_wake_off_after_on_leaves_nothing_behind();
    test_floating_cc_line_is_not_attached_and_says_so();
    test_an_unattached_scan_never_blocks_a_pass_and_leaves_no_rd_between_steps();
    test_a_switch_write_between_scan_steps_starts_the_scan_over();
    test_toggling_port_is_not_logged_as_a_floating_line();
    test_dual_role_verdict_is_logged_once_per_port();
    test_rp_with_a_load_still_attaches_through_the_rd_probe();
    test_floating_world_with_vbus_up_is_never_probed();
    test_floating_world_boot_scan_asks_the_monitor_for_vbus();
    test_rig_with_the_setting_off_keeps_the_dark_attach_as_before();   // each rig case ends with a detach and the setting off
    test_rig_with_vbus_up_is_not_a_dark_attach();
    test_rig_dark_attach_does_not_block_the_idle_wake_turned_on_afterwards();
    test_rig_with_the_setting_on_releases_the_dark_attach_and_keeps_one_rd();
    test_wake2_the_scan_during_the_hold_never_attaches_the_bias_line();   // idle-wake-2 replay: each case ends with a detach and the setting off
    test_wake2_levels_fed_right_after_an_rd_release_are_not_open_levels();
    test_wake2_the_open_level_of_the_held_line_is_not_overwritten_under_our_rd();
    test_wake2_an_unanswered_hold_re_reads_and_follows_the_signature_to_the_other_line();
    test_wake_vs_test_the_run_owner_keeps_the_wake_off_through_the_unit_gaps();   // wake-vs-test replay: each case ends with a detach
    test_wake_vs_test_run_owner_blocks_the_hold_and_releases_it_at_the_end();
    test_wake_vs_test_a_wake_made_attach_with_caps_is_not_dark_after_the_units_reset();
    test_wake_vs_test_turning_the_setting_off_drops_a_wake_made_attach();
    test_wake_vs_test_setting_off_leaves_a_run_start_rd_alone();
    test_alone_phone_identify_starts_and_presents_rd_only();
    test_alone_phone_identify_starts_while_still_attached();
    test_identify_started_log_format_when_not_alone();
    test_charger_alone_identify_refused_as_today();
    test_reread_presents_rd_on_a_dual_role_or_waiting_port();
    test_alone_identify_waits_for_ready_before_the_first_vdm();
    test_alone_identify_timeout_refuses_and_releases_the_line();
    test_alone_identify_end_releases_the_line_and_the_result_survives();
    test_alone_identify_on_a_stale_cc_requests_pdo1_and_waits();
    test_alone_identify_on_a_stale_cc_drops_rd_after_the_release();
    test_alone_identify_wait_refuses_when_inline_latches();
    test_alone_identify_wait_refuses_on_detach();
    test_alone_identify_wait_starts_after_the_verdict_changes();
    test_reread_housekeeping_holds_rd_while_identify_runs();
    test_identify_svids_and_alone_hold_preserved_across_charger_wake();
    test_inline_identify_refused_even_confirmed();          // last: each inline case ends with a detach
    test_inline_hard_reset_only_with_the_lab_flag();
    test_inline_handback_drops_rd_and_the_reset_reaches_the_chip();
    test_inline_get_source_caps_refused_even_confirmed();
    test_inline_vconn_scan_refused_even_confirmed();
    test_inline_cable_session_refused_even_confirmed();
    test_inline_full_cable_scan_refused();
    test_inline_vdm_probe_refused();
    test_sniffed_caps_while_inline_are_stored_and_a_capless_request_is_never_guessed();   // last: ends with a detach
    test_request_period_is_tracked_and_reset_with_the_attach();                           // last: ends with a detach
    test_alone_scan_records_its_mode();
    test_refused_read_clears_the_last_read();
    test_attached_scan_keeps_rd_and_the_attach_and_tries_one_orientation();
    test_attached_scan_on_cc2_never_puts_vconn_on_cc2();
    test_attached_scan_with_a_cable_on_the_idle_orientation_finds_nothing_and_keeps_the_attach();
    test_attached_scan_logs_a_variant_that_was_acked_but_not_answered_and_tries_the_next();
    test_attached_scan_waits_the_full_window_for_an_acked_variant();
    test_attached_scan_stops_on_a_hard_reset_from_the_source_and_latches_it();   // each one ends with a detach / Rd off
    test_attached_is_selected_from_the_power_monitor_caps_and_sink_when_vbusok_reads_zero();
    test_ra_probe_empty_port_runs_the_plan_and_restores_everything();            // last: each one ends with rp_cleanup()
    test_ra_probe_samples_follow_the_ra_and_report_raw_values_only();
    test_ra_probe_can_keep_pc14_and_pc15_closed_for_the_vconn_phases();
    test_ra_probe_refusals_drive_nothing_and_name_their_reason();
    test_ra_probe_never_puts_vconn_on_a_line_a_source_sits_on();
    test_ra_probe_a_charger_appearing_mid_probe_switches_vconn_off_at_once();
    test_ra_probe_reports_a_restore_that_did_not_land();
    test_silent_cable_alone_reports_where_the_chips_pull_down_is();
    test_a_chipless_cable_and_an_empty_port_get_none_and_a_held_key_is_unclear();
    test_the_verdict_is_not_probed_when_it_cannot_or_need_not_be_taken();    // last: ends with an attached source
    test_inline_interrogation_asks_once_per_question_without_auto_crc();     // starts from attach_inline, ends with a detach
    test_inline_interrogation_spoof_answers_only_inside_the_charger_query_window();   // the same, with the spoof armed
    test_inline_interrogation_never_answers_a_device_vconn_swap();
    test_inline_interrogation_spoof_answers_the_devices_cable_query();
    test_inline_pd_limiter_injects_the_clamped_list_and_sees_the_sink_obey();
    test_pd_limiter_waits_through_a_replug_and_acts_on_a_far_request();
    test_pd_limiter_arm_without_a_heard_list_and_unseeded();
    test_pd_limiter_tx_hr_clears_watch_and_rx_nonempty_guards_tx();
    test_pd_limiter_off_keeps_track_of_the_forged_list_until_the_reset();
    test_stress_soft_reset_goes_out_and_keeps_rd_when_the_source_answers();   // each ends with a detach
    test_stress_soft_reset_to_a_silent_source_asks_for_the_caps_with_rd_kept();
    test_a_request_is_answered_in_the_service_pass_that_reads_it();   // ends with a detach
    test_listen_attach_hears_every_frame_and_transmits_nothing();     // the listen cases: each ends with a detach, Rd off
    test_listen_attach_ends_by_timeout_stop_or_another_owner_and_leaves_rd_off();
    test_listen_attach_refusals_touch_nothing();
    test_listen_attach_forces_a_detach_before_rd_comes_on();           // hardware 2026-11-18: the blink never detached the OnePlus brick
    test_listen_attach_detach_times_out_and_no_detach_skips_it();
    test_listen_attach_dropping_phase_ends_cleanly_and_sends_nothing();
    test_vconn_ocp_cuts_the_cable_read();
    test_vconn_overtemp_cuts_the_cable_read();
    test_status1_fault_bits_without_vconn_trip_nothing();             // ends with a detach
    test_collision_and_rx_full_are_counted();                         // ends with a detach
    test_the_list_is_left_once_the_unused_contract_took_the_rd_off();   // both end with a detach
    test_the_prepared_request_is_matched_by_offer();
    test_the_prepared_request_keeps_its_offer();
    test_bus_check_keeps_the_fast_timing();
    test_bus_check_falls_back_on_a_nak();
    test_bus_check_falls_back_on_a_readback_mismatch();
    test_bus_check_leaves_a_dead_chip_alone();
    test_service_rx_fail_no_spin_and_nack_recovery();
    test_nack_recovery_restores_por_and_flushes_rx();
    test_status1_nack_streak_counts_beside_good_reads();
    test_nack_recovery_counts_and_returns_to_fast();
#if K2_OPPO_PROBE
    test_oppo_dr_swap_mirrors_the_data_role_into_switches1();          // ends with a detach
#endif
    test_stepped_scan_matches_the_blocking_scan();
    test_stepped_read_steps_the_alone_miss_probe();
    test_presence_pulse_steps();
    test_stepped_scan_refusals_and_the_retry();
    test_any_other_chip_access_ends_the_stepped_scan();
    test_a_transmit_mid_read_restarts_it();
    test_cc_cycle_gap_does_not_block();
    test_rescan_does_not_block();
    test_rescan_is_never_cut_short();
    test_rescan_after_cmd_detach_does_nothing();
    test_cmd_detach_ends_a_rescan();
    test_direct_retry_attached_keeps_rd_and_hr_arms_sniff();
    test_cmd_detach_from_20v_opens_the_line_sends_nothing_and_holds();
    test_cmd_detach_twice_says_already_and_keeps_the_time();
    test_cmd_detach_refusals_change_nothing();
    test_pd_attach_after_cmd_detach_puts_one_rd_back_and_negotiates();
    test_pd_attach_after_cmd_detach_without_an_rp_keeps_the_line();
    test_cmd_detach_from_epr_stops_the_keepalive();
    test_cmd_detach_refuses_lone_reads_and_a_run_ends_it();
    test_cmd_detach_survives_the_releases_that_close_a_detach_gap();
    test_a_detached_k2_listens_behind_a_far_sink_and_opens_again();
    test_cmd_detach_ends_the_auto_read_before_it_starts();
    test_cmd_detach_ends_the_auto_read_before_its_first_message();
    test_cmd_detach_ends_the_auto_read_waiting_for_an_answer();
    test_cmd_detach_forgets_a_read_the_link_cut_before_it();
    test_cmd_detach_ends_the_auto_read_between_epr_chunks();
    test_a_charger_test_forgets_the_read_and_a_cancel_reads_it_again();
    test_the_read_after_a_charger_test_waits_for_a_free_link();
    test_a_read_cut_by_start_does_not_say_no_answer();
    test_the_survey_counts_no_answer_only_for_what_it_sent();
    test_cmd_detach_still_refuses_what_the_user_or_host_started();
    test_cmd_detach_refuses_a_read_cable_in_steps();
    test_port_cable_on_an_attached_port_detaches_waits_and_attaches_with_the_ra_first();
    test_port_cable_stays_over_detach_and_attach_and_over_a_source_cut();
    test_port_cable_none_disarms_and_attaches_without_the_ra();
    test_port_cable_leaves_a_spoof_the_user_armed();
    test_port_cable_the_auto_read_runs_after_the_chargers_cable_question();
    test_other_chargers_see_no_vendor_traffic();
    test_the_vendor_question_follows_the_auto_read();
    test_the_vendor_question_waits();
    test_a_hard_reset_on_the_vendor_question();
    test_a_charger_that_power_cycles_on_the_vendor_question();
    test_a_reset_of_our_own_does_not_bar_the_charger();
    test_the_vendor_question_in_a_charger_test();
    test_a_vdm_request_beside_the_accept();
    test_a_vdm_request_beside_the_caps();
    test_what_lands_during_the_answer_is_read_before_the_request();
    test_a_wish_waits_a_pass_behind_the_answer();
    test_the_repeat_counts_from_the_end_of_the_send();
    test_a_list_acked_before_our_soft_reset_is_answered_instead();
    test_a_list_that_ends_as_auto_crc_goes_on_waits_for_its_resend();
    test_a_soft_reset_the_chip_never_sent_gives_way_to_the_list();
    test_the_soft_reset_waits_for_the_resend_only(); test_hold_unanswered_needs_two_unacknowledged_sends();
    test_a_list_from_before_our_soft_reset_is_not_answered();
    test_the_message_id_after_a_soft_reset_nobody_acked();
    test_a_frame_still_arriving_under_a_stale_crc_flag_is_not_read();
    test_the_message_id_after_a_failed_send();
    test_a_k2_fed_by_the_charger_never_asks();
    test_a_replug_is_asked_again();
    test_port_cable_stays_over_a_release();
    test_port_cable_stays_after_an_unused_contract_is_released();
    test_port_cable_is_dropped_on_a_one_wire_cable(); test_port_cable_is_dropped_on_a_port_left_empty();
    test_port_cable_stays_over_a_long_pd_detach(); test_port_cable_is_dropped_when_a_source_sits_behind_its_ra();
    test_port_cable_ends_when_something_else_takes_the_port();
    test_port_cable_pending_attach_is_cancelled_by_detach_and_cleared_by_stop();
    test_cable_asked_is_set_by_an_sop_prime_message_and_cleared_by_a_detach();
    test_ask_takes_over_a_leftover_5v_contract();   // last: it leaves a live Ra-mode attach behind
    test_a_silent_attach_on_a_dark_line_finds_the_other_one_in_time();
    return test_report("test_fusb302_scan");
}

// ROADMAP "PD 0V5.82A" row: Source_Capabilities sniffed on an inline link are stored where the home
// model and state.num_pdos read them, and a Request decoded without its caps is never guessed (no
// voltage, no current - on hardware the PPS bits read as a 5.82 A "max current").
void test_sniffed_caps_while_inline_are_stored_and_a_capless_request_is_never_guessed() {
    passive_attach();
    settle_ms(100);
    fusb302::set_inline(true);
    push_frame(0xE0, hdr(2, 1, false), {0x1001912Cu});                     // the phone's Request, no caps yet
    service_ms(10);
    CHECK_EQ(fusb302::contract().valid, true);
    CHECK_EQ(fusb302::contract().mv, 0);                                   // unknown: never a guessed layout
    CHECK_EQ(fusb302::contract().max_ma, 0);
    push_frame(0xE0, hdr(1, 2, true), {0x0001912Cu, 0x0002914Bu});         // Source_Capabilities sniffed inline
    service_ms(10);
    CHECK_EQ(fusb302::caps().valid, true);                                 // stored where state.num_pdos reads it
    CHECK_EQ(fusb302::caps().num_pdos, 2);
    push_frame(0xE0, hdr(2, 1, false), {0x1001912Cu});                     // the next Request decodes with the caps
    service_ms(10);
    CHECK_EQ(fusb302::contract().mv, 5000);
    CHECK_EQ(fusb302::contract().max_ma, 3000);
    fusb302::set_inline(false);
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// The Request period feeds the PPS keep-alive label on the home footer (<= 10 s with no caps).
void test_request_period_is_tracked_and_reset_with_the_attach() {
    passive_attach();
    settle_ms(100);
    push_frame(0xE0, hdr(2, 1, false), {0x1001912Cu});
    service_ms(1);
    CHECK_EQ(fusb302::request_period_ms(), 0);                             // one Request: no period yet
    g_ms += 500;
    push_frame(0xE0, hdr(2, 1, false), {0x1001912Cu});
    service_ms(1);
    CHECK_EQ(fusb302::request_period_ms() >= 500 && fusb302::request_period_ms() <= 520, true);
    g_reg[0x40] = 0x00;                                                    // the source leaves: detach
    settle_ms(2000);
    CHECK_EQ(fusb302::request_period_ms(), 0);                             // a new attach starts over
    clean_up_rd_tests();
    power_cycle_forget_pin();
}

// ---- inline interrogation (k2/pd/pd_interrogate.hpp) on the fake chip: the only inline transmitter ----

// Every SOP frame header loaded into the TX FIFO, in order (from the FIFO log lines).
std::vector<unsigned> tx_headers() {
    std::vector<unsigned> out;
    for (const std::string& s : g_log) {
        if (s.rfind("FIFO 12 12 12 13 ", 0) != 0) continue;
        const unsigned lo = unsigned(std::stoul(s.substr(20, 2), nullptr, 16)), hi = unsigned(std::stoul(s.substr(23, 2), nullptr, 16));
        out.push_back(lo | (hi << 8));
    }
    return out;
}

// The Canon on its own charger: a fresh contract sniffed, the device asked with the next MessageID, each
// question sent once with the chip's retries off and Auto-CRC never on, the device's answers taken; a stop sends the final
// Hard Reset. Red first: the driver had no inline transmitter at all.
void test_inline_interrogation_asks_once_per_question_without_auto_crc() {
    attach_inline();
    // refused without the confirm, and never without the inline latch
    pd::IqFacts f;
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::NeedConfirm));
    f.confirmed = true;
    fusb302::set_inline(false);
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::NotInline));
    fusb302::set_inline(true);
    f.busy = true;   // the caller's owners (charger test, SVOOC, PD Stress)
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::Busy));
    f.busy = false;
    // the contract, as the K2 sniffs it: caps id 0, Request id 0, Accept id 1, PS_RDY id 2
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(2);
    g_log.clear(); g_usb.clear();
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::None));
    CHECK_EQ(fusb302::interrogate_running(), true);
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::Running));   // one at a time
    const unsigned delays_before = g_delay_ms_calls;
    for (int i = 0; i < 600 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    std::vector<unsigned> h = tx_headers();
    CHECK_EQ(h.size(), 1u);
    CHECK_EQ(g_delay_ms_calls, delays_before);                             // the wait after the frame is timed on micros(), not on delay_ms()
    CHECK_EQ(hard_reset_written(), false);                                 // a fresh contract: no first reset
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 9) & 7, 3u);                        // the source's next MessageID
    CHECK_EQ(h.empty() ? 0u : h[0] & 0x1F, 8u);                            // Get_Sink_Cap first: the VDMs go last (a source can reset on one)
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 8) & 1, 1u);                        // as the source
    const int ctl3_off = find_from("W 09=00");
    CHECK_EQ(ctl3_off >= 0, true);                                         // chip retries off for this frame
    CHECK_EQ(find_from("W 09=07", std::size_t(ctl3_off < 0 ? 0 : ctl3_off)) > ctl3_off, true);   // and back after it
    for (const std::string& s : g_log)                                     // Auto-CRC (SWITCHES1 bit 2) never on
        if (s.rfind("W 03=", 0) == 0) CHECK_EQ((std::stoul(s.substr(5), nullptr, 16) & 0x04u), 0u);
    // the device answers (sink role): its Sink_Capabilities, then the next question goes out with the next id
    push_frame(0xE0, hdr(1, 0, false, 3), {});                             // its GoodCRC
    push_frame(0xE0, std::uint16_t(hdr(4, 1, false, 1)), {0x0001912Cu});
    for (int i = 0; i < 400 && tx_headers().size() < 2; i++) { g_ms += 1; fusb302::service(); }
    h = tx_headers();
    CHECK_EQ(h.size(), 2u);
    CHECK_EQ(h.size() < 2 ? 0u : (h[1] >> 9) & 7, 4u);
    CHECK_EQ(h.size() < 2 ? 0u : h[1] & 0x1F, 22u);                        // Get_Sink_Cap_Extended
    CHECK_EQ(fusb302::interrogate_status().num_sink_pdos, 1u);
    CHECK_EQ(fusb302::interrogate_status().sink_pdos[0], 0x0001912Cu);
    // a stop owes the final Hard Reset (a question went out)
    fusb302::sink_vbus(5000);
    fusb302::poll();                                                       // the detach rule has seen VBUS up
    fusb302::interrogate_abort();
    for (int i = 0; i < 50 && !hard_reset_written(); i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(hard_reset_written(), true);
    CHECK_EQ(usb_has("[IQ] t="), true);
    // the charger drops VBUS for longer than the 1 s detach rule while it recovers: no detach, the run waits for its contract
    for (int i = 0; i < 75; i++) { g_ms += 20; fusb302::sink_vbus(0); fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc() != 0, true);
    CHECK_EQ(fusb302::interrogate_running(), true);
    // no renegotiation follows in this fake: the run ends on its own, and a detach ends whatever is left
    for (int i = 0; i < 400 && fusb302::interrogate_running(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::interrogate_running(), false);
    CHECK_EQ(usb_has("[IQ] end "), true);
    end_inline_case();
}

// With a spoof run the first Hard Reset is never skipped, the charger's SOP' Discover Identity (seen with Auto-CRC off, no answer
// yet) opens a short window in which Auto-CRC goes on and the hook answers the retry, and the window closes at once after the answer
// (no 300 ms linger). Outside the window the hook never hears SOP' inline. Red first: inline the hook was never called at all and the
// armed spoof held Auto-CRC on for the whole run.
static int g_spoof_hook_n = 0;
void spoof_run_hook(std::uint8_t sop, std::uint16_t, std::span<const std::uint8_t>) {
    if (sop != 1) return;
    g_spoof_hook_n++;
    const std::array<std::uint8_t, 10> accept = {0x12, 0x12, 0x1B, 0x1B, 0x82, 0x43, 0x01, 0xFF, 0x14, 0xFE};
    fusb302::send_sop_prime_frame(accept);
}
void test_inline_interrogation_spoof_answers_only_inside_the_charger_query_window() {
    attach_inline();
    pd::IqFacts f;
    f.confirmed = true;
    f.spoof = true;
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(2);
    g_log.clear(); g_usb.clear();
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::None));
    fusb302::set_sop_prime_hook(&spoof_run_hook);   // the run's own arm (twin_hw) comes after a successful start
    g_spoof_hook_n = 0;
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::Running));
    for (int i = 0; i < 200 && !hard_reset_written(); i++) service_ms(1);
    CHECK_EQ(hard_reset_written(), true);           // a fresh contract was sniffed, the spoof run resets anyway
    CHECK_EQ(auto_crc(), false);                    // no window yet: the armed hook holds nothing on
    // the charger asks the cable, a Discover Identity request on SOP' (VDM header 0xFF008001): not acknowledged, not answered
    push_frame(0xC0, 0x118F, {0xFF008001u});
    service_ms(1);
    CHECK_EQ(int(fusb302::interrogate_status().sopp_queries), 1);
    CHECK_EQ(g_spoof_hook_n, 0);
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(auto_crc(), true);                     // the window is open: the chip acknowledges the retry
    push_frame(0xC0, 0x118F, {0xFF008001u});        // the retry
    service_ms(2);
    CHECK_EQ(g_spoof_hook_n, 1);
    CHECK_EQ(int(fusb302::interrogate_status().sopp_replies), 1);
    for (int i = 0; i < 40; i++) { g_ms += 5; fusb302::poll(); fusb302::service(); }   // 200 ms: the 60 ms window after the answer is over
    CHECK_EQ(auto_crc(), false);                    // closed at once, not after the 300 ms linger
    push_frame(0xC0, 0x118F, {0xFF008001u});        // a query outside any window: counted, never answered
    service_ms(2);
    CHECK_EQ(g_spoof_hook_n, 1);
    fusb302::interrogate_abort();
    fusb302::set_sop_prime_hook(nullptr);
    for (int i = 0; i < 400 && fusb302::interrogate_running(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_inline_case();
}

// Hardware 2026-11-13 (laptop behind a 6-PDO charger): 125 ms after our Get_Sink_Cap the laptop sent VCONN_Swap to the charger and
// 3.7 ms later the K2 itself transmitted Not_Supported as the sink (the VCONN handler answers every VCONN_Swap it is fed). The
// charger got a second answer, reset, and the run blamed its own question. Inline the K2 transmits only the run's questions,
// resets and SOP' spoof replies: the device's own conversation with the charger gets no answer from us. Red first: the sink-role
// Not_Supported (type 16, power role sink) went out.
void test_inline_interrogation_never_answers_a_device_vconn_swap() {
    attach_inline();
    pd::IqFacts f;
    f.confirmed = true;
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(2);
    g_log.clear(); g_usb.clear();
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::None));
    for (int i = 0; i < 600 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(tx_headers().size(), 1u);              // Get_Sink_Cap, as the source
    service_ms(100);
    push_frame(0xE0, hdr(11, 0, false, 0), {});     // the laptop's VCONN_Swap to the charger (sink / UFP)
    service_ms(30);
    unsigned sink_role_tx = 0;
    for (unsigned h : tx_headers()) sink_role_tx += ((h >> 8) & 1) == 0;
    CHECK_EQ(sink_role_tx, 0u);                     // never a frame as the sink
    CHECK_EQ(usb_has("[VCONN] TX"), false);
    fusb302::interrogate_abort();
    for (int i = 0; i < 400 && fusb302::interrogate_running(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_inline_case();
}

// Hardware 2026-11-13 (chipless cable charger -> K2, K2 top plug into a laptop): after its own VCONN_Swap the laptop, as the VCONN
// source, queried the cable on SOP' (three Soft_Resets, then Discover Identity with id 1..6, each frame sent three times) and nobody
// answered. The CC wire is shared, so a query from the device side looks like the charger's: it opens the same window. The
// Soft_Reset opens it (the spoof Accepts the retry), the Discover Identity that follows is answered, and the K2 sends nothing on
// SOP without the window. Red first: only a Discover Identity opened the window, so the Soft_Reset retry went unanswered.
void test_inline_interrogation_spoof_answers_the_devices_cable_query() {
    attach_inline();
    pd::IqFacts f;
    f.confirmed = true;
    f.spoof = true;
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(2);
    g_log.clear(); g_usb.clear();
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::None));
    fusb302::set_sop_prime_hook(&spoof_run_hook);
    g_spoof_hook_n = 0;
    CHECK_EQ(int(fusb302::interrogate_start(f)), int(pd::IqRefusal::Running));
    for (int i = 0; i < 200 && !hard_reset_written(); i++) service_ms(1);
    CHECK_EQ(hard_reset_written(), true);
    const std::size_t sop_tx = tx_headers().size();
    // the laptop (DFP, VCONN source): Soft_Reset on SOP', id 0 (the first frame is unacknowledged and opens the window)
    push_frame(0xC0, 0x00AD, {});
    service_ms(1);
    CHECK_EQ(g_spoof_hook_n, 0);
    CHECK_EQ(int(fusb302::interrogate_status().sopp_queries), 0);   // a reset is no Discover Identity
    for (int i = 0; i < 5; i++) { g_ms += 1; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(auto_crc(), true);
    push_frame(0xC0, 0x00AD, {});                                    // its retry: acknowledged, answered with the cable's Accept
    service_ms(2);
    CHECK_EQ(g_spoof_hook_n, 1);
    // its Discover Identity (id 1, DFP) comes ~50 ms later: the window is still open, so the first frame is already answered
    service_ms(20);
    push_frame(0xC0, 0x12AF, {0xFF008001u});
    service_ms(2);
    CHECK_EQ(int(fusb302::interrogate_status().sopp_queries), 1);
    CHECK_EQ(g_spoof_hook_n, 2);
    CHECK_EQ(int(fusb302::interrogate_status().sopp_replies), 2);
    CHECK_EQ(tx_headers().size(), sop_tx);                           // nothing went out on SOP: only SOP' frames, from the spoof
    fusb302::interrogate_abort();
    fusb302::set_sop_prime_hook(nullptr);
    for (int i = 0; i < 400 && fusb302::interrogate_running(); i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    end_inline_case();
}

// ---- PD limiter (k2/pd/pd_limiter.hpp) on the fake chip: the second inline transmitter ----

// The data objects of the n-th frame loaded into the TX FIFO (tokens: 4 sync, PACKSYM, header lo/hi, then the objects).
std::vector<std::uint32_t> tx_objects(std::size_t n) {
    std::size_t seen = 0;
    for (const std::string& s : g_log) {
        if (s.rfind("FIFO 12 12 12 13 ", 0) != 0) continue;
        if (seen++ != n) continue;
        std::vector<unsigned> b;
        for (std::size_t i = 5; i + 1 < s.size(); i += 3) b.push_back(unsigned(std::stoul(s.substr(i, 2), nullptr, 16)));
        const unsigned num = (b[6] >> 4) & 7;
        std::vector<std::uint32_t> out;
        for (unsigned k = 0; k < num && 7 + 4 * k + 3 < b.size(); k++)
            out.push_back(b[7 + 4 * k] | (b[8 + 4 * k] << 8) | (b[9 + 4 * k] << 16) | (std::uint32_t(b[10 + 4 * k]) << 24));
        return out;
    }
    return {};
}

// Charger -> K2 -> sink at 15 V 3 A (45 W), limit 30 W: once PS_RDY has gone by and the line is quiet the K2 speaks as the source,
// same two objects, the 15 V one at 2 A, with the sink's newest id (the charger drops it as a retry). The sink's next Request inside
// the limit and the charger's Accept and PS_RDY are the proof; the log says so. Refused outside 5..100 W; a charger detach only makes it wait.
void test_inline_pd_limiter_injects_the_clamped_list_and_sees_the_sink_obey() {
    attach_inline();
    pd::LimFacts f;
    CHECK_EQ(int(fusb302::limit_arm(1000, f)), int(pd::LimRefusal::BadLimit));
    f.busy = true;
    CHECK_EQ(int(fusb302::limit_arm(30000, f)), int(pd::LimRefusal::Busy));
    f.busy = false;
    CHECK_EQ(fusb302::limit_armed(), false);
    CHECK_EQ(int(fusb302::limit_arm(30000, f)), int(pd::LimRefusal::None));
    CHECK_EQ(fusb302::limit_armed(), true);
    g_log.clear(); g_usb.clear();
    // the charger's contract: caps id 0, Request, Accept id 1, PS_RDY id 2
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(2);
    CHECK_EQ(tx_headers().size(), 0u);                                   // nothing before the quiet time has run
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    const std::vector<unsigned> h = tx_headers();
    CHECK_EQ(h.size(), 1u);
    CHECK_EQ(h.empty() ? 0u : h[0] & 0x1F, 1u);                          // Source_Capabilities
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 12) & 7, 1u);                     // 15 V 3 A (45 W > 30 W) removed from tail
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 8) & 1, 1u);                      // as the source
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 9) & 7, 0u);                      // the sink's Request id 0
    const std::vector<std::uint32_t> o = tx_objects(0);
    CHECK_EQ(o.size(), 1u);
    CHECK_EQ(o.empty() ? 0u : o[0], 0x0A01912Cu);                        // 5 V 3 A kept cleanly
    for (const std::string& s : g_log)                                   // Auto-CRC (SWITCHES1 bit 2) never on
        if (s.rfind("W 03=", 0) == 0) CHECK_EQ((std::stoul(s.substr(5), nullptr, 16) & 0x04u), 0u);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));
    CHECK_EQ(int(fusb302::limit_status().injections), 1);
    // the sink asks inside the removed/capped limit (position 1, 5 V 3 A): verified
    push_frame(0xE0, hdr(2, 1, false, 1), {0x1004B12Cu});
    service_ms(3);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));   // the charger has not taken it yet
    push_frame(0xE0, hdr(3, 0, true, 3), {});
    push_frame(0xE0, hdr(6, 0, true, 4), {});
    service_ms(3);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Limited));
    CHECK_EQ(fusb302::limit_status().req_mw, 15000u);
    CHECK_EQ(usb_has("[LIM] "), true);
    CHECK_EQ(usb_has("MessageID 0 (the sink's newest)"), true);
    CHECK_EQ(usb_has("sink Request pos 1"), true);
    fusb302::limit_disarm();
    service_ms(3);
    CHECK_EQ(fusb302::limit_armed(), false);
    CHECK_EQ(int(fusb302::limit_status().why), int(pd::LimWhy::User));
    CHECK_EQ(usb_has("off: turned off"), true);
    // armed again with a 2 A current cap, a detach only makes it wait: the limit stays, the state goes back to Armed
    pd::LimConfig a2{}; a2.fixed.max_ma = 2000;
    g_usb.clear();
    CHECK_EQ(int(fusb302::limit_arm(a2, f)), int(pd::LimRefusal::None));
    CHECK_EQ(usb_has("armed: limit 0 mW"), false);
    CHECK_EQ(usb_has("armed: 2A"), true);
    end_inline_case();
    CHECK_EQ(fusb302::limit_armed(), true);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    CHECK_EQ(fusb302::limit_status().cfg.fixed.max_ma, 2000u);
    fusb302::limit_disarm();
    service_ms(3);
    CHECK_EQ(fusb302::limit_armed(), false);
}

// The contract of a far sink as the wire showed it in hardware test 1 (caps retried three times, the sink's Request, Accept,
// PS_RDY sent twice), pushed with no inline latch: the Request alone proves the sink behind the K2.
static void push_far_contract(std::uint8_t id0) {
    for (std::uint8_t k = 0; k < 3; k++) push_frame(0xE0, hdr(1, 2, true, std::uint8_t(id0 + k)), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});                    // position 2: 15 V 3 A
    push_frame(0xE0, hdr(3, 0, true, std::uint8_t(id0 + 3)), {});
    push_frame(0xE0, hdr(6, 0, true, std::uint8_t(id0 + 4)), {});
    push_frame(0xE0, hdr(6, 0, true, std::uint8_t(id0 + 5)), {});
}

// Hardware test 1 (2026-11-23): armed, then a link reset; the replugged attach had no inline latch but the sink's Request was on
// the wire. The limiter must still be armed after the detach, act on the far Request alone, and (armed on an attach that already
// holds the contract) limit it at once. Nothing attached is no refusal either.
void test_pd_limiter_waits_through_a_replug_and_acts_on_a_far_request() {
    pd::LimFacts f;
    // nothing attached: armed, waiting
    fusb302::set_inline(false);
    reset_world();
    fusb302::init();
    attach_on_cc1();                                                         // a detach rebases the far-sink counter, as in the field
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::active_cc(), 0);
    CHECK_EQ(int(fusb302::limit_arm(10000, f)), int(pd::LimRefusal::None));
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    // a passive attach (no inline latch), the far sink's contract: forged from the wire alone
    attach_on_cc1();
    CHECK_EQ(fusb302::inline_mode(), false);
    g_log.clear(); g_usb.clear();
    push_far_contract(0);
    service_ms(2);
    CHECK_EQ(tx_headers().size(), 0u);
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    std::vector<unsigned> h = tx_headers();
    CHECK_EQ(h.size(), 1u);
    CHECK_EQ(h.empty() ? 0u : h[0] & 0x1F, 1u);                              // Source_Capabilities
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 9) & 7, 0u);                          // the sink's Request id 0
    const std::vector<std::uint32_t> o = tx_objects(0);
    CHECK_EQ(o.size(), 1u);
    CHECK_EQ(o.empty() ? 0u : o[0], 0x0A0190C8u);                            // 5 V 3 A -> 2 A (10 W), 15 V removed
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));
    CHECK_EQ(usb_has("forged list 1"), true);
    // the sink obeys at 5 V 2 A (Limited) before unplugging
    push_frame(0xE0, hdr(2, 1, false, 1), {0x100320C8u});
    push_frame(0xE0, hdr(3, 0, true, 6), {});
    push_frame(0xE0, hdr(6, 0, true, 7), {});
    service_ms(3);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Limited));
    // the replug: the line goes quiet, a detach; the limit waits, injections count on
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::limit_armed(), true);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    CHECK_EQ(usb_has("off: detached"), false);
    // the new attach, again with no latch: forged again
    attach_on_cc1();
    g_log.clear(); g_usb.clear();
    push_far_contract(0);
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 10; fusb302::service(); }
    CHECK_EQ(tx_headers().size(), 1u);
    CHECK_EQ(int(fusb302::limit_status().injections), 2);
    fusb302::limit_disarm();
    service_ms(3);

    // armed on an attach that already holds the contract: limited at once, no replug
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    attach_on_cc1();
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(30);
    CHECK_EQ(tx_headers().size(), 0u);                                       // not armed: nothing sent
    CHECK_EQ(int(fusb302::limit_arm(10000, f)), int(pd::LimRefusal::None));
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Pending));
    CHECK_EQ(fusb302::limit_status().req_pos, 2);
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    h = tx_headers();
    CHECK_EQ(h.size(), 1u);
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 9) & 7, 0u);                          // the sink's Request id 0
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));
    fusb302::limit_disarm();
    service_ms(3);
    end_inline_case();
}

// Hardware test 2 (2026-11-23): arming with the phone already in a contract. With no frame heard the seed is empty and the
// limiter waits; a Request heard on a join with no list this attach must not seed from the previous attach's list (the sniffer
// forgets the old link on a detach). After a link reset the picker arms unseeded: the sniffer still holds the old contract.
void test_pd_limiter_arm_without_a_heard_list_and_unseeded() {
    pd::LimFacts f;
    attach_inline();
    g_log.clear(); g_usb.clear();
    service_ms(5);                                                           // joined mid-contract: no frame heard
    CHECK_EQ(int(fusb302::limit_arm(10000, f)), int(pd::LimRefusal::None));
    service_ms(300);
    CHECK_EQ(tx_headers().size(), 0u);                                       // nothing to clamp: the K2 stays quiet
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    fusb302::limit_disarm();
    service_ms(3);
    // another attach: a full contract is sniffed, the charger goes, the next one is joined mid-contract (a Request, no list heard)
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(30);
    end_inline_case();
    attach_inline();
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(5);
    CHECK_EQ(int(fusb302::limit_arm(10000, f)), int(pd::LimRefusal::None));
    service_ms(300);
    CHECK_EQ(tx_headers().size(), 0u);                                       // the old link's list is not the new charger's
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    fusb302::limit_disarm();
    service_ms(3);
    // the unseeded arm never starts from the sniffer's old contract
    end_inline_case();
    attach_inline();
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(30);
    CHECK_EQ(int(fusb302::limit_arm(10000, f, false)), int(pd::LimRefusal::None));
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));   // seeded it would be Pending
    CHECK_EQ(fusb302::limit_status().req_pos, 0);
    service_ms(300);
    CHECK_EQ(tx_headers().size(), 0u);                                       // the sniffer's old contract is not acted on
    // the renegotiation after the link reset: a fresh list, Request, Accept, PS_RDY -> one clamped injection
    push_frame(0xE0, hdr(1, 2, true, 3), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 4), {});
    push_frame(0xE0, hdr(6, 0, true, 5), {});
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(tx_headers().size(), 1u);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));
    fusb302::limit_disarm();
    service_ms(3);
    end_inline_case();
}

// TX Hard Reset clears iq().watch() so a seeded arm after it stays Armed; !g_st.rx_nonempty guards limiter TX injection.
void test_pd_limiter_tx_hr_clears_watch_and_rx_nonempty_guards_tx() {
    pd::LimFacts f;
    attach_inline();
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(30);
    // TX Hard Reset clears iq().watch(): a seeded limit_arm afterwards must not see the old contract.
    CHECK_EQ(fusb302::sink_hard_reset(true), true);
    service_ms(10);
    CHECK_EQ(int(fusb302::limit_arm(10000, f, true)), int(pd::LimRefusal::None));
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Armed));
    service_ms(100);
    CHECK_EQ(tx_headers().size(), 0u);
    fusb302::limit_disarm();
    service_ms(3);
    end_inline_case();

    // !g_st.rx_nonempty guards limiter TX injection: >32 SOP' frames leave g_st.rx_nonempty=true on the first service() pass (8 passes * 4 pkts).
    attach_inline();
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(60);
    CHECK_EQ(int(fusb302::limit_arm(10000, f, true)), int(pd::LimRefusal::None));
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Pending));
    g_log.clear();
    for (int i = 0; i < 33; i++) push_frame(0xC0, 0x0101, {});   // SOP' frames leave lim().last_at_ untouched
    g_ms += 1;
    fusb302::service();
    CHECK_EQ(tx_headers().size(), 0u);   // g_st.rx_nonempty was still true after 8 passes * 4 pkts
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Pending));
    g_ms += 1;
    fusb302::service();                  // drains the 33rd packet -> g_st.rx_nonempty=false -> injects
    CHECK_EQ(tx_headers().size(), 1u);
    CHECK_EQ(int(fusb302::limit_status().state), int(pd::LimState::Injected));
    fusb302::limit_disarm();
    service_ms(3);
    end_inline_case();
}

// Hardware 2026-11-24: `pd-limit off` left the sink on its limited contract. Off is only real once the sink has the charger's own
// list: the driver remembers that a forged list is still out after the stop, the inline Hard Reset the off path sends goes out, and
// the renegotiation after it passes untouched (no forged frame) and clears the mark.
void test_pd_limiter_off_keeps_track_of_the_forged_list_until_the_reset() {
    pd::LimFacts f;
    attach_inline();
    CHECK_EQ(int(fusb302::limit_arm(30000, f)), int(pd::LimRefusal::None));
    g_log.clear(); g_usb.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    for (int i = 0; i < 100 && tx_headers().empty(); i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(tx_headers().size(), 1u);
    CHECK_EQ(fusb302::limit_holds_sink(), true);
    push_frame(0xE0, hdr(2, 1, false, 1), {0x1004B12Cu});                    // the sink obeys: 5 V 3 A
    service_ms(3);
    fusb302::limit_disarm();
    service_ms(3);
    CHECK_EQ(fusb302::limit_armed(), false);
    CHECK_EQ(fusb302::limit_holds_sink(), true);                             // off, the sink still on our list
    g_log.clear(); g_usb.clear();
    CHECK_EQ(fusb302::sink_hard_reset(true), true);                          // the off path's reset
    service_ms(10);
    CHECK_EQ(hard_reset_written(), true);
    g_log.clear();
    push_frame(0xE0, hdr(1, 2, true, 0), {0x0A01912Cu, 0x0004B12Cu});        // the charger's own list after the reset
    push_frame(0xE0, hdr(2, 1, false, 0), {0x2204B12Cu});                    // the sink takes 15 V 3 A again
    push_frame(0xE0, hdr(3, 0, true, 1), {});
    push_frame(0xE0, hdr(6, 0, true, 2), {});
    service_ms(700);
    CHECK_EQ(tx_headers().size(), 0u);                                       // nothing forged
    CHECK_EQ(fusb302::limit_holds_sink(), false);
    end_inline_case();
}

// ---- A request that meets a new attach (UGREEN 65W, hardware 2026-12-24) ----
// The contract nobody used ended, the Rd went off and VBUS was still up: the list in hand is of an attach the charger has left.
void test_the_list_is_left_once_the_unused_contract_took_the_rd_off() {
    start_attach_to_ready();
    CHECK_EQ(fusb302::list_left(), false);
    fusb302::rd_for_run(false);
    release_to_5v();
    CHECK_EQ(fusb302::list_left(), false);                                // a contract of ours stands
    for (int i = 0; i < 2000 && sw0_rd() != 0; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::caps().valid, true);
    CHECK_EQ(fusb302::list_left(), true);
    fusb302::unit_attach(false);                                          // our Rd again: the old list is forgotten
    CHECK_EQ(fusb302::caps().valid, false);
    CHECK_EQ(fusb302::list_left(), false);
    clean_up_rd_tests();
}

// The prepare (caps heard without our GoodCRC) opens CC for new caps: the level is answered where the new list has it, and with
// the K2's own 5 V when it has it nowhere, never with the old position's new level.
void test_the_prepared_request_is_matched_by_offer() {
    for (const int pos : {3, 0}) {
        passive_attach();
        send_caps_5v_9v(0);
        service_ms(5);
        fusb302::sink_set_cap(20000);
        g_txfifo.clear();
        CHECK_EQ(int(fusb302::sink_request({2, 0, 0}, true)), int(pd::Err::Ok));   // 9 V, at 2
        bool refed = false;
        for (int i = 0; i < 300 && !request_on_the_wire(); i++) {
            g_ms += 1;
            fusb302::poll();
            fusb302::service();
            if (!refed && usb_has("CC closed")) {
                refed = true;   // 5 / 15 / 9 V, or 5 / 15 V
                if (pos) push_frame(0xE0, std::uint16_t(0x3001 | (2u << 6) | (1u << 9)), {0x0801912Cu, 0x0004B12Cu, 0x0002D12Cu});
                else push_frame(0xE0, std::uint16_t(0x2001 | (2u << 6) | (1u << 9)), {0x0801912Cu, 0x0004B12Cu});
            }
        }
        CHECK_EQ(request_on_the_wire(), true);
        push_frame(0xE0, ctl_msg(3, 2), {});
        push_frame(0xE0, ctl_msg(6, 3), {});
        service_ms(30);
        CHECK_EQ(int(fusb302::sink_status().pos), pos ? pos : 1);
        CHECK_EQ(int(fusb302::sink_status().mv), pos ? 9000 : 5000);
        CHECK_EQ(fusb302::sink_status().auto_hold, pos == 0);
        clean_up_rd_tests();
    }
}

// Two ranges hold the asked voltage: the prepare's answer keeps the asked offer, never the first range that fits. With the offer gone,
// only one with the asked current will do.
void test_the_prepared_request_keeps_its_offer() {
    constexpr std::uint32_t k5v = 0x0801912Cu, k9v = 0x0002D12Cu;
    const auto pps = [](unsigned hi, unsigned ma) { return 0xC0000000u | (hi / 100) << 17 | (3300 / 100) << 8 | ma / 50; };
    const std::uint32_t weak = pps(5900, 3000), strong = pps(11000, 5000);
    struct { std::uint32_t list[3]; int pos; } const k[] = {
        {{k5v, weak, strong}, 3},             // unchanged: position 3
        {{k5v, strong, weak}, 2},             // moved
        {{k5v, weak, pps(16000, 5000)}, 3},   // another offer with the current
        {{k5v, weak, k9v}, 1},                // 3 A is not the 5 A asked: the K2's own 5 V
    };
    for (const auto& c : k) {
        passive_attach();
        const auto feed = [&](const std::uint32_t (&l)[3], unsigned id) {
            push_frame(0xE0, std::uint16_t(0x3001 | (2u << 6) | (id << 9)), {l[0], l[1], l[2]});
        };
        feed(k[0].list, 0);
        service_ms(5);
        fusb302::sink_set_cap(20000);
        g_txfifo.clear();
        CHECK_EQ(int(fusb302::sink_request({3, 5500, 5000}, true)), int(pd::Err::Ok));
        bool refed = false;
        for (int i = 0; i < 300 && !request_on_the_wire(); i++) {
            g_ms += 1;
            fusb302::poll();
            fusb302::service();
            if (!refed && usb_has("CC closed")) { refed = true; feed(c.list, 1); }
        }
        CHECK_EQ(request_on_the_wire(), true);
        const std::uint32_t rdo = request_rdo();
        CHECK_EQ(int(rdo >> 28 & 7), c.pos);
        if (c.pos != 1) CHECK_EQ(int(rdo & 0x7F) * 50, 5000);
        clean_up_rd_tests();
    }
}

// ---- PD Stress Soft_Reset on a live contract (ROADMAP "PD Stress softreset unplugs the charger", Xiaomi 20K bank, 2026-11-12) ----
// The tool's Soft_Reset drops the hold and leaves the sink Idle at once. Nothing else held the line (a passive attach, a held
// trigger contract, no run, no re-read), so the demand fell in the same tick: transmit() refused the queued Soft_Reset ("TX
// refused (passive): type 13") and the Rd gate took Rd off 300 ms later; the source saw a detach and cut VBUS.
bool sent_ctl(unsigned type) {
    for (unsigned h : tx_headers())
        if ((h & 0x1F) == type && ((h >> 12) & 7) == 0) return true;
    return false;
}
// A passive attach, then a held trigger contract at 5 V answered by the source (Accept, PS_RDY).
void stress_held_contract() {
    passive_attach();
    g_auto_txsent = true;
    send_caps_5v_9v(0);
    service_ms(5);
    g_txfifo.clear();
    CHECK_EQ(int(fusb302::sink_request({.pos = 1}, true)), int(pd::Err::Ok));
    bool refed = false;
    for (int i = 0; i < 300 && !request_on_the_wire(); i++) {
        g_ms += 1;
        fusb302::poll();
        fusb302::service();
        if (!refed && usb_has("CC closed")) { refed = true; send_caps_5v_9v(1); }   // the source re-announces to the new sink
    }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 2), {});
    push_frame(0xE0, ctl_msg(6, 3), {});
    service_ms(30);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(fusb302::sink_status().held, true);
    CHECK_EQ(sw0_rd() != 0, true);
}
void stress_end() {
    g_auto_txsent = false;
    end_start_test();
}

void test_stress_soft_reset_goes_out_and_keeps_rd_when_the_source_answers() {
    stress_held_contract();
    g_log.clear();
    g_txfifo.clear();
    CHECK_EQ(fusb302::sink_soft_reset(), true);
    service_ms(5);
    CHECK_EQ(usb_has("TX refused"), false);
    CHECK_EQ(sent_ctl(13), true);                     // the Soft_Reset is on the wire
    push_frame(0xE0, ctl_msg(3, 0), {});              // Accept, MessageID 0 after the reset
    service_ms(60);
    CHECK_EQ(sw0_rd() != 0, true);
    g_txfifo.clear();
    send_caps_5v_9v(1);                               // the source re-announces: the acked-caps path requests PDO 1
    service_ms(10);
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 2), {});
    push_frame(0xE0, ctl_msg(6, 3), {});
    service_ms(30);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(fusb302::sink_status().pos), 1);
    settle_ms(1000);                                  // past the 300 ms Rd gate linger
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(usb_has("Rd off"), false);
    CHECK_EQ(usb_has("TX refused"), false);
    stress_end();
}

// The source Accepts but never re-announces: 400 ms after the Soft_Reset the sink asks with Get_Source_Cap, which must go out
// too, Rd still on; the caps that answer it get the PDO 1 Request.
void test_stress_soft_reset_to_a_silent_source_asks_for_the_caps_with_rd_kept() {
    stress_held_contract();
    g_log.clear();
    CHECK_EQ(fusb302::sink_soft_reset(), true);
    service_ms(5);
    CHECK_EQ(sent_ctl(13), true);
    push_frame(0xE0, ctl_msg(3, 0), {});
    for (int i = 0; i < 600 && !sent_ctl(7); i++) { g_ms += 1; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(sent_ctl(7), true);                      // Get_Source_Cap
    CHECK_EQ(usb_has("TX refused"), false);
    CHECK_EQ(sw0_rd() != 0, true);
    g_txfifo.clear();
    send_caps_5v_9v(1);
    service_ms(10);
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, ctl_msg(3, 2), {});
    push_frame(0xE0, ctl_msg(6, 3), {});
    service_ms(30);
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    settle_ms(1000);
    CHECK_EQ(sw0_rd() != 0, true);
    CHECK_EQ(usb_has("Rd off"), false);
    stress_end();
}


// ---- One pass (docs/protocols/PD_SINK_REPLIES.md): a request that service() reads is answered by that same service() call. A reply's latency
// is therefore the main loop's own (until service() reads the frame) plus one pass; nothing waits for a later tick. Discover Modes
// for an SVID the K2 does not list (0x05AC: 23 of 25 went unanswered on hardware, 2026-11-15) leaves as a NAK in that pass, and a
// PD 3 request the K2 does not support (Get_Status) as Not_Supported.
bool fifo_has(const char* bytes) {
    for (const std::string& s : g_log)
        if (s.rfind("FIFO 12 12 12 13 ", 0) == 0 && s.find(bytes) != std::string::npos) return true;
    return false;
}
void test_a_request_is_answered_in_the_service_pass_that_reads_it() {
    stress_held_contract();
    g_log.clear();
    g_txfifo.clear();
    push_frame(0xE0, hdr(0x0F, 1, true, 4), {0x05ACA003u});   // Discover Modes REQ, SVID 0x05AC
    fusb302::service();                                       // one pass, no time passes
    std::vector<unsigned> h = tx_headers();
    CHECK_EQ(h.size(), 1u);
    CHECK_EQ(h.empty() ? 0u : h[0] & 0x1F, 15u);              // Vendor_Defined, one object
    CHECK_EQ(h.empty() ? 0u : (h[0] >> 12) & 7, 1u);
    CHECK_EQ(fifo_has("83 A0 AC 05") || fifo_has("83 a0 ac 05"), true);   // the NAK: 0x05ACA083, little endian
    g_log.clear();
    push_frame(0xE0, hdr(18, 0, true, 5), {});                // Get_Status
    fusb302::service();
    CHECK_EQ(sent_ctl(16), true);                             // Not_Supported, same pass
    CHECK_EQ(usb_has("TX refused"), false);
    stress_end();
}

// ---- Lab listen attach (k2/pd/pd_listen.hpp): the OnePlus 120 W brick queries its own cable with SOP' Discover Identity and the vendor
// command 31 challenge; a normal sink never hears the cable (Auto-CRC on, SOP' off), so the window presents Rd with Auto-CRC off and the
// passive CONTROL1 and transmits nothing at all. The proof is on the wire: no TX FIFO load, no TX_START, Auto-CRC off in SWITCHES1.
namespace {
unsigned g_listen_rx = 0;
std::vector<std::pair<unsigned, unsigned>> g_listen_seen;   // (header, first object) of every frame the PD trace was given
void listen_sink(std::uint8_t kind, std::uint16_t a, std::uint32_t b) {
    if (kind != pdtrace::kEvRx) return;
    g_listen_rx++;
    g_listen_seen.push_back({a, b});
}
void listen_world() {
    fusb302::set_inline(false);
    reset_world();
    fusb302::init();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 40; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    g_listen_rx = 0;
    g_listen_seen.clear();
    pdtrace::set_event_sink(listen_sink);
}
void listen_attach_on_cc1() {
    g_reg[0x40] = 0x20;   // the charger's Rp on CC1 over our Rd
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    CHECK_EQ(usb_has("Active CC detected"), true);
}
bool tx_started_since(std::size_t from) { return find_from("W 06=01", from) != -1; }
void listen_end_clean() {
    pdtrace::set_event_sink(nullptr);
    fusb302::listen_stop();
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    fusb302::unit_detach();
}
}  // namespace

void test_listen_attach_hears_every_frame_and_transmits_nothing() {
    listen_world();
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortBottom, {}, false)), int(pd::ListenRefusal::None));   // no detach: Rd at once
    CHECK_EQ(fusb302::listen_active(), true);
    CHECK_EQ(auto_crc(), false);                                  // Auto-CRC off in SWITCHES1
    CHECK_EQ(int(g_reg[0x07] & 0x67), 0x67);                      // CONTROL1: SOP' and SOP'' enabled, FIFO flush, debug SOPs; plain SOP has no enable bit and is always received (the first frame below is a plain-SOP Source_Capabilities)
    CHECK_EQ(sw0_rd() == 1 || sw0_rd() == 2, true);               // Rd presented (on one line until the scan names the charger's)
    CHECK_EQ(usb_has("[LISTEN] Start"), true);
    listen_attach_on_cc1();
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(int(g_reg[0x07] & 3), 3);
    g_txfifo.clear();
    const std::size_t from = g_log.size();
    // What the brick does on each cycle: caps nobody acknowledges, the cable query, the vendor challenge (header 0x22D9A11F + 6 VDOs),
    // the cable's answer (SOP' from the cable, no source bit), a SOP'' frame.
    send_caps_5v3a();
    service_ms(10);
    push_frame(0xC0, hdr(0x0F, 1, true), {0xFF008001u});                                   // SOP' Discover Identity request
    service_ms(10);
    push_frame(0xC0, hdr(0x0F, 7, true, 1), {0x22D9A11Fu, 0x0E4AD139u, 0x2F2DF86Fu, 0x50111FA6u, 0x70F446DCu, 0, 0});
    service_ms(10);
    push_frame(0xC0, hdr(0x0F, 3, false, 1), {0xFF008041u, 0x18D1A011u, 0});               // the cable's answer
    service_ms(10);
    push_frame(0xA0, hdr(0x0F, 1, true, 2), {0xFF008001u});                                // SOP''
    service_ms(10);
    CHECK_EQ(int(fusb302::listen_status().frames()), 5);
    CHECK_EQ(g_listen_rx, 5u);                                                             // every frame reached the PD trace
    CHECK_EQ(g_listen_seen.size(), 5u);
    if (g_listen_seen.size() == 5) {
        CHECK_EQ(int(g_listen_seen[0].second), 0x0801912C);                                // the caps, first object
        CHECK_EQ(int(g_listen_seen[2].second), 0x22D9A11F);                                // the challenge, whole header word
        CHECK_EQ(int((g_listen_seen[2].first >> 12) & 7), 7);                              // seven objects
        CHECK_EQ(int(g_listen_seen[3].second), int(0xFF008041u));                          // the cable's answer
    }
    // A Hard Reset from the brick (its answer to the missing GoodCRC) is traced and still answered with nothing.
    g_ia_script = {0x01};
    service_ms(5);
    send_caps_5v3a();
    service_ms(20);
    for (int i = 0; i < 20; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::listen_active(), true);
    // The wire: no TX FIFO load, no TX_START, Auto-CRC never turned on, nothing in the FIFO model.
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(tx_started_since(from), false);
    CHECK_EQ(g_txfifo.empty(), true);
    CHECK_EQ(find_from("W 03=24", from) == -1 && find_from("W 03=26", from) == -1, true);   // no SWITCHES1 write with the Auto-CRC bit
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(int(g_reg[0x07] & 3), 3);
    listen_end_clean();
}

void test_listen_attach_ends_by_timeout_stop_or_another_owner_and_leaves_rd_off() {
    listen_world();
    // the window runs out: Rd off, the passive idle scan owns the chip, nothing was sent, and a new window may start
    CHECK_EQ(int(fusb302::listen_start(2, pd::kListenPortTop, {}, false)), int(pd::ListenRefusal::None));
    listen_attach_on_cc1();
    const std::size_t from = g_log.size();
    push_frame(0xC0, hdr(0x0F, 1, true), {0xFF008001u});
    for (int i = 0; i < 80 && fusb302::listen_active(); i++) { g_ms += 50; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::listen_active(), false);
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Done));
    CHECK_EQ(int(fusb302::listen_status().frames()), 1);
    CHECK_EQ(usb_has("[LISTEN] End: done"), true);
    g_reg[0x40] = 0x00;
    for (int i = 0; i < 60; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(sw0_rd()), 0);                                  // Rd off, passive idle
    CHECK_EQ(fusb302::legacy_only_active(), false);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(tx_started_since(from), false);
    // the operator stops it early
    CHECK_EQ(int(fusb302::listen_start(30, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    CHECK_EQ(int(fusb302::listen_start(30, pd::kListenPortAuto, {})), int(pd::ListenRefusal::Running));
    fusb302::listen_stop();
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Stopped));
    CHECK_EQ(int(sw0_rd()), 0);
    CHECK_EQ(usb_has("[LISTEN] End: stopped"), true);
    // another owner takes the unit's Rd: the window is over and nothing of ours touches the wire after it
    const char* names[] = {"unit_detach", "unit_attach", "unit_hold", "rd_for_run", "rd_for_run_pause"};
    for (int k = 0; k < 5; k++) {
        CHECK_EQ(int(fusb302::listen_start(30, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
        switch (k) {
            case 0: fusb302::unit_detach(); break;
            case 1: fusb302::unit_attach(false); break;
            case 2: fusb302::unit_hold(true); break;
            case 3: fusb302::rd_for_run(true); break;
            default: fusb302::rd_for_run_pause(); break;
        }
        if (fusb302::listen_active() || fusb302::listen_status().end() != pd::ListenEnd::Lost) std::fprintf(stderr, "listen not lost by %s\n", names[k]);
        CHECK_EQ(fusb302::listen_active(), false);
        CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Lost));
        CHECK_EQ(usb_has("[LISTEN] End: lost the port"), true);
        fusb302::rd_for_run(false);
        fusb302::unit_detach();
    }
    // the spoof arrives mid-window (its Auto-CRC would answer the cable): the window ends and Rd goes off
    CHECK_EQ(int(fusb302::listen_start(30, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    spoof_hook_on();
    for (int i = 0; i < 5; i++) { g_ms += 20; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(fusb302::listen_active(), false);
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Lost));
    CHECK_EQ(int(sw0_rd()), 0);
    fusb302::set_sop_prime_hook(nullptr);
    listen_end_clean();
}

void test_listen_attach_refusals_touch_nothing() {
    listen_world();
    auto refused = [](pd::ListenFacts f, pd::ListenRefusal want) {
        const std::size_t from = g_log.size();
        CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, f)), int(want));
        CHECK_EQ(fusb302::listen_active(), false);
        CHECK_EQ(g_log.size(), from);                              // not one register write, GPIO change or FIFO load
        CHECK_EQ(usb_has("[LISTEN] Refused"), true);
    };
    refused({.ports_busy = true}, pd::ListenRefusal::Busy);        // a charger test / PD Stress / twin run (the caller's facts)
    refused({.inline_mode = true}, pd::ListenRefusal::Inline);
    refused({.rd_pinned = true}, pd::ListenRefusal::Pinned);
    refused({.spoof_armed = true}, pd::ListenRefusal::Spoof);
    CHECK_EQ(int(fusb302::listen_start(31, pd::kListenPortAuto, {})), int(pd::ListenRefusal::BadArg));
    CHECK_EQ(int(fusb302::listen_start(5, 3, {})), int(pd::ListenRefusal::BadArg));
    // the driver's own facts
    fusb302::set_inline(true);
    refused({}, pd::ListenRefusal::Inline);
    fusb302::set_inline(false);
    spoof_hook_on();
    refused({}, pd::ListenRefusal::Spoof);
    fusb302::set_sop_prime_hook(nullptr);
    CHECK_EQ(fusb302::ra_set(true), true);
    refused({}, pd::ListenRefusal::Spoof);
    CHECK_EQ(fusb302::ra_set(false), true);
    CHECK_EQ(fusb302::rd_for_run(true), true);                     // a charger-test START owns Rd
    refused({}, pd::ListenRefusal::Busy);
    fusb302::rd_for_run(false);
    fusb302::unit_attach(true);                                    // a charger-test unit is running
    refused({}, pd::ListenRefusal::Busy);
    fusb302::unit_detach();
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));   // after all that it still works
    listen_end_clean();
}

// The listen starts with a forced detach: Rd off (both CC lines open) until VBUS is below vSafe0V or 1.5 s have passed, then Rd on with
// Auto-CRC off and the passive CONTROL1. A source in a contract that sees Rd only blink keeps its contract and sends nothing.
namespace {
// One 10 ms main-loop tick with the monitor's VBUS reading fed the way the UI does it.
void listen_tick_ms(std::int32_t vbus_mv) {
    g_ms += 10;
    fusb302::sink_vbus(vbus_mv);
    fusb302::poll();
    fusb302::service();
}
}  // namespace

void test_listen_attach_forces_a_detach_before_rd_comes_on() {
    listen_world();
    fusb302::sink_vbus(5270);
    const std::size_t from = g_log.size();
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortTop, {})), int(pd::ListenRefusal::None));
    CHECK_EQ(fusb302::listen_active(), true);
    CHECK_EQ(fusb302::listen_status().dropping(), true);
    CHECK_EQ(int(sw0_rd()), 0);                                   // Rd is OFF: no pull-down on either line
    CHECK_EQ(usb_has("[LISTEN] Start"), true);
    CHECK_EQ(usb_has("Rd off"), true);
    CHECK_EQ(usb_has("VBUS 5270 mV"), true);                      // the level at Rd off
    // 600 ms with the source's VBUS still up: Rd never comes on, the scan does not turn it on either
    for (int i = 0; i < 60; i++) {
        listen_tick_ms(5270);
        if (sw0_rd() != 0) std::fprintf(stderr, "Rd on while VBUS is up (tick %d)\n", i);
        CHECK_EQ(int(sw0_rd()), 0);
    }
    CHECK_EQ(fusb302::listen_status().dropping(), true);
    CHECK_EQ(int(fusb302::listen_status().left_s(g_ms)), 10);     // the window has not opened
    // VBUS falls below vSafe0V: Rd comes on in that tick, with Auto-CRC off and the passive CONTROL1
    listen_tick_ms(1200);
    CHECK_EQ(fusb302::listen_status().dropping(), true);          // 1.2 V is not yet safe
    listen_tick_ms(310);
    CHECK_EQ(fusb302::listen_status().dropping(), false);
    CHECK_EQ(fusb302::listen_active(), true);
    CHECK_EQ(int(fusb302::listen_status().drop()), int(pd::ListenDrop::VSafe0));
    CHECK_EQ(sw0_rd() == 1 || sw0_rd() == 2, true);
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(int(g_reg[0x07] & 0x67), 0x67);                      // ENSOP1 ENSOP2 RX_FLUSH ENSOP1DB ENSOP2DB; plain SOP needs no enable bit
    CHECK_EQ(usb_has("vSafe0V reached"), true);
    CHECK_EQ(usb_has("Rd on, VBUS 310 mV"), true);                // the level at Rd on, with the wait that led to it
    // the window now hears frames, plain SOP first, and still transmits nothing
    listen_attach_on_cc1();
    g_txfifo.clear();
    const std::size_t heard = g_log.size();
    send_caps_5v3a();                                             // plain SOP
    service_ms(10);
    push_frame(0xC0, hdr(0x0F, 1, true), {0xFF008001u});          // SOP'
    service_ms(10);
    CHECK_EQ(int(fusb302::listen_status().frames()), 2);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(tx_started_since(from), false);
    CHECK_EQ(tx_started_since(heard), false);
    CHECK_EQ(g_txfifo.empty(), true);
    CHECK_EQ(auto_crc(), false);
    listen_end_clean();
    CHECK_EQ(usb_has("VBUS"), true);
}

void test_listen_attach_detach_times_out_and_no_detach_skips_it() {
    listen_world();
    fusb302::sink_vbus(5270);
    const std::size_t from = g_log.size();
    CHECK_EQ(int(fusb302::listen_start(5, pd::kListenPortBottom, {})), int(pd::ListenRefusal::None));
    int ticks = 0;
    while (fusb302::listen_status().dropping() && ticks < 400) {
        CHECK_EQ(int(sw0_rd()), 0);
        listen_tick_ms(5270);                                      // VBUS never falls (the source ignores the missing Rd)
        ticks++;
    }
    CHECK_EQ(ticks >= 149 && ticks <= 151, true);                  // 1.5 s at 10 ms a tick
    CHECK_EQ(int(fusb302::listen_status().drop()), int(pd::ListenDrop::Timeout));
    CHECK_EQ(sw0_rd() == 1 || sw0_rd() == 2, true);                // Rd on after the time out, as the brief says
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(usb_has("timeout"), true);
    CHECK_EQ(usb_has("Rd on, VBUS 5270 mV"), true);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(tx_started_since(from), false);
    // the 5 s window counts from the Rd-on moment
    int open_ticks = 0;
    while (fusb302::listen_active() && open_ticks < 700) { listen_tick_ms(5270); open_ticks++; }
    CHECK_EQ(open_ticks >= 480 && open_ticks <= 501, true);        // the stub clock also moves on every millis() call, so a little early
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Done));
    CHECK_EQ(usb_has("[LISTEN] End: done"), true);
    CHECK_EQ(int(sw0_rd()), 0);
    // an unknown VBUS (monitor offline) takes the time out too
    CHECK_EQ(int(fusb302::listen_start(5, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    for (int i = 0; i < 160 && fusb302::listen_status().dropping(); i++) { g_ms += 10; fusb302::poll(); fusb302::service(); }
    CHECK_EQ(int(fusb302::listen_status().drop()), int(pd::ListenDrop::Timeout));
    fusb302::listen_stop();
    // no_detach: Rd is on at once and the detach wait is skipped
    fusb302::sink_vbus(5270);
    const std::size_t from2 = g_log.size();
    CHECK_EQ(int(fusb302::listen_start(5, pd::kListenPortAuto, {}, false)), int(pd::ListenRefusal::None));
    CHECK_EQ(fusb302::listen_status().dropping(), false);
    CHECK_EQ(int(fusb302::listen_status().drop()), int(pd::ListenDrop::Skipped));
    CHECK_EQ(sw0_rd() == 1 || sw0_rd() == 2, true);
    CHECK_EQ(auto_crc(), false);
    CHECK_EQ(usb_has("no detach"), true);
    CHECK_EQ(fifo_loads(from2), 0);
    CHECK_EQ(tx_started_since(from2), false);
    listen_end_clean();
}

void test_listen_attach_dropping_phase_ends_cleanly_and_sends_nothing() {
    listen_world();
    fusb302::sink_vbus(5270);
    const std::size_t from = g_log.size();
    // stop while dropping: Rd was never on and stays off
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    for (int i = 0; i < 20; i++) listen_tick_ms(5270);
    fusb302::listen_stop();
    CHECK_EQ(fusb302::listen_active(), false);
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Stopped));
    CHECK_EQ(int(fusb302::listen_status().state()), 0);
    CHECK_EQ(int(sw0_rd()), 0);
    for (int i = 0; i < 200; i++) listen_tick_ms(100);             // VBUS falling afterwards must not bring the dead run's Rd back
    CHECK_EQ(int(sw0_rd()), 0);
    // another owner takes the port while dropping: the run is lost, and its Rd-on never fires later
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    for (int i = 0; i < 20; i++) listen_tick_ms(5270);
    fusb302::unit_detach();                                         // a charger-test unit takes over
    CHECK_EQ(fusb302::listen_active(), false);
    CHECK_EQ(int(fusb302::listen_status().end()), int(pd::ListenEnd::Lost));
    CHECK_EQ(usb_has("[LISTEN] End: lost the port"), true);
    CHECK_EQ(int(sw0_rd()), 0);
    for (int i = 0; i < 200; i++) listen_tick_ms(100);
    CHECK_EQ(int(sw0_rd()), 0);
    // a refused start while dropping (a second window) changes nothing
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, {})), int(pd::ListenRefusal::None));
    const std::size_t before = g_log.size();
    CHECK_EQ(int(fusb302::listen_start(10, pd::kListenPortAuto, {})), int(pd::ListenRefusal::Running));
    CHECK_EQ(g_log.size(), before);
    CHECK_EQ(fusb302::listen_status().dropping(), true);
    CHECK_EQ(fifo_loads(from), 0);
    CHECK_EQ(tx_started_since(from), false);
    listen_end_clean();
}

#if K2_OPPO_PROBE
// The lab OPPO probe's DR_Swap: once the source Accepts, SWITCHES1 carries the DFP data role (bit 4) so the chip's GoodCRCs match
// our headers; a Hard Reset from the source puts both ends back to UFP and ends the probe. Ends with a detach.
static bool dr_swap_on_the_wire() {
    for (std::size_t i = 0; i + 6 < g_txfifo.size(); i++)
        if (g_txfifo[i] == 0x12 && g_txfifo[i + 1] == 0x12 && g_txfifo[i + 2] == 0x12 && g_txfifo[i + 3] == 0x13 &&
            (g_txfifo[i + 5] & 0x1F) == pd::kCtlDrSwap && (g_txfifo[i + 6] & 0x70) == 0)
            return true;
    return false;
}

void test_oppo_dr_swap_mirrors_the_data_role_into_switches1() {
    reset_world();
    fusb302::init();
    g_auto_txsent = true;
    CHECK_EQ(fusb302::rd_for_run(true), true);
    g_reg[0x40] = 0x20;
    for (int i = 0; i < 100 && !usb_has("Active CC detected"); i++) { g_ms += 20; fusb302::poll(); }
    g_txfifo.clear();
    send_caps_5v3a();
    for (int i = 0; i < 10; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(request_on_the_wire(), true);
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6)), {});               // Accept
    push_frame(0xE0, std::uint16_t(0x0106 | (2u << 6) | (1u << 9)), {});   // PS_RDY
    for (int i = 0; i < 30; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(fusb302::sink_status().state), int(pd::SinkState::Ready));
    CHECK_EQ(int(g_reg[0x03] & pd::phy::kSw1DataRole), 0);
    pd::oppo::Config c;
    c.steps = pd::oppo::kStepPower;
    CHECK_EQ(int(fusb302::oppo_start(c, {})), int(pd::oppo::Refusal::None));
    g_txfifo.clear();
    for (int i = 0; i < 300 && !dr_swap_on_the_wire(); i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(dr_swap_on_the_wire(), true);
    CHECK_EQ(int(g_reg[0x03] & pd::phy::kSw1DataRole), 0);              // asked as UFP
    push_frame(0xE0, std::uint16_t(0x0103 | (2u << 6) | (2u << 9)), {});   // Accept: we are DFP
    for (int i = 0; i < 3; i++) { g_ms += 1; fusb302::service(); }
    CHECK_EQ(int(g_reg[0x03] & pd::phy::kSw1DataRole), int(pd::phy::kSw1DataRole));
    g_reg[0x3E] = 0x01;                                                     // I_HARDRST from the source
    g_ms += 1; fusb302::service();
    g_reg[0x3E] = 0x00;
    CHECK_EQ(int(g_reg[0x03] & pd::phy::kSw1DataRole), 0);
    CHECK_EQ(fusb302::oppo_running(), false);
    CHECK_EQ(int(fusb302::oppo_result().end), int(pd::oppo::End::HardReset));
    CHECK_EQ(fusb302::oppo_result().dfp, false);
    g_auto_txsent = false;
    end_start_test();
}
#endif
