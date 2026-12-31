// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// FUSB302 driver, see k2/drivers/fusb302.hpp. Register values follow the ON Semiconductor datasheet;
// the e-marker read is SOP' Discover Identity with VCONN.
//
// Boot is passive: Auto-CRC off, no Rd
// change, SOP/SOP'/SOP'' receive on (pd_phy.hpp). Auto-CRC and transmit are switched on only
// while an active operation runs (AutoCrcGate), then the chip goes back to passive. The frames
// this driver can put on CC, all on explicit request from the UI or the remote and never while
// inline without a confirm:
//  - the e-marker SOP' Discover Identity (scan_orientation(), with VCONN applied);
//  - what the pure sink engine (k2/pd/pd_sink.hpp) asks for: Request / EPR_Request, EPR_Mode, chunk
//    requests, keep-alives, Get_Source_Cap, hard reset;
//  - what the pure Identify sequencer (k2/pd/pd_identify.hpp) asks for: Discover Identity / SVIDs /
//    Modes, Get_Sink_Cap, Get_Status, Get_Revision.
// This file only owns the wire: token stream, MessageID, TXSENT / RETRYFAIL, hard reset ordered set.
// Inline (set_inline(true), decided by pd::Link from the measured current and the sink's Request)
// only gates the active tools: they refuse, or need a confirm. It does not touch the chip: the
// passive profile never ACKs anyway.
// The auto fast-charge detector is owned by the fast-charge work (docs/protocols/FASTCHARGE_PROTOCOLS.md), not by this driver.
#include "k2/core/hot.h"
#include "k2/core/log.hpp"
#include "k2/drivers/fusb302.hpp"
#include "fusb302_internal.hpp"

#include <algorithm>
#include <array>
#include <new>
#include <span>

#include "k2/drivers/i2c.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_crc.hpp"
#include "k2/pd/caps_log_gate.hpp"
#include "k2/pd/emk_ra.hpp"
#include "k2/pd/emk_variant.hpp"
#include "k2/pd/pd_ccscan.hpp"
#include "k2/pd/pd_scanpace.hpp"
#include "k2/pd/pd_engine.hpp"
#include "k2/pd/pd_identify.hpp"
#include "k2/pd/pd_interrogate.hpp"
#include "k2/pd/link_guard.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_probe.hpp"
#include "k2/pd/pd_reread.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/pd_phy.hpp"
#include "k2/pd/pd_rdseek.hpp"
#include "k2/pd/pd_rescan.hpp"
#include "k2/pd/pd_rxstamp.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/pd_survey.hpp"
#include "k2/pd/pd_vconn.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/drivers/pin_mark.hpp"
#include "k2/drivers/pins.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::fusb302 {

using i2c::Bus;
using systick::delay_ms;
namespace phy = pd::phy;
using namespace pd::phy;

using namespace detail;

namespace detail {
constinit State g_st;
}  // namespace detail

using detail::apply_cc_choice;
using detail::cc_window_recheck;
using detail::rebase_far_sink;

namespace {

constexpr std::uint32_t kIdleQuietMs = 50;

}  // namespace

namespace detail {

std::uint8_t cc_mask() { return g_st.cc_mask_x ^ 3u; }
void set_cc_mask(std::uint8_t m) { g_st.cc_mask_x = m ^ 3u; }
void set_boot_pin(std::uint8_t pin) {
    g_st.boot_pin_rd = pin;
    pinmark::write(bootmode::pin_mark(pin));
}
[[gnu::noinline]] pd::RdSeek& init_rdseek() {
    new (g_st.rdseek_raw) pd::RdSeek();
    g_st.rdseek_inited = true;
    return *std::launder(reinterpret_cast<pd::RdSeek*>(g_st.rdseek_raw));
}
[[gnu::noinline]] pd::Sink& init_sink() {
    new (g_st.sink_raw) pd::Sink();
    g_st.sink_inited = true;
    return *std::launder(reinterpret_cast<pd::Sink*>(g_st.sink_raw));
}
[[gnu::noinline]] pd::Reread& init_reread() {
    new (g_st.reread_raw) pd::Reread();
    g_st.reread_inited = true;
    return *std::launder(reinterpret_cast<pd::Reread*>(g_st.reread_raw));
}
pd::RdSeek& rdseek() {
    if (!g_st.rdseek_inited) [[unlikely]] return init_rdseek();
    return *std::launder(reinterpret_cast<pd::RdSeek*>(g_st.rdseek_raw));
}
pd::Sink& sink() {
    if (!g_st.sink_inited) [[unlikely]] return init_sink();
    return *std::launder(reinterpret_cast<pd::Sink*>(g_st.sink_raw));
}
#if K2_OPPO_PROBE
// The K2's data role on SOP: DFP while the host report runs, or after a DR_Swap the sink started (lab OPPO probe; the sink
// drops it on any hard reset, soft reset or detach). SWITCHES1 carries it, so the chip's GoodCRCs match our own headers.
bool dfp_now() { return g_st.lh_dfp || (g_st.sink_inited && sink().dfp()); }
bool oppo_active() { return sink().oppo_running(); }
#else
// Without the OPPO lab probe the data role is the host report's alone (g_st.lh_dfp), and no probe ever runs.
constexpr bool oppo_active() { return false; }
#endif
pd::Identify& ident() {
    if (!g_st.ident_inited) {
        new (g_st.ident_raw) pd::Identify();
        g_st.ident_inited = true;
    }
    return *std::launder(reinterpret_cast<pd::Identify*>(g_st.ident_raw));
}
pd::Probe& probe() {
    if (!g_st.probe_inited) {
        new (g_st.probe_raw) pd::Probe();
        g_st.probe_inited = true;
    }
    return *std::launder(reinterpret_cast<pd::Probe*>(g_st.probe_raw));
}
pd::Reread& reread() {
    if (!g_st.reread_inited) [[unlikely]] return init_reread();
    return *std::launder(reinterpret_cast<pd::Reread*>(g_st.reread_raw));
}
pd::Interrogate& iq() {
    if (!g_st.iq_inited) {
        new (g_st.iq_raw) pd::Interrogate();
        g_st.iq_step = pd::IqStep::SinkCap;
        g_st.iq_inited = true;
    }
    return *std::launder(reinterpret_cast<pd::Interrogate*>(g_st.iq_raw));
}
#if K2_PDLIMIT
// The PD limiter (lab build only) keeps its placement buffer outside State: a big buffer there would push the members after it past
// the 12-bit offset reach (fusb302_internal.hpp).
alignas(pd::Limiter) static std::uint8_t g_lim_raw[sizeof(pd::Limiter)];
pd::Limiter& lim() {
    if (!g_st.lim_inited) {
        new (g_lim_raw) pd::Limiter();
        g_st.lim_inited = true;
    }
    return *std::launder(reinterpret_cast<pd::Limiter*>(g_lim_raw));
}
#endif
bool ident_running() { return g_st.ident_inited && ident().running(); }
bool probe_running() { return g_st.probe_inited && probe().running(); }
bool reread_running() { return g_st.reread_inited && reread().running(); }
bool iq_running() { return g_st.iq_inited && iq().running(); }

void boot_note(std::uint8_t kind, std::uint8_t val) {
    const std::uint32_t t = systick::millis();
    if (t >= kBootNoteSpanMs) return;
    if (g_st.boot_note_n > 0 && g_st.boot_notes[g_st.boot_note_n - 1].kind == kind && g_st.boot_notes[g_st.boot_note_n - 1].val == val) return;
    if (g_st.boot_note_n < kBootNotes) g_st.boot_notes[g_st.boot_note_n++] = {std::uint16_t(t), kind, val};
    else g_st.boot_note_lost++;
}

bool wr(Reg r, std::uint8_t v) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));   // anyone but the retry's own pass ends it (restore) first
    const bool ok = i2c::write_reg(Bus::Fusb, kAddr, r, v);
    pdtrace::reg_write(r, v, ok);
    if (r == kSwitches0 || r == kMeasure || r == kReset) g_st.scan_step = 0;   // the unattached scan sets it again after its own
    if (r == kSwitches0) {
        if (ok && ((v ^ g_st.sw0) & (kPdwn1 | kPdwn2)) != 0) rdseek().rd_changed(systick::millis());
        if (ok) g_st.sw0 = v;
        boot_note(0, v);
    }
    return ok;
}
bool rd(Reg r, std::uint8_t& v) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));
    return i2c::read_reg(Bus::Fusb, kAddr, r, v);
}
// The three error-carrying registers, read only through these (INTERRUPT and INTERRUPTA clear on read: the first reader owns a
// bit). Each feeds the error counters; with the chip's VCONN switch closed, an OCP / overtemperature cuts VCONN at once.
bool vconn_switch_on() { return (g_st.sw0 & (kVconnCc1 | kVconnCc2)) != 0; }
bool rd_int(std::uint8_t& v) {
    if (!rd(kInterrupt, v)) return false;
    g_st.err.interrupt(v);
    return true;
}
bool rd_ia(std::uint8_t& v) {
    if (!rd(kInterruptA, v)) return false;
    g_st.err.interrupta(v);
    if ((v & pd::fusberr::kIntaOcpTemp) && vconn_switch_on()) {
        std::uint8_t s1 = 0;
        rd(kStatus1, s1);   // which of the two (plain rd: no second trip from this read)
        vconn_trip(pd::fusberr::vconn_fault(true, true, s1));
    }
    return true;
}
bool rd_st1(std::uint8_t& v) {
    if (!rd(kStatus1, v)) return false;
    g_st.err.status1(v);
    if ((v & (pd::fusberr::kSt1Ocp | pd::fusberr::kSt1OvrTemp)) && vconn_switch_on()) vconn_trip(pd::fusberr::vconn_fault(true, false, v));
    return true;
}
bool fifo_read(std::span<std::uint8_t> out) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));
    return i2c::read(Bus::Fusb, kAddr, kFifos, out);
}

// RX_EMPTY clears as the first byte of a frame arrives, so a poll that lands inside a 1.3 ms Source_Capabilities reads a frame cut
// short: PDOs no source offers (a 0 V APDO, 40.9 V in the SPR list), and the rest of it left behind as a second, misaligned frame
// (UGREEN Nexode Air, 2026-11-28). The chip's CRC_CHK (STATUS0) says the frame is whole and good, and its INT_N edge fires on it, so
// a frame that is not yet is left in the FIFO until it is (kRxWaitMs at most: a bad CRC never sets it). Every frame read is then
// checked against its own CRC and dropped, with the FIFO, when it fails. A frame the chip accepted (GoodCRC sent) and we drop is not
// retransmitted: the engines recover by their own timeouts. A frame bad on the wire got no GoodCRC and is retransmitted.
Rx rx_take(std::array<std::uint8_t, 3>& pre, std::array<std::uint8_t, 36>& body) {
    std::uint8_t st1;
    const std::uint32_t seq0 = g_st.rxstamp.seq();   // before the look: an edge racing it stays this frame's
    if (!rd_st1(st1)) return Rx::Fail;
    if (st1 & kRxEmpty) { g_st.rx_wait_on = g_st.rx_pre_ack = g_st.reset_out = false; g_st.rxstamp.drained(seq0); return Rx::Empty; }   // its edges left no frame
    std::uint8_t st0 = kCrcChk;   // unreadable: read as before
    rd(kStatus0, st0);
    // The flag may still be the frame's before it, right as the first byte of this one lands: only a second look is this frame's.
    // Read then, the FIFO hands out what earlier frames left in it, and the frame is lost with the flush (soak 2026-12-24: an Accept).
    if (st0 & kCrcChk) rd(kStatus0, st0);
    const std::uint32_t now = systick::millis();
    if (!(st0 & kCrcChk) && (!g_st.rx_wait_on || now - g_st.rx_wait_ms < kRxWaitMs)) {
        if (!g_st.rx_wait_on) { g_st.rx_wait_on = true; g_st.rx_wait_ms = now; }
        g_st.rx_pre_ack = false;   // the backlog is read; the frame still arriving ends after Auto-CRC came on
        return Rx::Wait;
    }
    const bool aged = g_st.rx_wait_on && !(st0 & kCrcChk);
    g_st.rx_wait_on = false;
    if (!fifo_read(pre)) { flush_rx(); return Rx::Fail; }   // a half-read frame leaves the FIFO misaligned
    const unsigned tok = pre[0] & 0xE0;
    if (tok != 0xE0 && tok != 0xC0 && tok != 0xA0) {   // not SOP, SOP' or SOP''
        pdtrace::rx_bad(pre[0], pre[1], pre[2]);
        flush_rx();
        return Rx::Bad;
    }
    const std::uint16_t header = std::uint16_t(pre[1] | (pre[2] << 8));
    const unsigned n = ((header >> 12) & 7) * 4 + 4;
    if (!fifo_read({body.data(), n})) { flush_rx(); return Rx::Fail; }
    if (!pd::frame_crc_ok(header, {body.data(), n})) {
        pdtrace::rx_bad(pre[0], pre[1], pre[2]);
        flush_rx();
        if (g_st.rx_crc_bad < 65535) g_st.rx_crc_bad++;
        if ((g_st.rx_crc_bad & (g_st.rx_crc_bad - 1)) == 0)   // the 1st, 2nd, 4th, 8th ...: a noisy line must not flood the log
            K2LOG("[PD] rx CRC bad, frame dropped: header 0x%04X, %u objects (%u so far%s)\n", header, (header >> 12) & 7u, unsigned(g_st.rx_crc_bad),
                  aged ? K2_P(", CRC_CHK never set") : "");
        return Rx::Bad;
    }
    if (aged) {   // whole and good, yet CRC_CHK stayed clear: the gate would then cost every frame kRxWaitMs
        if (g_st.rx_aged < 65535) g_st.rx_aged++;
        if ((g_st.rx_aged & (g_st.rx_aged - 1)) == 0) K2LOG("[PD] rx frame good but CRC_CHK clear after %u ms (%u so far)\n", unsigned(kRxWaitMs), unsigned(g_st.rx_aged));
    }
    return Rx::Ok;
}
std::uint8_t tx_sop_token(std::span<const std::uint8_t> stream) {
    if (stream.size() >= 4 && stream[2] == 0x1B && stream[3] == 0x1B) return 0xC0;
    return 0xE0;
}
bool fifo_write_tx(std::uint16_t header, std::span<const std::uint8_t> objs, std::span<const std::uint8_t> stream) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));
    pdtrace::tx(header, objs, tx_sop_token(stream));
    return i2c::write(Bus::Fusb, kAddr, kFifos, stream);
}
void flush_fifos() { wr(kControl0, kTxFlush); flush_rx(); }
void clear_irqs() {
    std::uint8_t i = 0, a = 0, b = 0;
    rd_int(i); rd_ia(a); rd(kInterruptB, b);
    if (a & kIntHardRst) g_st.hr_latched = true;
    if (b & kIntGcrcSent) g_st.gcrc_sent = true;
    pdtrace::irq(a, b, i);
}
// PC13 is the Ra (and VCONN's supply): it stays low for as long as a detach gap holds the CC path open (g_st.cc_open).
void pc13_write(bool high) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));
    pins::cc_vconn_gnd.write(high && !g_st.cc_open);
}
// The one writer of the CC path. A detach gap (cc_open_begin) overrides it: PC13, PC14 and PC15 low whatever the caller asks, until
// cc_open_close() gives the path back.
void cc_switches(bool vconn, std::uint8_t mask) {
    if (g_st.retry_lock == emk_retry::Lock::Owned) [[unlikely]] retry_preempt(__builtin_return_address(0));
    if (g_st.cc_open) mask = 0;
    pins::cc1_switch.write(mask & 1);
    pins::cc2_switch.write(mask & 2);
    const bool pc13 = (emkra::pc13_high(vconn, g_st.ra) || g_st.ra_early) && !g_st.cc_open;
    pins::cc_vconn_gnd.write(pc13);
    boot_note(1, std::uint8_t((mask & 3) | (pc13 ? 4 : 0)));
}
pd::Sop sop_from_token(std::uint8_t token) {
    switch (token & 0xE0) {
        case 0xC0: return pd::Sop::SopP;
        case 0xA0: return pd::Sop::SopPP;
        default: return pd::Sop::Sop;
    }
}

}  // namespace detail

namespace {

// ---- transmit (active PD) ----

// Send `m` as an SOP message: token stream SOP1 SOP1 SOP1 SOP2 (0x12 0x12 0x12 0x13; SOP1 SOP1 SOP3 SOP3 is SOP', the cable), PACKSYM|len, header, objects,
// JAM_CRC, EOP, TXOFF, then TX_START. True when INTERRUPTA reports TXSENT (the chip checked the
// partner's GoodCRC itself, with the CONTROL3 auto retries); false on RETRYFAIL or no answer.

// transmit()'s second acknowledgement. Some messages come back GoodCRC'd, the GoodCRC sits in the RX FIFO with the sent
// MessageID, and the FUSB302 raises neither TXSENT nor RETRYFAIL: Get_Source_Cap_Extended on every charger traced up to
// 2026-11-12 (Anker, NOVOO, UGREEN, CUKTECH, OnePlus, ASUS, TOPADRE), which the Diag row then called "K2 send failed".
// Reads the FIFO's first frame: true when it is the SOP GoodCRC of `sent_id`; anything else is held for service() and
// `peek` goes false, since nothing behind a held frame may be read before it.
bool rx_ack_peek(std::uint8_t sent_id, bool& peek) {
    HeldRx f;
    // Empty, still arriving (the peek stays armed for the next pass), or dropped: nothing to compare.
    if (rx_take(f.pre, f.body) != Rx::Ok) return false;
    peek = false;
    const std::uint16_t header = std::uint16_t(f.pre[1] | (f.pre[2] << 8));
    const unsigned num_do = (header >> 12) & 7;
    if ((f.pre[0] & 0xE0) == 0xE0 && num_do == 0 && !(header & 0x8000) && (header & 0x1F) == pd::kCtlGoodCrc &&
        ((header >> 9) & 7) == sent_id) {
        pdtrace::rx(f.pre[0], header, {f.body.data(), 4});
        return true;
    }
    f.valid = true;
    g_st.rx_held = f;
    return false;
}

// A SOP frame as FIFO tokens: SOP1 SOP1 SOP1 SOP2, PACKSYM | length, the header, the data, JAM_CRC, EOP, TXOFF.
using TxFrame = std::array<std::uint8_t, 4 + 1 + 2 + 28 + 3>;
unsigned tx_frame(std::uint16_t header, const pd::TxMsg& m, TxFrame& buf) {
    unsigned n = 0;
    for (std::uint8_t b : {0x12, 0x12, 0x12, 0x13}) buf[n++] = b;
    buf[n++] = std::uint8_t(0x80 | (2 + m.len));
    buf[n++] = std::uint8_t(header);
    buf[n++] = std::uint8_t(header >> 8);
    for (unsigned i = 0; i < m.len && i < m.data.size(); i++) buf[n++] = m.data[i];
    buf[n++] = 0xFF;  // JAM_CRC
    buf[n++] = 0x14;  // EOP
    buf[n++] = 0xFE;  // TXOFF
    return n;
}

// An inline question (pd::Interrogate, TxMsg::inline_tx): the header already carries the MessageID and the roles the device
// expects from its source, so g_st.msg_id is neither used nor moved. Auto-CRC stays off (the charger GoodCRCs the device's
// answers), and the device's and the charger's PHYs both GoodCRC this frame at once, so the chip sends it exactly once (no
// auto retry: a retry would land on the device's answer). Nothing is peeked: the GoodCRCs and the answer reach handle_frame()
// through the normal receive path. The result only says that the frame left (TXSENT); the run never relies on it.
bool transmit_inline(const pd::TxMsg& m) {
    TxFrame buf;
    const unsigned n = tx_frame(m.header, m, buf);
    clear_irqs();
    wr(kControl3, 0);   // N_RETRIES 0, AUTO_RETRY off
    fifo_write_tx(m.header, {m.data.data(), m.len < m.data.size() ? m.len : m.data.size()}, {buf.data(), n});
    wr(kControl0, kTxStart);
    g_st.tx_start_us = systick::micros();
    bool ok = false;
    pdtrace::TxResult res = pdtrace::TxResult::Inline;
    std::uint8_t last_ia = 0;
    // A 30-byte frame takes ~1.2 ms on the wire; the answer comes tens of ms later. The wait is timed on the microsecond
    // clock: before 2026-12-07 delay_ms(1) lasted ~2.7 ms (a nop loop), so four of them blocked the main loop for ~11.8 ms
    // while the log said 4 ms (laptop recording 2026-11-13). Polls are 250 us apart.
    constexpr std::uint32_t kWaitUs = 4000;
    while (std::uint32_t(systick::micros() - g_st.tx_start_us) < kWaitUs) {
        systick::delay_us(250);
        std::uint8_t ia = 0;
        if (!rd_ia(ia)) continue;
        last_ia |= ia;
        if (ia & kIntHardRst) { g_st.hr_latched = true; res = pdtrace::TxResult::Timeout; break; }
        if (ia & kIntTxSent) { ok = true; res = pdtrace::TxResult::TxSent; break; }
        if (ia & kIntRetryFail) { res = pdtrace::TxResult::RetryFail; break; }
    }
    wr(kControl3, kRetries3Auto);
    if (res == pdtrace::TxResult::Inline && last_ia == 0) res = pdtrace::TxResult::Timeout;   // no register read at all: unknown
    g_st.tx_timed_out = res == pdtrace::TxResult::Inline || res == pdtrace::TxResult::Timeout;
    pdtrace::tx_result(res, (std::uint32_t(systick::micros() - g_st.tx_start_us) + 500u) / 1000u, last_ia);
    K2LOG("[IQ] t=%u TX type %u id %u rev %u: %s (%u us)\n", unsigned(systick::millis()), unsigned(m.header & 0x1F),
          unsigned((m.header >> 9) & 7), unsigned((m.header >> 6) & 3), ok ? "sent" : "no TXSENT",   // k2-plain: hot path
          unsigned(systick::micros() - g_st.tx_start_us));
    return ok;
}

constexpr std::uint8_t kIdFailed = 8;   // in msg_id beside the 3-bit id, so every reset of the id to 0 clears it

bool transmit(const pd::TxMsg& m) {
    g_st.tx_timed_out = g_st.tx_nack = false;
    if (!g_st.tx_allowed) {
        // Passive mode: no frame ever goes on CC - no GoodCRC, no Reject/Accept/Soft_Reset answer, not even a Hard
        // Reset - until an active user feature demands the wire (see the CrcDemand in active_tick()).
        K2LOG("[FUSB302] TX refused (passive): type %d%s\n", m.header & 0x1F, m.hard_reset ? " (hard reset)" : "");   // k2-plain: hot path
        return false;
    }
    g_st.far_caps = 0;   // from here a GoodCRC may be the source's to this message, whatever role it claims
    if (m.hard_reset) {
        pdtrace::reset(pdtrace::ResetKind::HardTx);
        wr(kControl3, kRetries3Auto | kSendHardReset);  // self-clearing
        delay_ms(15);   // real ms; 5 nominal was ~14 real
        wr(kReset, kPdReset);
        flush_fifos();
        g_st.msg_id = 0;
        g_st.new_source = true;
        if (!g_st.is_inline) g_st.detach.hard_reset(systick::millis());   // our own link resets: its VBUS gap is no detach (pd_passive.hpp)
        if (g_st.iq_inited) iq().on_hard_reset(systick::millis());
        K2LOG("[PD] t=%u Hard reset sent\n", unsigned(systick::millis()));
        return true;
    }
    if (m.inline_tx) return transmit_inline(m);
    const bool soft_reset = m.restart_id && (m.header & 0x1F) == pd::kCtlSoftReset;
    const std::uint8_t id_next = (g_st.msg_id + (g_st.msg_id & kIdFailed ? 1 : 0)) & 7;
    if (m.restart_id) g_st.msg_id = 0;
    // The last send failed (kIdFailed). USB PD: the counter advances once the tries have run out, for the partner may have heard the
    // message and drops the next one with its id as a retry. Only the sink's repeat of that very message keeps the id, to be dropped so.
    if ((g_st.msg_id & kIdFailed) && !(m.repeat && m.header == g_st.failed_header)) g_st.msg_id = (g_st.msg_id + 1) & 7;
    std::uint16_t header = pd::with_msg_id(m.header, g_st.msg_id);
#if K2_OPPO_PROBE
    if (dfp_now() && m.sop == pd::Sop::Sop) header = std::uint16_t(header | 0x20);   // Host report or a DR_Swap: the K2 is DFP
#else
    if (g_st.lh_dfp && m.sop == pd::Sop::Sop) header = std::uint16_t(header | 0x20);   // Host report: the K2 is DFP
#endif
    TxFrame buf;
    const unsigned n = tx_frame(header, m, buf);
    clear_irqs();
    if ((header & 0x1F) == pd::kCtlSoftReset && m.len == 0) pdtrace::reset(pdtrace::ResetKind::SoftTx);
    fifo_write_tx(header, {m.data.data(), m.len < m.data.size() ? m.len : m.data.size()}, {buf.data(), n});
    wr(kControl0, kTxStart);
    g_st.tx_start_us = systick::micros();
    bool ok = false;
    pdtrace::TxResult res = pdtrace::TxResult::Timeout;
    std::uint8_t last_ia = 0;
    int waited = 0;
    const std::uint8_t sent_id = std::uint8_t((header >> 9) & 7);
    bool peek = !g_st.rx_held.valid;   // a frame already held stays first: nothing is read past it
    for (int t = 0; t < 40; t++) {
        // The chip never sent our Soft_Reset (CC busy as it started: neither TXSENT nor RETRYFAIL past the retries) and gave a list its
        // GoodCRC meanwhile: that is owed a Request within 24 ms.
        if (soft_reset && t >= 8 && g_st.rx_held.valid && (g_st.rx_held.pre[1] & 0x1F) == pd::kDataSourceCap && (g_st.rx_held.pre[2] & 0x70)) break;
        // 40 passes of 1 ms plus the bit-banged read each (~117 ms on the Black Box with the old long delay_ms); the chip's 3 retries end far sooner
        delay_ms(1);
        waited = t + 1;
        std::uint8_t ia = 0;
        if (!rd_ia(ia)) continue;
        last_ia |= ia;
        if (ia & kIntHardRst) g_st.hr_latched = true;
        if (ia & kIntTxSent) { ok = true; res = pdtrace::TxResult::TxSent; break; }
        if (ia & kIntRetryFail) { res = pdtrace::TxResult::RetryFail; break; }
        if (ia & kIntHardRst) break;   // the source is power-cycling: nothing will GoodCRC this, service() resets the engine next
        // No TXSENT on the first read: look for the GoodCRC in the RX FIFO. Passes 2..8 (~25 ms) cover the chip's retries;
        // past them a GoodCRC no longer comes, and each look costs a STATUS1 read.
        if (peek && t >= 1 && t < 8 && rx_ack_peek(sent_id, peek)) { ok = true; res = pdtrace::TxResult::RxGoodCrc; break; }
    }
    const std::uint32_t seq_end = g_st.rxstamp.seq();
    // The GoodCRC's edge (if it made one) is no frame's: the Accept that follows must not take it. A frame held by the peek keeps its own.
    if (!g_st.rx_held.valid) g_st.rxstamp.drained(seq_end);
    g_st.tx_timed_out = res == pdtrace::TxResult::Timeout;
    if (g_st.tx_timed_out) g_st.err.tx_timeout();
    // A timeout (neither TXSENT nor RETRYFAIL seen) is ambiguous: the source may have GoodCRC'd it (the black box showed
    // exactly that after a Get_Source_Cap_Extended): the id is spent. After a RETRYFAIL the next message decides (above).
    if (ok || g_st.tx_timed_out) g_st.msg_id = (g_st.msg_id + 1) & 7;
    else { g_st.msg_id |= kIdFailed; g_st.failed_header = m.header; }
    // Nobody acked our Soft_Reset: the source may still drop the id of our last message before it (never heard) or id 0 (heard).
    if (soft_reset && !ok) g_st.msg_id = id_next ? id_next : 1;
    g_st.reset_out = soft_reset && res == pdtrace::TxResult::TxSent;   // RxGoodCrc: the GoodCRC is read already, nothing was before it
    // Failed: one INTERRUPT read, on this path only, tells a frame the chip never sent (I_COLLISION: CC was busy) from one that
    // went out unacknowledged. The trace says so; the id rule and the caller's result stay as they were.
    if (!ok && !(last_ia & kIntHardRst)) {
        std::uint8_t irq = 0;
        if (rd_int(irq) && (irq & pd::fusberr::kIntCollision)) res = pdtrace::TxResult::Collision;
    }
    g_st.tx_nack = res == pdtrace::TxResult::RetryFail;
    pdtrace::tx_result(res, std::uint32_t(waited), last_ia);
    K2LOG("[TX] type %d header 0x%04X len %d: %s\n", m.header & 0x1F, header, m.len,
                ok ? "GoodCRC" : "no GoodCRC");   // k2-plain: hot path
    K2LOG("[PD] t=%u TX type %d id %d specrev-field %d: %s (%d ms)\n", unsigned(systick::millis()), m.header & 0x1F,
                (header >> 9) & 7, (header >> 6) & 3, ok ? "GoodCRC" : "no GoodCRC", waited);   // k2-plain: hot path
    return ok;
}

}  // namespace

namespace detail {

bool transmit_msg(const pd::TxMsg& m) { return transmit(m); }

std::uint8_t ctl1() { return phy::control1(g_st.crc_on, g_st.sop_prime_hook != nullptr, g_st.cable_read); }

// SWITCHES1 for the active line, Auto-CRC on or off (`g_st.crc_on`).
void write_sw1() {
#if K2_OPPO_PROBE
    g_st.sw1_dfp = dfp_now();
    wr(kSwitches1, std::uint8_t(phy::sw1(g_st.active_cc, g_st.crc_on) | (g_st.sw1_dfp ? phy::kSw1DataRole : 0)));
#else
    wr(kSwitches1, std::uint8_t(phy::sw1(g_st.active_cc, g_st.crc_on) | (g_st.lh_dfp ? phy::kSw1DataRole : 0)));
#endif
    wr(kControl1, std::uint8_t(ctl1() & ~phy::kRxFlush));   // never flush queued frames while toggling Auto-CRC / SOP' (flush_rx() does that)
}
void flush_rx() {
    const std::uint32_t seq0 = g_st.rxstamp.seq();
    wr(kControl1, ctl1());
    g_st.rx_held.valid = false;
    g_st.reset_out = false;
    g_st.caps_late.valid = false;
    g_st.rx_wait_on = false;
    g_st.rx_pre_ack = false;
    g_st.rxstamp.drained(seq0);   // the frames those edges were for are gone
}
// An attach sniff is about to turn Auto-CRC on: a whole frame already in the RX FIFO (STATUS0 CRC_CHK holds until the next SOP)
// landed with no GoodCRC of ours, and the source's PHY is retrying it; rx_take's next empty or still-arriving look ends the backlog.
// The mark can cover one frame too many: caps that begin after this look and are whole before the next one. The chip answers those,
// so I_GCRCSENT is counted from here (see caps_acked_after_all).
// `arriving`: also a frame still arriving. It may end just before the write, and then a Soft_Reset or a Request meets its resend.
void note_pre_ack_backlog(bool arriving) {
    std::uint8_t b = 0;
    rd(kInterruptB, b);
    g_st.gcrc_sent = false;
    std::uint8_t st1 = kRxEmpty, st0 = 0;
    g_st.rx_pre_ack = rd(kStatus1, st1) && !(st1 & kRxEmpty) && (arriving || (rd(kStatus0, st0) && (st0 & kCrcChk)));   // plain reads: rd_st1 stays inlined in rx_take
}
// After anything that may have moved the sink's data role (a DR_Swap answer, its timeout, a reset): SWITCHES1 follows at once.
#if K2_OPPO_PROBE
void sync_role() { if (g_st.active_cc != 0 && dfp_now() != g_st.sw1_dfp) write_sw1(); }
#else
inline void sync_role() {}
#endif

}  // namespace detail

namespace {

// Auto-CRC and Rd follow the active operations, each with its own demand (pd::CrcDemand): the chip may ACK and transmit while
// `crc_busy`; the K2 presents Rd on the active line only while `rd_busy` (a sink operation). The armed e-marker spoof is
// CRC demand without Rd demand: it used to set Rd too and kept it for good (hardware 2026-11-06).
void update_crc(bool crc_busy, bool rd_busy) {
    const std::uint32_t now = systick::millis();
    const bool want = g_st.crc.update(now, crc_busy);
    const bool rd = g_st.rd_gate.update(now, rd_busy);
    if (rd != g_st.rd_op) {
        g_st.rd_op = rd;
        apply_rd();
        K2LOG("[PD] Rd %s (sink operation)\n", rd ? "on" : "off");
    }
    if (want == g_st.crc_on) return;
    g_st.crc_on = want;
    write_sw1();
    if (want) K2LOG("[PD] Auto-CRC on (active operation)\n");
    else K2LOG("[PD] Auto-CRC off (passive)\n");
}

}  // namespace

namespace detail {

std::uint8_t idle_rd() {
    if (g_st.lh || downstream_now() || g_st.cmd_detached) return 0;
    std::uint8_t run = g_st.rd_start ? pd::key_rd_lines(emkra::run_rd_lines(g_st.ra, g_st.is_inline, 0), g_st.pin_rd, 0) : std::uint8_t(0);
    // "Both while no line is known" is one line at a time: Rd on both is the Debug Accessory signature (rd-rd-debug-accessory-latch).
    if (run == (kPdwn1 | kPdwn2)) run = (g_st.force_cc != 0 ? g_st.force_cc : g_st.run_line) == 2 ? kPdwn2 : kPdwn1;
    const std::uint8_t own = std::uint8_t(g_st.pin_rd | run) & (kPdwn1 | kPdwn2);
    if (own != 0) return own;
    const std::uint8_t hold = g_st.idle_wake.line();
    return hold == 1 ? kPdwn1 : hold == 2 ? kPdwn2 : std::uint8_t(0);
}

bool inline_now() { return g_st.is_inline; }
bool far_sink_heard() { return far_sink_seen() || g_st.far_ack; }
bool downstream_now() { return (g_st.is_inline && !g_st.lh) || far_sink_heard() || g_st.handed_back; }

}  // namespace detail

bool own_rd() { return detail::g_st.rd_op || detail::g_st.rd_start || detail::g_st.ra || detail::g_st.pin_rd != 0 || detail::idle_rd() != 0; }

namespace {
bool sole_sink() { return !detail::downstream_now(); }

// The Rd seek (k2/pd/pd_rdseek.hpp): our Rd sits on a line a Rd-less scan picked and no Rp answers it. The source may show its Rp only
// on the other line (an Anker splitter behind a 140 W charger, hardware 2026-11-09). The single Rd moves there, the way a real sink's
// CC logic toggles; never both lines (the Debug Accessory signature), never inline, and never where Rd is not ours to move.
bool rd_seek_wanted() {
    return g_st.seek_passive && (g_st.rd_op || g_st.rd_start) && !inline_now() && !g_st.ra && g_st.pin_rd == 0 && g_st.force_cc == 0 &&
           !g_st.pd_traffic && g_st.vbus_mv.get() < 3000 &&   // PD traffic or a live VBUS: the line is the source's, whatever the comparator says
           g_st.cut.held() == 0;                              // so is a line whose Rp outlived a VBUS cut
}
void rd_seek_move() {
    const std::uint8_t to = g_st.active_cc == 1 ? 2 : 1;
    // the dwell that just ran: the slow one on a standby-signature line (pattern slow-rp-wake), the ordinary one otherwise
    const std::uint32_t dwell = rdseek().standby(g_st.active_cc) ? pd::kSlowWakeDwellMs : pd::kRdSeekDwellMs;
    K2LOG("[FUSB302] Rd seek: no Rp on CC%u over our Rd for %u ms, Rd moves to CC%u (move %u of %u)\n", unsigned(g_st.active_cc),
          unsigned(dwell), unsigned(to), unsigned(rdseek().moves()), unsigned(pd::kRdSeekMoves));
    apply_cc_choice({true, cc_mask(), to}, false, 0, true);
}

// `pd attach`'s one try of the other line, asked when the no-Rp rule would detach. Not once PD or anything else has named the
// line, and not after a seek or a line trial has moved the Rd already.
bool try_other_line(std::uint32_t now) {
    if (g_st.other_try_until == 0 || std::int32_t(now - g_st.other_try_until) >= 0) return false;
    if (!g_st.rd_start || g_st.pd_seen_attach || downstream_now() || g_st.ra || g_st.pin_rd != 0 || g_st.force_cc != 0 ||
        g_st.cut.held() != 0 || rdseek().moves() != 0 || g_st.linefb.moves() != 0)
        return false;
    g_st.other_try_until = 0;
    const std::uint8_t to = g_st.active_cc == 1 ? 2 : 1;
    K2LOG("[PD] pd attach: no Rp on CC%u, Rd tries CC%u\n", unsigned(g_st.active_cc), unsigned(to));
    apply_cc_choice({true, cc_mask(), to}, false, 0, true);
    return true;
}

// The direct-plug line fallback (pd::LineFallback, pattern direct-plug-one-line-wake): our Rd sits on a line that shows the Rp,
// the other line (no Rd of ours on it) reads the open Rp level too, and VBUS stays dark: the charger may wake only for the other
// line. The same Rd owners as the seek (a charger-test run, pd-reread, pd attach: g_st.rd_op / g_st.rd_start), and the same lines that
// are nobody's to move: a key mode's or lab pin, the Ra mode, a forced line (pd-reread --line), a sink downstream, PD already seen.
// The move is the seek's: one SWITCHES0 write, so the Rd leaves one line and lands on the other in the same register write.
bool line_fallback_eligible() {
    return (g_st.rd_op || g_st.rd_start) && !downstream_now() && !g_st.ra && g_st.pin_rd == 0 && g_st.force_cc == 0 && !g_st.pd_traffic &&
           g_st.cut.held() == 0;   // pattern vbus-cut-rp-stays: the cut proved the line, a move would restart the charger
}
bool line_fallback_other_rp() {
    if (g_st.vconn_applied) return false;   // the chip's own supply sits on that line: its level says nothing about a source
    const std::int32_t mv = g_st.active_cc == 1 ? g_st.cc2_mv.get() : g_st.cc1_mv.get();
    return mv >= pd::kStandbyOpenMv;
}
void line_fallback_move() {
    const std::uint8_t from = g_st.active_cc, to = from == 1 ? 2 : 1;
    K2LOG("[PD] Rd CC%u -> CC%u: no VBUS after %u ms on a direct plug (try %u)\n", unsigned(from), unsigned(to),
          unsigned(g_st.linefb.ran_ms()), unsigned(g_st.linefb.moves()));
    apply_cc_choice({true, cc_mask(), to}, false, 0, true);
}

// The listen hunt (pd::RxHunt): only the receiver moves, nothing on the wire changes. Never while the K2 is a party to the link
// (its Rd, VCONN or Auto-CRC) or the line is someone's (a pin, a forced line, the Ra mode, the loop host).
bool rx_hunt_eligible() {
    return (g_st.sw0 & (kPdwn1 | kPdwn2 | kVconnCc1 | kVconnCc2)) == 0 && !g_st.crc_on && g_st.pin_rd == 0 && g_st.force_cc == 0 && !g_st.ra &&
           !g_st.lh && !g_st.run_owner && !g_st.listen.running();
}
void rx_hunt_move() {
    const std::uint8_t to = g_st.active_cc == 1 ? 2 : 1;
    if (g_st.rxhunt.moves() <= 8)   // a long silent contract keeps the hunt alternating: the log names the first moves only
        K2LOG("[PD] Listen CC%u -> CC%u: no PD frame, VBUS %d mV (move %u)\n", unsigned(g_st.active_cc), unsigned(to),
              int(g_st.vbus_mv.get()), unsigned(g_st.rxhunt.moves()));
    g_st.active_cc = to;
    wr(kSwitches0, std::uint8_t((g_st.sw0 & ~(kMeasCc1 | kMeasCc2)) | phy::sw0_measure(to)));
    write_sw1();
    flush_rx();   // the old line's leftovers
}

}  // namespace

namespace detail {

void reset_contract_linger() { g_st.contract_linger.reset(); }

// Sink engine state changes go to the black box; called after every place the engine can move.
void trace_sink() {
    const pd::SinkStatus& s = sink().status();
    const std::uint32_t packed =
        0x80000000u |
        static_cast<std::uint32_t>(static_cast<std::uint8_t>(s.state)) |
        (static_cast<std::uint32_t>(static_cast<std::uint8_t>(s.result)) << 8) |
        (static_cast<std::uint32_t>(s.pos) << 16) |
        (static_cast<std::uint32_t>((s.held ? 1u : 0u) | (s.epr_mode ? 2u : 0u)) << 24);
    if (packed == g_st.sink_traced) [[likely]] return;
    g_st.sink_traced = packed;
    pdtrace::sink(std::uint8_t(s.state), std::uint8_t(s.result), s.held, s.epr_mode, s.pos);
}

// log_pdo, log_epr_info, log_ext, log_cable live in fusb302_cold.cpp (-Oz).

}  // namespace detail

namespace {

void handle_frame(pd::Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, bool wire = true) {
    const bool ext = (header >> 15) & 1;
    const unsigned msg_type = header & 0x1F, num_do = (header >> 12) & 7;
    // pattern far-sink-goodcrc: a sink-role GoodCRC with the MessageID of the source's list just heard is another sink's (the chip never puts
    // its own in the RX FIFO). It comes ~1 ms after the list, before a Request of ours, so the K2 lets go before the two collide.
    if (wire && !g_st.lh) {
        const std::uint8_t id = std::uint8_t(((header >> 9) & 7) + 1);
        const bool on_sop = sop == pd::Sop::Sop;
        if (on_sop && (header & 0xF11F) == pd::kCtlGoodCrc && g_st.far_caps == id) g_st.far_ack = true;
        g_st.far_caps = on_sop && num_do > 0 && (header & 0x811F) == (0x100 | pd::kDataSourceCap) ? id : std::uint8_t(0);
    }
    g_st.pd_traffic = true;
    g_st.pd_seen_attach = true;
    if (sop != pd::Sop::Sop || (header & 0x100)) g_st.src_seen_attach = true;
    const std::uint32_t fresh_before = g_st.fresh_rx_ms;
    const bool first_list = g_st.new_source;
    g_st.fresh_rx_ms = systick::millis();
    if (g_st.reset_out && sop == pd::Sop::Sop) {
        // The RX FIFO keeps the order: a list read ahead of the GoodCRC for our Soft_Reset is from before it. A Request to it would meet
        // the source's Accept; the list that follows the Accept is the one to answer. An empty FIFO ends it too (rx_take): TXSENT comes with that GoodCRC.
        const bool ends = !ext && num_do == 0 && (msg_type == pd::kCtlGoodCrc || msg_type == pd::kCtlAccept || msg_type == pd::kCtlSoftReset);
        if (ends) g_st.reset_out = false;
        else {
            K2LOG("[PD] type %u from before our Soft_Reset: void\n", msg_type);
            return;
        }
    }
    // Any message after the dropped caps may be the one the chip's GoodCRC answered (an SOP' question beside a spoof is): the copy is
    // no longer proven acked. The FIFO is empty before it is taken, so the chip never GoodCRC'd a frame that has not passed here.
    if (wire && !(num_do == 0 && !ext && msg_type == pd::kCtlGoodCrc)) g_st.caps_late.valid = false;
    // Every wire frame, also with no run going: the watch keeps the sniffed contract and the source's MessageID, so a run on a
    // fresh contract can skip its first reset.
    if (wire) {
        iq().on_message(sop, header, payload, systick::millis());
#if K2_PDLIMIT
        if (g_st.lim_on) lim().on_message(sop, header, payload, systick::millis());
#endif
    }
    if (sop == pd::Sop::Sop && !ext && msg_type == 0x01 && num_do > 0)
        pdtrace::mark(pdtrace::kMarkCaps, std::uint16_t(inline_now() ? 2 : 0), std::uint16_t(sink().status().state));
    const auto end_attach_sniff = [&](std::uint32_t now_ms) {
        if (g_st.attach_sniff_done) return;
        g_st.attach_sniff_done = true;
        g_st.attach_sniff_forced = false;
        g_st.hr_sniff = false;
        if (!g_st.crc_on && g_st.crc_wanted) {
            note_pre_ack_backlog(false);
            g_st.crc_on = true;
            g_st.crc.update(now_ms, true);
            write_sw1();
            g_st.tx_allowed = true;
            K2LOG("[PD] Auto-CRC on (active operation)\n");
        }
    };
    const bool caps_msg = sop == pd::Sop::Sop && !ext && msg_type == 0x01 && num_do > 0;
    // The source's Soft_Reset is owed an Accept as caps are owed a Request and ends the sniff too (unanswered: its Hard Reset).
    if (caps_msg || (sop == pd::Sop::Sop && !ext && num_do == 0 && msg_type == pd::kCtlSoftReset && !inline_now())) {
        // Caps that landed while any attach sniff held Auto-CRC off (this copy, or one queued behind the frame that ended the sniff)
        // got no GoodCRC: the source's PHY sends them again ~1 ms later. A Request to this copy meets a source still retrying and
        // ends in its Hard Reset (Baseus 140W, 2026-12-15: every Link reset), so it is dropped uncounted; the retry is answered.
        const bool unacked = wire && !inline_now() &&
                             (g_st.rx_pre_ack || (!g_st.crc_on && g_st.crc_wanted && !g_st.attach_sniff_done));
        end_attach_sniff(systick::millis());
        if (unacked) {
            HeldRx& h = g_st.caps_late;
            h.valid = true;
            h.pre = {0xE0, std::uint8_t(header), std::uint8_t(header >> 8)};
            std::copy_n(payload.begin(), std::min(payload.size(), h.body.size()), h.body.begin());
            g_st.caps_late_ms = systick::millis();
            if (caps_msg) K2LOG("[PD] caps during the attach sniff had no GoodCRC: dropped, waiting for the resend\n");
            else K2LOG("[PD] Soft_Reset during the attach sniff had no GoodCRC: dropped, waiting for the resend\n");
            return;
        }
    }
    if (caps_msg && !g_st.crc_on) g_st.caps_late_ms = systick::millis();
    if (caps_msg && g_st.crc_on && sink().list_acked())
        K2LOG("[PD] caps got our GoodCRC before our Soft_Reset left: answered, no reset\n");
    if (caps_msg) {
        g_st.caps_count++;
        g_st.caps_acked = g_st.crc_on;
        g_st.session.caps_rx();
        // Source_Capabilities from another attach: the Identify result was that partner's, not this one's,
        // unless ident_alone_hold intentionally keeps a standalone DRP's Sink readout across a Charger wake.
        if (!g_st.ident_alone_hold && g_st.ident_session != 0 && g_st.session.id() != g_st.ident_session) {
            g_st.ident_result_valid = false;
            g_st.ident_alone_hold = false;
        }
    }
    // First capabilities after a re-attach: drop the previous charger's data so two sources never mix.
    if (g_st.new_source && sop == pd::Sop::Sop &&
        ((!ext && msg_type == 0x01 && num_do > 0) || (ext && msg_type == pd::kExtEprSourceCaps))) {
        g_st.engine.reset_source();
        g_st.new_source = false;
    }
    if (sop == pd::Sop::Sop && !ext && num_do == 0 &&
        (msg_type == pd::kCtlAccept || msg_type == pd::kCtlReject || msg_type == pd::kCtlPsRdy ||
         msg_type == pd::kCtlWait))
        K2LOG("[PD] t=%u RX %s id %d (auto-crc %s)\n", unsigned(systick::millis()), pd::control_name(msg_type),
                    (header >> 9) & 7, g_st.crc_on ? "on" : "OFF");
    if (sop == pd::Sop::Sop && !ext && num_do > 0 && msg_type == pd::kDataEprMode && payload.size() >= 4) {
        const unsigned action = payload[3], data = payload[2];   // EPR_Mode data object bits 31..24 / 23..16
        if (action == pd::kEprFailed)
            K2LOG("[PD] RX EPR_Mode Enter_Failed: %u (%s)\n", data, pd::epr_fail_name(std::uint8_t(data)));
        else
            K2LOG("[PD] RX EPR_Mode action %u\n", action);
    }
    const auto cable_acks = g_st.engine.cable_acks;
    const pd::EprInfo info_before = sink().status().epr_info;
    g_st.engine.epr_info_only = info_before == pd::EprInfo::Pending;   // the answer to our SPR-mode query is not the live list
    g_st.engine.mfr_target_batt = ident_running() && ident().status().step == pd::IdStep::BattMfrInfo;
    g_st.engine.on_message(sop, header, payload, g_st.active_cc);
    {   // the Request period feeds the PPS keep-alive label on the home footer (no caps on record)
        const std::uint32_t req = g_st.engine.contract.requests;
        if (req != g_st.req_seen) {
            const std::uint32_t now = systick::millis();
            if (g_st.req_last_ms) g_st.req_period_ms = now - g_st.req_last_ms;
            g_st.req_last_ms = now;
            g_st.req_seen = req;
        }
    }
    if (wire && !g_st.sop_prime_hook && g_st.engine.cable_acks != cable_acks) {
        g_st.cable_this_attach = true;
        end_attach_sniff(systick::millis());
        g_st.physical_cable = pd::cable_limits(g_st.engine.cable);
        g_st.physical_valid = true;
        g_st.physical_session = g_st.session.id();
        if (!inline_now()) emark_keep_take(g_st.physical_cable, true);
    }
    {
        const std::uint32_t now = systick::millis();
        // Get_Sink_Cap is answered only by a live Pd-mode sink: never in the PD-silent legacy session, never inline, never
        // while another sink's Request was seen. The identity / VDM and Soft_Reset replies follow the same inline rule
        // (set before this frame is handed to the sink: a far sink's Request precedes its first VDM).
        sink().set_gives_sink_cap(!g_st.legacy_only && sole_sink() && g_st.active_cc != 0);
        sink().set_answers_sop(sole_sink());
        sink().set_never_hard_reset(g_st.pin_rd != 0 || g_st.lh);   // see sync_hard_reset_policy()
        const unsigned swaps_before = sink().swaps_rx(pd::SwapKind::Dr) + sink().swaps_rx(pd::SwapKind::Pr) + sink().swaps_rx(pd::SwapKind::Fr);
        sink().on_message(sop, header, payload, now);
        sync_role();   // an Accept to our DR_Swap: the next GoodCRC already carries the new role
        if (swaps_before != unsigned(sink().swaps_rx(pd::SwapKind::Dr)) + sink().swaps_rx(pd::SwapKind::Pr) + sink().swaps_rx(pd::SwapKind::Fr)) {
            // Role swap asked by the partner (the sink answered it; see Sink::swaps_rx)
            const pd::SwapKind k = msg_type == pd::kCtlDrSwap ? pd::SwapKind::Dr : msg_type == pd::kCtlPrSwap ? pd::SwapKind::Pr : pd::SwapKind::Fr;
            const std::uint8_t reply = pd::Sink::swap_reply(k, sink().rev());
            K2LOG("[PD] swap rx %s -> %s\n", k == pd::SwapKind::Dr ? "DR_Swap" : k == pd::SwapKind::Pr ? "PR_Swap" : "FR_Swap",   // k2-plain: hot path
                  reply == pd::kCtlReject ? "Reject" : reply == pd::kCtlNotSupported ? "Not_Supported" : "none");   // k2-plain: hot path
        }
        if (sink().status().epr_info != info_before) detail::log_epr_info(sink().status().epr_info);
        // VCONN_Swap and its answers are the sole sink's business: inline the message is the device's talk with the charger and
        // the VCONN handler would answer it as a second sink (hardware 2026-11-13).
        if (sop == pd::Sop::Sop && !ext && num_do == 0 && sole_sink()) {
            const pd::VconnState vs = g_st.vconn.state();
            g_st.vconn.on_control(std::uint8_t(msg_type), now);
            if (vs != g_st.vconn.state() || msg_type == pd::kCtlVconnSwap) {
                K2LOG("[VCONN] RX control %u: state %u -> %u (why %u)\n", unsigned(msg_type), unsigned(vs), unsigned(g_st.vconn.state()), unsigned(g_st.vconn.why()));
                vconn_mark();
            }
        }
        bool requested_now = false;   // one of the branches below already asked for PDO 1 in this frame
        if (sop == pd::Sop::Sop && !ext && num_do > 0 && msg_type == pd::kDataSourceCap && sink().take_resume() && !downstream_now() && g_st.active_cc != 0 &&
            !g_st.legacy_only) {
            // After a source hard reset the contract is gone: ask for PDO 1 (5 V) again on our own.
            const pd::Err e = sink().answer_5v(0, now);
            requested_now = true;
            K2LOG("[PD] auto re-request after hard reset: err=%u\n", unsigned(e));
        }
        // A run start is a sink while it waits: PDO 1 (5 V) once, so the source gets its GoodCRC and a Request
        // and brings VBUS up (the C135 ramps ~2 V/s and gives up when its caps go unanswered, hardware 2026-11-03).
        if (g_st.rd_start && sop == pd::Sop::Sop && !ext && num_do > 0 && msg_type == pd::kDataSourceCap) {
            const std::uint8_t why = pd::start_request_blockers(downstream_now(), g_st.active_cc, sink().status().state == pd::SinkState::Idle, g_st.start_requested, g_st.legacy_only);
            if (why == 0) {
                g_st.start_requested = true;
                const pd::Err e = sink().answer_5v(0, now);
                requested_now = true;
                pdtrace::mark(pdtrace::kMarkAutoReq, std::uint16_t(e));   // the black box has no K2LOG: it shows the decision
                K2LOG("[PD] run start: request PDO 1 err=%u (auto-crc %s)\n", unsigned(e), g_st.crc_on ? "on" : "OFF");
            } else {
                pdtrace::mark(pdtrace::kMarkAutoReq, std::uint16_t(0x100 | why));
            }
        }
        // Whatever turned Auto-CRC on (a pd-reread's Identify, a Get_Source_Cap, the armed spoof), the chip's GoodCRC on these
        // caps started the source's SenderResponseTimer (24-30 ms): only a Request stops it, silence ends in a Hard Reset
        // (OnePlus 120W, 2026-11-06: reread on an already known line, caps acked, no Request, Hard Reset 27 ms later). So the
        // caps the chip acked always get PDO 1 here, unless the answer is somebody else's (pd::acked_caps_blockers). Auto-CRC
        // off (the passive idle path) never reaches this: nothing was acked, the source heard nothing and sends no timer.
        if (sop == pd::Sop::Sop && !ext && num_do > 0 && msg_type == pd::kDataSourceCap) {
            // A self-powered K2 (pinned Rd) asks for 5 V at a modest current and never lets a failed attempt leave the source
            // without a Request: Failed counts as idle there, so the next re-announce is asked again (nothing sends a Hard Reset).
            const bool hold = (!g_st.rd_start && pd::self_hold_wanted(g_st.pin_rd, downstream_now(), g_st.legacy_only)) || g_st.lh;
            const pd::SinkState st = sink().status().state;
            const bool sink_idle = st == pd::SinkState::Idle || (hold && st == pd::SinkState::Failed);
            // After an alone-Identify handed the line back, a late caps message must not re-hold a contract (and the Rd).
            if ((!g_st.ident_alone_hold || g_st.reread_owns_rd || g_st.reread_made_contract) &&
                pd::acked_caps_need_request(g_st.caps_acked, downstream_now(), g_st.active_cc, g_st.legacy_only, sink_idle, g_st.prep.active(),
                                            requested_now)) {
                const pd::Err e = sink().answer_5v(hold ? pd::kSelfHoldMa : std::uint16_t(0), now);
                pdtrace::mark(pdtrace::kMarkAutoReq, std::uint16_t((hold ? 0x300 : 0x200) | unsigned(e)));
                K2LOG("[PD] acked caps: request PDO 1 err=%u\n", unsigned(e));
                if (hold) K2LOG("[PD] self-power hold: 5 V contract asked at %u mA\n", unsigned(pd::kSelfHoldMa));
            }
        }
        ident().on_message(sop, header, payload, now);
        probe().on_message(sop, header, payload, now);
        reread().on_message(sop, header, payload, now);
#if K2_HOST_REPORT
        if (g_st.lh && wire && sop == pd::Sop::Sop) g_st.lh->on_message(header, payload, now);
#endif
    }
    // Inline, the spoof answers only inside the run's window and only a frame the chip acknowledged (Auto-CRC on): the first
    // query arrives unacknowledged (the window opens on it), and an answer to a message the charger counts as lost would confuse it.
    // Never without Auto-CRC: the spoof's demand is what turns it on (pd::spoof_demand), so no Rd of ours = no answer.
    if (sop != pd::Sop::Sop && g_st.sop_prime_hook && g_st.crc_on && (!inline_now() || iq().sopp_window(systick::millis()))) {
        g_st.cable_asked = true;
        g_st.sop_prime_hook(sop == pd::Sop::SopP ? 1 : 2, header, payload);
    }
    if (sop != pd::Sop::Sop) {  // passive SOP'/SOP'' traffic: report, never answer
        K2LOG("[PD] SOP%s %s 0x%04X, %d objects\n", sop == pd::Sop::SopP ? "'" : "''",
                    msg_type == pd::kMsgVendorDefined ? "VDM" : "msg", header, num_do);
        if (g_st.engine.cable.valid && msg_type == pd::kMsgVendorDefined) log_cable(g_st.engine.cable);
        return;
    }
    const bool info_chunk = g_st.engine.epr_info_only && sop == pd::Sop::Sop && ext && msg_type == pd::kExtEprSourceCaps;
    const pd::SourceCaps& c = info_chunk ? g_st.engine.epr_info : g_st.engine.caps;
    if (sop == pd::Sop::Sop && ext && msg_type == pd::kExtEprSourceCaps) {
        K2LOG("[PD] EPR_Source_Capabilities%s chunk: %d PDOs so far%s, rev=%d (CC%d)\n", info_chunk ? " (info)" : "", c.num_pdos,   // k2-plain: hot path
                    c.epr_partial ? " (partial)" : "", c.spec_rev, c.active_cc);   // k2-plain: hot path
        for (int i = 0; i < c.num_pdos; i++) log_pdo(i + 1, c.pdos[i]);
    } else if (caps_msg && c.raw_header != header) {
        K2LOG("[PD] Source_Capabilities of the sink (%d PDOs): the charger's list stands\n", num_do);
    } else if (caps_msg) {
        // A source that repeats its caps floods the HID log ring: the first block of a source, a change and one block per
        // 10 s get through (with the repeats held back); the Black Box records every message regardless.
        std::uint32_t raw[pd::kMaxPdos];
        const unsigned n = unsigned(c.num_pdos) < pd::kMaxPdos ? unsigned(c.num_pdos) : unsigned(pd::kMaxPdos);
        for (unsigned i = 0; i < n; i++) raw[i] = c.pdos[i].raw;
        const pd::CapsLogGate::Decision d = g_st.caps_log.on_caps(g_st.session.id(), pd::caps_content_hash(raw, n, unsigned(c.spec_rev), unsigned(c.active_cc)),
                                                              systick::millis());
        if (d.same && !first_list && !g_st.crc_on) g_st.fresh_rx_ms = fresh_before;   // no GoodCRC of ours: the source only says it again
        if (d.log) {
            if (d.repeats) K2LOG("[PD] Source_Capabilities: %u identical repeats held back\n", unsigned(d.repeats));
            K2LOG("[PD] Source_Capabilities received: %d PDOs, rev=%d (CC%d)\n", c.num_pdos, c.spec_rev,
                        c.active_cc);
            for (int i = 0; i < c.num_pdos; i++) log_pdo(i + 1, c.pdos[i]);
        }
    } else if (sop == pd::Sop::Sop && !ext && msg_type == pd::kMsgVendorDefined) {
        log_vdm(header, payload);
    } else if (sop == pd::Sop::Sop && ext) {
        log_ext(msg_type);
    } else if (sop == pd::Sop::Sop && num_do > 0 && (msg_type == pd::kDataSourceInfo || msg_type == pd::kDataAlert || msg_type == pd::kDataBatteryStatus)) {
        log_source_msg(header, payload);
    } else if (sop == pd::Sop::Sop && !ext && msg_type == pd::kDataRevision) {
        const pd::Revision& r = g_st.engine.ext.revision;
        K2LOG("[PD] Revision: PD %d.%d, version %d.%d\n", r.rev_major, r.rev_minor, r.ver_major,
                    r.ver_minor);
    } else if (num_do == 0 && !ext) {
        K2LOG("[PD] Control message: %s (0x%02X)\n", pd::control_name(msg_type), msg_type);
    }
}

}  // namespace

namespace detail {
void handle_frame_entry(pd::Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, bool wire) {
    handle_frame(sop, header, payload, wire);
}
}  // namespace detail

bool inline_mode() { return inline_now(); }
bool sink_downstream() { return downstream_now(); }
void handback_silence() {
    g_st.handed_back = true;
    g_st.handed_at = systick::millis();
    apply_rd();
}
bool handback_silent() { return g_st.handed_back; }

namespace {

bool line_idle(std::uint32_t now) { return !g_st.rx_nonempty && now - g_st.last_rx_ms >= kIdleQuietMs; }

void prep_tick(std::uint32_t now) {
    const pd::TriggerPrep::Act act = g_st.prep.tick(now, g_st.caps_count);
    switch (act) {
        case pd::TriggerPrep::Act::None: break;
        case pd::TriggerPrep::Act::OpenCc:
            K2LOG("[PD] t=%u Trigger prepare: caps were not ACKed, cycling CC (Auto-CRC on)\n", unsigned(now));
            pins::cc1_switch.clear();
            pins::cc2_switch.clear();
            break;
        case pd::TriggerPrep::Act::CloseCc:
            cc_switches(false, cc_mask());
            g_st.msg_id = 0;
            g_st.new_source = true;
            g_st.detach.reset();  // the 150 ms the line was open is not a detach
            K2LOG("[PD] t=%u Trigger prepare: CC closed, waiting for Source_Capabilities\n", unsigned(now));
            break;
        case pd::TriggerPrep::Act::Send:
        case pd::TriggerPrep::Act::Answer: {
            if (!g_st.session.fresh()) {
                K2LOG("[PD] t=%u Trigger not sent: no Source_Capabilities in this attach (session %u)\n",
                            unsigned(now), unsigned(g_st.session.id()));
                break;
            }
            const pd::Err e = act == pd::TriggerPrep::Act::Answer ? detail::answer_prepared(now) : sink().trigger(g_st.prep_choice, now);
            detail::log_trigger(g_st.prep_choice, e);
            break;
        }
    }
}

// The linger of a Ready contract nobody holds ran out (pd::ContractLinger; the sink demand, Rd and Auto-CRC are already off
// by now). A contract sitting at another voltage, or in EPR mode, first goes back to the 5 V default: that Request is
// engaged again and starts a new linger. Otherwise the contract is forgotten, so the source sees the sink gone: Rd is off,
// and it drops VBUS and re-announces on its own. Never touches a held trigger, a run's own Rd or an operation in flight.
void contract_expired(std::uint32_t now) {
    const pd::SinkStatus& ss = sink().status();
    if (ss.state != pd::SinkState::Ready || ss.held) return;
    if (ss.pos != 1 || ss.epr_mode) {
        K2LOG("[PD] Contract unused for %u s: back to 5 V\n", unsigned(pd::kSinkIdleLingerMs / 1000));
        sink().release(now);
        return;
    }
    K2LOG("[PD] Contract released: Rd off, unused for %u s\n", unsigned(pd::kSinkIdleLingerMs / 1000));
    sink().detach();
}

}  // namespace

namespace detail {

// CC1 / CC2 net in mV from the ADC's newest sweep (raw * 3.3 V / 4096; the pins have no divider, so a 5 V VCONN reads at the rail).
bool cc_net_mv(std::uint16_t& cc1, std::uint16_t& cc2) {
    std::uint16_t r1 = 0, r2 = 0;
    if (!adc::latest_cc(r1, r2)) return false;
    cc1 = std::uint16_t(std::uint32_t(r1) * 3300u / 4096u);
    cc2 = std::uint16_t(std::uint32_t(r2) * 3300u / 4096u);
    return true;
}

void vconn_mark() {
    std::uint16_t c1 = 0, c2 = 0;
    cc_net_mv(c1, c2);
    pdtrace::mark(pdtrace::kMarkVconn,
                  std::uint16_t(unsigned(g_st.vconn.state()) | unsigned(g_st.vconn.why()) << 4 | (g_st.vconn_applied ? 0x100u : 0u) | unsigned(g_st.active_cc) << 12),
                  g_st.active_cc == 1 ? c2 : c1);   // b = the net VCONN goes on
}

// VCONN off now, PC13 low, the chip's switch open, the engine forgotten.
void vconn_force_off(pd::VconnWhy why) {
    const bool was = g_st.vconn_applied;
    g_st.vconn.reset(why);
    g_st.vconn_applied = false;
    if (was) {
        pc13_write(g_st.ra);
        if (g_st.active_cc != 0) apply_rd();
        K2LOG("[VCONN] off (%u)\n", unsigned(why));
        vconn_mark();
    }
}

}  // namespace detail

// Follows g_st.vconn: switches VCONN on / off. It goes only onto the line opposite the active one (the captive plug's other CC),
// only with a contract-less-safe line state: the other net must read like an Rp (above 2.0 V), not an Rd / Ra, and no sink inline.
void vconn_sync(std::uint32_t now) {
    if (g_st.vconn_tripped) {   // the chip's switch tripped (vconn_trip opened it): the role ends with the reason
        g_st.vconn_tripped = false;
        if (g_st.vconn_applied) vconn_force_off(g_st.vconn_fault == pd::VconnFault::OverTemp ? pd::VconnWhy::OverTemp : pd::VconnWhy::Ocp);
    }
    const bool want = g_st.vconn.want_on();
    if (want && !g_st.vconn_applied) {
        std::uint16_t c1 = 0, c2 = 0;
        const bool have = cc_net_mv(c1, c2);
        const std::uint16_t other = g_st.active_cc == 1 ? c2 : c1;
        if (g_st.active_cc == 0 || g_st.cc_open || inline_now() || !have || other < 2000 || !emkra::vconn_switch_allowed(g_st.ra)) {
            K2LOG("[VCONN] refused: cc=%u inline=%d adc=%d other net %u mV\n", unsigned(g_st.active_cc), int(inline_now()), int(have), unsigned(other));
            vconn_force_off(pd::VconnWhy::Refused);
            return;
        }
        pins::cc_vconn_gnd.write(true);
        g_st.vconn_applied = true;
        apply_rd();
        g_st.vconn_on_ms = now;
        g_st.vconn_log_pending = true;
        K2LOG("[VCONN] on: active cc%u, VCONN on cc%u (before: %u mV)\n", unsigned(g_st.active_cc), g_st.active_cc == 1 ? 2u : 1u, unsigned(other));
        vconn_mark();
    } else if (!want && g_st.vconn_applied) {
        vconn_force_off(g_st.vconn.why());   // the engine already gave the role up (partner's PS_RDY, timeout)
    }
    if (g_st.vconn_applied && g_st.vconn_log_pending && static_cast<std::int32_t>(now - g_st.vconn_on_ms) >= 5) {
        g_st.vconn_log_pending = false;
        std::uint16_t c1 = 0, c2 = 0;
        cc_net_mv(c1, c2);
        K2LOG("[VCONN] settled: cc1 %u mV, cc2 %u mV\n", unsigned(c1), unsigned(c2));
    }
}

// A pinned Rd means the source feeds the K2: a Hard Reset of our own would cut VBUS and kill it, so the sink engine only fails
// (it never transmits one). The explicit sink_hard_reset() tool is not covered.
void sync_hard_reset_policy() { sink().set_never_hard_reset(g_st.pin_rd != 0 || g_st.lh); }

// A sink behind the K2 became known (the inline latch, or another sink's Request or GoodCRC on the line): whatever the K2 had started as
// the device stops here. The sink engine drops its contract (no Request, no Soft Reset, no re-request), the Rd comes off, and Auto-CRC
// goes without its linger: our GoodCRC would meet the source's on the far sink's next message.
static void downstream_edge() {
    const bool down = downstream_now();
    if (down && !g_st.down_prev) {
        if (sink().status().state != pd::SinkState::Idle) sink().detach();
        g_st.crc.reset();
        apply_rd();
        K2LOG("[PD] Sink downstream (inline=%d far sink=%d): Rd off, no Request, no VDM answers\n", g_st.is_inline ? 1 : 0,   // 1 Request, 2 GoodCRC
              g_st.far_ack ? 2 : int(far_sink_seen()));
    }
    g_st.down_prev = down;
}

constexpr std::uint32_t kCapsLateMs = 8;   // past the source's last PHY retry
// The source of a PD-silent unit resends its list all the time. One is on the wire, or the last copy got no GoodCRC and the next may
// still come (~1.5 ms): a Soft_Reset now meets it (soak 2026-12-24: no GoodCRC in 31 ms, the source's Hard Reset).
K2_COLD [[gnu::noinline]] static bool list_coming(std::uint32_t now) {
    std::uint8_t st0 = 0, st1 = kRxEmpty;
    return now - g_st.caps_late_ms <= kCapsLateMs || (rd(kStatus0, st0) && (st0 & kActivity)) || (rd(kStatus1, st1) && !(st1 & kRxEmpty));
}

// Kept in service(): the pinned service path. Left to LTO's growth budget it moved past the zero-wait window.
[[gnu::always_inline]] inline void active_tick() {
    const std::uint32_t now = systick::millis();
    downstream_edge();
    sync_hard_reset_policy();
    prep_tick(now);
    if (sink().alert_owed()) alert_policy();
    const pd::EprInfo info_was = sink().status().epr_info;
    sink().tick(now);
    sync_role();
    if (sink().status().epr_info != info_was) log_epr_info(sink().status().epr_info);
    g_st.vconn.tick(now);
    if (g_st.vconn_give && g_st.vconn.state() == pd::VconnState::On && g_st.vconn.tx_idle()) {   // lab round trip: the role is ours (not driven), hand it back
        g_st.vconn_give = false;
        g_st.vconn.give(now);
        K2LOG("[VCONN] round trip: role taken, handing it back\n");
        vconn_mark();
    } else if (g_st.vconn_give && (g_st.vconn.state() == pd::VconnState::Failed || g_st.vconn.state() == pd::VconnState::Off)) {
        g_st.vconn_give = false;
    }
    vconn_sync(now);
    {   // Fully active for the whole contract: a running or held trigger, Identify, a pending
        // Get_Source_Cap or the prepare. Passive again only after release / detach (plus the linger).
        const pd::SinkStatus& ss0 = sink().status();
        const bool ready = ss0.state == pd::SinkState::Ready;
        // Our Soft_Reset leaves the sink Idle and not held at once; the wait for the caps it asks for is in flight too (PD Stress:
        // without it the queued Soft_Reset was refused in the same tick and Rd went 300 ms later).
        const bool in_flight = (ss0.state != pd::SinkState::Idle && ss0.state != pd::SinkState::Failed && !ready) ||
                               sink().soft_reset_pending();
        pd::CrcDemand d{.sink_active = false,
                        .sink_held = ss0.held,
                        .ident = ident_running() || g_st.ident_wait || probe_running() || reread_running() || oppo_active(),
                        .getcap = g_st.getcap_armed || g_st.vconn.state() != pd::VconnState::Off,   // a VCONN swap needs our GoodCRC
                        .prep = g_st.prep.crc_wanted(),
                        .run_start = g_st.rd_start && !inline_now() && !g_st.legacy_only,   // legacy-only: no GoodCRC for the source's caps
                        .self_hold = pd::self_hold_wanted(g_st.pin_rd, downstream_now(), g_st.legacy_only) || g_st.lh};   // Host report: the host feeds us   // pinned Rd: the brick feeds us, keep its PD alive
        // A Ready contract nobody holds counts only for kSinkIdleLingerMs after the last thing that used it.
        const bool engaged = in_flight || pd::rd_demand(d) || g_st.in_use.fresh(now);
        const bool counts = g_st.contract_linger.update(now, engaged);
        d.sink_active = in_flight || (ready && counts);
        // the armed spoof needs our GoodCRC on SOP', no Rd: inline only in the run's window, else only beside an Rd of ours
        d.spoof = pd::spoof_demand(g_st.sop_prime_hook != nullptr, inline_now(), iq().sopp_window(now), pd::rd_demand(d) || own_rd());
        const bool raw_crc = pd::crc_demand(d) && (inline_now() || g_st.lh || !downstream_now());   // a far sink heard: nothing of ours is sent
        g_st.crc_wanted = raw_crc;
        const bool sniff_eligible = g_st.active_cc != 0 && !inline_now() && g_st.rd_start && g_st.pin_rd == 0 &&
                                    (!reread_running() || reread().status().attaching);
        const bool forced_sniff = g_st.attach_sniff_forced && g_st.active_cc != 0 && !inline_now() && !reread_running() &&
                                  g_st.sop_prime_hook == nullptr && !g_st.attach_sniff_done &&
                                  !g_st.cable_this_attach && !g_st.caps_acked;
        const bool forced_hold = forced_sniff && static_cast<std::uint32_t>(now - g_st.attach_at_ms) < 1500u;
        const bool hr_hold = g_st.hr_sniff && g_st.active_cc != 0 && !inline_now() && g_st.sop_prime_hook == nullptr &&
                             !g_st.attach_sniff_done && !g_st.cable_this_attach && !g_st.caps_acked &&
                             static_cast<std::uint32_t>(now - g_st.attach_at_ms) < 2500u;
        const bool hold_crc = forced_hold || hr_hold ||
                              pd::attach_sniff_hold_crc(sniff_eligible, g_st.sop_prime_hook != nullptr, g_st.attach_sniff_done,
                                                        g_st.cable_this_attach, g_st.caps_acked, now, g_st.attach_at_ms);
        if (!hold_crc && !g_st.attach_sniff_done && !g_st.sop_prime_hook &&
            ((sniff_eligible && static_cast<std::uint32_t>(now - g_st.attach_at_ms) >= pd::kAttachSniffMs) ||
             (g_st.attach_sniff_forced &&
              (g_st.cable_this_attach || g_st.caps_acked || static_cast<std::uint32_t>(now - g_st.attach_at_ms) >= 1500u)) ||
             (g_st.hr_sniff &&
              (g_st.cable_this_attach || g_st.caps_acked || static_cast<std::uint32_t>(now - g_st.attach_at_ms) >= 2500u)))) {
            g_st.attach_sniff_done = true;
            g_st.attach_sniff_forced = false;
            g_st.hr_sniff = false;
        }
        // A hold that ends this tick turns Auto-CRC on: frames that landed in it are no one's to answer (see handle_frame).
        if ((g_st.sniff_hold || sink().reset_waits(now)) && !hold_crc && raw_crc && !g_st.crc_on) note_pre_ack_backlog(!g_st.sniff_hold);
        g_st.sniff_hold = hold_crc;
        // Inline the run's spoof window must close at once when it is over: the 300 ms linger would GoodCRC the charger's
        // and the device's frames and the questions would collide with it.
        if (inline_now() && g_st.sop_prime_hook != nullptr && !raw_crc) g_st.crc.reset();
        update_crc(raw_crc && !hold_crc, pd::rd_demand(d));
        // The TX choke point's input: the same demand that drives Auto-CRC (plus the explicit hard-reset tool).
        // transmit() refuses everything while this is false, so a passive K2 can never put a frame on CC.
        // A running inline interrogation may transmit too, without Auto-CRC (it is no part of the CRC demand).
        g_st.tx_allowed = (raw_crc && !hold_crc) || g_st.hr_tool_armed || iq_running();
#if K2_PDLIMIT
        g_st.tx_allowed = g_st.tx_allowed || (g_st.lim_on && lim().wants_tx());
#endif
        if (ready && !counts) contract_expired(now);
    }
    pd::TxMsg m;
    bool sent = false;
    if (!(sink().reset_waits(now) && list_coming(now)) && sink().take_tx(m)) {
        const bool tool_hr = m.hard_reset && g_st.hr_tool_armed;
        if (m.hard_reset) g_st.hr_tool_armed = false;   // the tool's one Hard Reset went out (or was refused)
        const bool tx_ok = transmit(m);
        const unsigned kind = m.header & 0x1F;
        g_st.hold_tx |= !g_st.tx_nack ? kHoldOther : kind == pd::kCtlSoftReset ? kHoldSrNack : kind == pd::kCtlGetSourceCap ? kHoldGscNack : kHoldOther;
        sink().set_stamp_us(g_st.tx_start_us);
        sink().on_tx_result(tx_ok, systick::millis());   // the send may have taken 40 ms: the repeat and the Accept timer run from its end
        if (tool_hr && tx_ok && !inline_now() && !g_st.sop_prime_hook) {
            g_st.cable_this_attach = false;
            g_st.attach_sniff_done = false;
            g_st.attach_sniff_forced = false;
            g_st.hr_sniff = true;
            g_st.attach_at_ms = now;
            g_st.caps_acked = false;
            g_st.crc.reset();
            g_st.crc_on = false;
            write_sw1();
        }
        sync_role();
        sent = true;
    } else if (g_st.vconn.take_tx(m, sink().rev())) {
        // A frame queued before the K2 knew it sat inline is dropped, never sent: inline only the run transmits.
        const bool ok = sole_sink() && transmit(m);
        K2LOG("[VCONN] TX type %u: %s\n", unsigned(m.header & 0x1F), !sole_sink() ? "dropped inline" : ok ? "GoodCRC" : "no GoodCRC");   // k2-plain: hot path
        vconn_mark();
        sent = sole_sink();
    }
    if (iq_running()) {   // the run keeps its own quiet gap and deadlines: ticked before the idle gate
        if (!inline_now()) iq().abort(pd::IqWhy::NotInline, now);
        iq().tick(now);
        if (!sent && iq().take_tx(m)) {
            const bool hr = m.hard_reset;
            const bool ok = transmit(m);
            if (!hr) iq().on_tx_result(ok, now);
            sent = true;
        }
    }
#if K2_PDLIMIT
    if (g_st.lim_on) {   // the limiter's forged list: only for a far sink's Request, quiet line with no unread RX frame
        lim().tick(now);
        if (!sent && !g_st.rx_nonempty && far_sink_seen() && lim().take_tx(m, now)) {
            transmit(m);   // both PHYs GoodCRC it and collide: the result means nothing, the charger's Accept is the proof
            sent = true;
        }
    }
#endif
    trace_sink();
    const pd::SinkState ss = sink().status().state;
    const bool sink_quiet = ss == pd::SinkState::Idle || ss == pd::SinkState::Ready || ss == pd::SinkState::Failed;
#if K2_HOST_REPORT
    g_st.lh_idle = g_st.lh && !sent && sink_quiet && line_idle(now);
#endif
    if (ident_running() && (!sink_quiet || !line_idle(now))) {   // [ID] probe: why Identify is not transmitting
        if (now - g_st.ident_blocked_log_ms >= 1000) {
            g_st.ident_blocked_log_ms = now;
            K2LOG("[ID] blocked: sink_quiet=%d rx_empty=%d quiet_ms=%u inline=%d step=%d\n", int(sink_quiet),
                        int(!g_st.rx_nonempty), unsigned(now - g_st.last_rx_ms), int(inline_now()), int(ident().status().step));
        }
    }
    // ticked before the idle gate so its deadline holds on a busy line; the log also when the last answer (RX) ended it
    if (probe_running() || g_st.probe_log_pending) {
        const bool idle = !sent && sink_quiet && line_idle(now);
        probe().tick(now, idle, sink().chain_active(now));
        const bool tx = idle && probe().take_tx(m);
        if (tx) {
            const bool ok = transmit(m);
            probe().on_tx_result(ok, systick::millis());   // after the send: the window of an attach question is short
        }
        if (!probe_running() && g_st.probe_log_pending) {
            g_st.probe_log_pending = false;
            const pd::ProbeStatus& ps = probe().status();
            K2LOG("[PROBE] done ok=%u skipped=%u\n", unsigned(ps.ok_mask), unsigned(ps.skipped_mask));
            log_asks(ps.asked);
        }
        if (tx) return;
    }
    if (reread_running() || g_st.reread_log_pending) {   // same shape as the probe: ticked before the idle gate
        const bool idle = !sent && sink_quiet && line_idle(now);
        reread().tick(now, idle, reread_link());
        const bool tx = idle && reread().take_tx(m);
        if (tx) {
            const bool ok = transmit(m) || g_st.tx_timed_out;   // a timeout may still have been delivered: wait for the answer
            reread().on_tx_result(ok, systick::millis());
        }
        if (tx) return;
    }
    // Identify's Chunk Request (the second chunk of EPR_Sink_Capabilities) goes in this pass: the partner stops waiting for it after
    // tChunkSenderResponse (24-30 ms), well inside the idle gap below.
    if (!sent && sink_quiet && !g_st.rx_nonempty && ident_running() && ident().chunk_due() && ident().take_tx(m)) {
        ident().on_tx_result(transmit(m), now);
        return;
    }
    if (sent || !sink_quiet || !line_idle(now)) return;

    // Not inside a vendor exchange (Sink::chain_active): a Get_Source_Cap of ours in the middle of it kills the chain; it stays armed.
    if (g_st.getcap_armed && std::int32_t(now - g_st.getcap_at) >= 0 && !sink().chain_active(now)) {
        g_st.getcap_armed = false;
        if (g_st.getcap_force || !g_st.engine.caps.valid) {  // forced, or nothing arrived by itself
            g_st.getcap_force = false;
            pd::TxMsg gc;
            gc.header = pd::make_header(pd::kCtlGetSourceCap, 0, sink().rev());
            K2LOG("[PD] No Source_Capabilities yet: sending Get_Source_Cap\n");
            transmit(gc);
            return;
        }
    }
    if (ident_running()) {
        // Inline, the SVIDs worth a Discover Modes are the sink's when it listed any; else the charger's.
        const pd::VdmInfo& iv = inline_now() && g_st.engine.sink_vdm.num_svids ? g_st.engine.sink_vdm : g_st.engine.vdm;
        std::array<std::uint16_t, pd::kMaxSvids> sv = iv.svids;
        ident().tick(now, true, {sv.data(), iv.num_svids});
        if (ident().take_tx(m)) ident().on_tx_result(transmit(m), now);
    }
}

inline bool int_n_asserted() {
#ifdef K2_HOST_PINS
    return true;   // host tests drive RX FIFO directly without toggling PB12
#else
    return !pins::fusb_int.read();
#endif
}

bool irq_pending() {
#ifdef K2_HOST_PINS
    return g_st.irq;
#else
    return g_st.irq || !pins::fusb_int.read();
#endif
}

void on_int_n() {
    g_st.rxstamp.edge(systick::micros());   // ISR-safe, one timestamp: all the ISR adds (the budget is checked in the gate's stack report)
    g_st.irq = true;
}

void new_source() { g_st.new_source = true; }

void clear_source() {
    g_st.engine.reset_source();
    g_st.new_source = true;
}

// The START wait loop blocks the main loop, so poll()'s 2 Hz scan never runs inside it. Without this the charger's Rp
// is noticed only after the wait, and the caps it sends meanwhile get no Request (Lenovo C135, hardware 2026-11-03:
// attach at the next scan, caps 27 ms later, Hard Reset 57 ms after those). One scan per call, ~25 ms of I2C.
void attach_scan() {
    if (g_st.retry_lock != emk_retry::Lock::Off) return;
    if (g_st.active_cc != 0 || g_st.cc_open || g_st.rd_hold.held(systick::millis())) return;
    detect_cc_orientation();
}

namespace detail {

// Nobody else owns the Rd of an idle / dark port: no boot pin, run start, active operation, debug Ra or forced line, and no
// sink downstream. The two idle-wake gates in poll() (the hold itself, the dark-attach release) share it. A charger-test run
// owns the line for its whole length (g_st.run_owner): its unit cycle drops its own Rd and the source's VBUS between units, and
// that gap looked like a sleeping port to the wake (bench 2026-11-10: every PD row "no PD after re-attach"). A tool that holds
// the link (identify, probe, re-read, trigger prep) owns it too: a dark moment inside its window is not a dark port.
bool idle_owner_free() {
    return g_st.pin_rd == 0 && !g_st.rd_start && !g_st.rd_op && !g_st.ra && g_st.force_cc == 0 && !downstream_now() && !g_st.run_owner && !g_st.listen.dropping() &&
           !ident_running() && !probe_running() && !reread_running() && !g_st.prep.active();
}

}  // namespace detail

namespace {
// A sample of the scan in flight that stands: COMP, and for an Rd-less one our Rd probe too.
static bool scan_saw_source() {
    for (unsigned i = 0; i < (g_st.scan_step - 1u) / 2u; i++) if (g_st.scan_samples[i].comp) return true;
    return false;
}

// The unattached scan, when pd::ScanPace says so; from poll() and, during long redraws, from scan_service(). It goes one
// step a call (cc_scan_step), and scan_continue() takes the next one as soon as its settle is over.
void scan_if_due() {
    const std::uint32_t now = systick::millis();
    // No scan while a lab listen holds Rd off for its detach: the wait is the point, and the scan's Rd-less measuring must not find an "attach".
    if (g_st.active_cc != 0 || g_st.cc_open || g_st.rd_hold.held(now) || g_st.idle_wake.reading(now) || g_st.listen.dropping()) {
        g_st.scan_step = 0;
        return;
    }
    if (g_st.scan_step == 0 ? !g_st.scan_pace.due(now) : std::uint16_t(now - g_st.scan_at) <= g_st.scan_wait) return;
    unsigned wait = cc_scan_step();
    // Once a line has read a source (not a floating net), the rest runs without a break: the charger sees the timing it did.
    while (wait != 0 && scan_saw_source()) { delay_ms(wait); wait = cc_scan_step(); }
    g_st.scan_wait = std::uint8_t(wait);
    g_st.scan_at = std::uint16_t(systick::millis());
    if (wait == 0) g_st.scan_pace.scanned(systick::millis());
}
}  // namespace

void poll() {
    if (g_st.retry_lock != emk_retry::Lock::Off) return;   // the cable-alone retry owns the chip (its CC levels show VCONN)
    boot_readback_service();
    if (!g_st.boot_notes_logged && g_st.readback_n == kBootReadbacks) {   // the 3 s readback closes the record
        g_st.boot_notes_logged = true;
        log_boot_notes();
    }
    // A detach gap nobody closed (the page was left, the run aborted): the path comes back by itself, Ra and switches, then the Rd the
    // owners of the line say (none for a run that is over).
    if (g_st.cmd_detached) cmd_detach_listen();
    else if (g_st.cc_open && static_cast<std::int32_t>(systick::millis() - g_st.cc_open_until) >= 0) {
        cc_open_close(true);
        apply_rd();
    }
    // The hold is over: Rd comes back whether or not the scan finds anything (unless a sink is inline).
    if (g_st.active_cc == 0 && !inline_now() && g_st.rd_hold.take_expiry(systick::millis())) wr(kSwitches0, idle_rd());
    // pattern slow-rp-wake, idle path (2026-11-10): the idle/no-source path holds our Rd on the one line that read the
    // standby signature open (pd::IdleWake) for kSlowWakeDwellMs at a time, so a sleeping source (the splitter's port,
    // VBUS 78 mV, "No source") is asked without any pin and its Rp - 1072 ms after the Rd, measured - lands on the next
    // scan. Only when nothing else owns the idle Rd: plain passive idle, no sink downstream, VBUS dark, no debug hold.
    if (g_st.active_cc == 0 && !g_st.cc_open && idle_owner_free() && !g_st.rd_hold.held(systick::millis()) && g_st.vbus_mv.get() < pd::kDarkVbusMv) {
        const std::uint8_t was = g_st.idle_wake.line();
        const std::uint32_t was_since = g_st.idle_wake.since();
        const std::uint8_t held = g_st.idle_wake.update(systick::millis(), rdseek().open_mv(1), rdseek().open_mv(2));
        // Two dwells on one line with no Rp: that pick is doubtful (a spike noted as the signature, a flipped cable). Rd comes
        // off for kIdleReadMs, the stale open readings are dropped, and the next stable pair decides again - the same line is
        // not re-armed for ever.
        if (g_st.idle_wake.take_reread()) {
            rdseek().invalidate_open();
            wr(kSwitches0, idle_rd());
            K2LOG("[FUSB302] Idle wake: no Rp on CC%u after %u dwells, Rd released for %u ms to re-read the open levels (now cc1=%d cc2=%d mV)\n",
                  unsigned(was), unsigned(pd::kIdleUnansweredDwells), unsigned(pd::kIdleReadMs), int(g_st.cc1_mv.get()), int(g_st.cc2_mv.get()));
        }
        // Each dwell is logged (the line alone changes rarely): the Rd reaches the chip now, not with the next scan, and the
        // SWITCHES0 readback and the live ADC levels show on the bench whether it did and what the held net did under it.
        else if (held != was || (held != 0 && g_st.idle_wake.since() != was_since)) {
            wr(kSwitches0, idle_rd());
            std::uint8_t back = 0;
            rd(kSwitches0, back);
            K2LOG("[FUSB302] Idle wake: Rd on CC%u for %u ms (open cc1=%d cc2=%d mV, now cc1=%d cc2=%d mV, sw0=0x%02X)\n",
                  unsigned(held), unsigned(pd::kSlowWakeDwellMs), int(rdseek().open_mv(1)), int(rdseek().open_mv(2)), int(g_st.cc1_mv.get()),
                  int(g_st.cc2_mv.get()), unsigned(back));
        }
    }
    // No scan inside the idle wake's Rd-release window either: Rd is off there, and the unrestricted scan would take the
    // board's 1.7 V CC2 net as an attach (the window is only kIdleReadMs; the next scan after it is held to the picked line).
    // Paced by pd::ScanPace: every kScanPeriodMs, or soon after a detach, a VBUS rise or a new Rd-window line (a source's
    // offers follow its Rp within a few hundred ms; the plain 2 Hz scan missed them, pd_scanpace.hpp).
    scan_if_due();
    if (g_st.listen.running()) listen_tick();

    // Detach rule: VBUS below 3.0 V for 1 s, or no Rp on the active line for 500 ms. BMC
    // bursts pull the line low for microseconds, which the 500 ms hold rides out.
    if (g_st.active_cc != 0) {
        g_st.scan_pace.attached();   // only edges seen while unattached may hurry the scan (a no-Rp detach below kicks anew)
        std::uint8_t status0 = 0;
        const bool got = rd(kStatus0, status0);
        if (got && (status0 & 3) > g_st.bc_max) g_st.bc_max = std::uint8_t(status0 & 3);
        if (got) sink().on_rp(std::uint8_t(status0 & 3), systick::millis());   // SinkTxOK / SinkTxNG for the sink's own messages
        if (got && status0 != (g_st.status0_x ^ 0xFFu)) { g_st.status0_x = std::uint8_t(status0 ^ 0xFFu); pdtrace::status0(status0); }
        const std::int32_t sink_mv = g_st.cc_sink_mv.get();
        const bool sink_ok = pd::sink_here(inline_now(), g_st.inline_load, sink_mv);
        // Only a known reading inside the sink band proves a sink is on the line; the sink-left timer
        // starts after that, never for a line that has not shown a sink since inline began.
        if (inline_now() && sink_mv >= 0 && pd::sink_present(sink_mv)) g_st.detach.sink_seen();
        // Our Rd on a line a Rd-less scan picked, and no Rp answers it: try the other line before the no-Rp rule gives up.
        // pattern slow-rp-wake: while the seek dwells on a standby-signature line (a sleeping source, its Rp measured
        // 1072 ms after the Rd), the 500 ms no-Rp detach must not fire inside that window - only the CC rule is held off.
        // The idle wake's window is the same: an attach that landed during an idle Rd hold on a standby-signature line,
        // and only until its Rp is seen (on_rp_seen ends it, like the seek's rp_seen).
        if (got && (status0 & kComp) != 0) g_st.idle_wake.on_rp_seen();
        if (g_st.cut.held() != 0 && g_st.vbus_mv.get() >= pd::kDetachVbusMv) {   // the port is up again: an ordinary attach
            K2LOG("[PD] VBUS back on the held CC%u (%d mV)\n", unsigned(g_st.cut.held()), int(g_st.vbus_mv.get()));
            g_st.cut.vbus_back();
        }
        // A dark attach (no VBUS, no PD for kDarkAttachMs) with the setting on is the sleeping port itself: the passive scan
        // latched its Rp but only an Rd of ours wakes it, and an attach keeps the idle path (the hold) off for good. Release it.
        // "No PD for N ms" counts from the attach or the last frame / unit reset, whichever is later: an attach long past whose
        // PD bookkeeping a unit cycle cleared is not a dark port the instant VBUS drops.
        const std::uint32_t now_ms = systick::millis();
        const bool rx_after_attach = std::int32_t(g_st.last_rx_ms - g_st.attach_ms) > 0 && std::int32_t(now_ms - g_st.last_rx_ms) >= 0;
        const std::uint32_t quiet_since = rx_after_attach ? g_st.last_rx_ms : g_st.attach_ms;
        if (idle_owner_free() && g_st.cut.held() == 0 &&   // a line held after a VBUS cut is proven, not a sleeping port
            g_st.idle_wake.dark_attach(systick::millis(), quiet_since, g_st.vbus_mv.get(), g_st.pd_traffic)) {
            K2LOG("[FUSB302] Detach: dark attach (VBUS %d mV, no PD for %u ms): the idle wake takes the line (cc=%d mV)\n",
                  int(g_st.vbus_mv.get()), unsigned(systick::millis() - quiet_since), int(g_st.cc_sink_mv.get()));
            detach_reset(status0);
        } else if (got && rdseek().update(systick::millis(), g_st.active_cc, rd_seek_wanted(), (status0 & kComp) != 0)) rd_seek_move();
        else if (got && g_st.linefb.update(now_ms, line_fallback_eligible(), (status0 & kComp) != 0, g_st.vbus_mv.get() < pd::kDarkVbusMv,
                                        line_fallback_other_rp()))
            line_fallback_move();
        else if (got && g_st.rxhunt.update(now_ms, rx_hunt_eligible(), g_st.pd_traffic, g_st.vbus_mv.get(), g_st.active_cc == 1 ? g_st.cc2_mv.get() : g_st.cc1_mv.get(),
                                         g_st.active_cc == 1 ? g_st.cc1_mv.get() : g_st.cc2_mv.get()))
            rx_hunt_move();
        else if (got && g_st.detach.update(systick::millis(), (g_st.iq_inited && iq().resetting()) ? -1 : g_st.vbus_mv.get(),   // an interrogation's reset drops VBUS on purpose
                                        (status0 & kComp) != 0 || rdseek().holding_slow(systick::millis(), g_st.active_cc) ||
                                            g_st.idle_wake.holding_slow(systick::millis(), g_st.active_cc, rdseek().open_mv(g_st.active_cc)),
                                        sink_ok) &&
                   !(g_st.detach.reason() == pd::DetachReason::Cc && try_other_line(now_ms))) {
            K2LOG("[FUSB302] Detach: %s (cc=%d mV, inline=%d)\n", pd::detach_reason_name(g_st.detach.reason()),
                         int(g_st.cc_sink_mv.get()), int(inline_now()));
            // No Rp on the line: it may have been the wrong one, or the partner is already back. Scan on the next poll, not up
            // to 500 ms later (pd_scanpace.hpp). A VBUS-low or dark detach leaves the Rp where it was: rescanning at once would
            // only latch it again sooner, so those keep the plain cadence.
            const bool no_rp = g_st.detach.reason() == pd::DetachReason::Cc;   // read first: detach_reset() clears the reason
            // pattern vbus-cut-rp-stays: VBUS went low with the Rp still on our Rd's line and no PD on this attach. The read comes
            // first too: detach_reset() drops the owners, the line and the PD flags.
            const bool vbus_cut = g_st.detach.reason() == pd::DetachReason::Vbus;
            const std::uint8_t cut_line = g_st.active_cc;
            const bool own = (g_st.rd_op || g_st.rd_start) && !downstream_now() && !g_st.ra && g_st.pin_rd == 0;
            const bool pd_seen = g_st.pd_seen_attach;
            detach_reset(status0);
            if (no_rp) g_st.scan_pace.kick();
            if (vbus_cut) g_st.cut.on_vbus_detach(now_ms, cut_line, (status0 & kComp) != 0, own, pd_seen);
        }
    }

    service();
}

// The FIFO is empty and the last caps were dropped as un-GoodCRC'd. When the chip did send a GoodCRC since Auto-CRC came on, it was for
// them (a resend would be in the FIFO by then, and is the newer copy): the source waits for a Request, and silence is its Hard Reset
// 24-30 ms later (acked-caps-without-request; Thunderbolt 3 dock, 2026-12-22: 1 of 20 attaches at 240 MHz, 5 of 20 at 120).
// true: look at the FIFO once more.
K2_COLD [[gnu::noinline]] static bool caps_acked_after_all() {
    if (g_st.sop_prime_hook != nullptr) {   // a spoof answers SOP': I_GCRCSENT does not say whose
        g_st.caps_late.valid = false;
        return false;
    }
    if (!g_st.gcrc_sent) {
        if (systick::millis() - g_st.caps_late_ms > kCapsLateMs) g_st.caps_late.valid = false;
        clear_irqs();
        return g_st.gcrc_sent;   // first seen after the empty look: a resend may have landed between the two
    }
    const HeldRx h = g_st.caps_late;
    g_st.caps_late.valid = false;
    const std::uint16_t header = std::uint16_t(h.pre[1] | (h.pre[2] << 8));
    K2LOG("[PD] the chip did send those caps a GoodCRC: answered\n");
    handle_frame(pd::Sop::Sop, header, {h.body.data(), ((header >> 12) & 7u) * 4u}, false);   // the watch had them already
    return false;
}

// Receive and answer: hard reset, FIFO drain, transmit engines. Cheap when idle (two register
// reads), so the main loop runs it every millisecond to meet tSenderResponse (~30 ms).
// The source's Hard Reset reached us (rx IRQ flag or one latched by an earlier read): the link restarts, every owner of it is
// told. Out of line and cold: it runs once per Hard Reset, never on the polling path.
K2_COLD [[gnu::noinline]] static void on_source_hard_reset() {
        pdtrace::reset(pdtrace::ResetKind::HardRx);
        // Inline either end may have sent it. With no source heard on this attach (a USB-A port sends no PD) it is not named the source's: a
        // PD sink that hears no offers sends one too.
        if (inline_now() && !g_st.src_seen_attach) K2LOG("[PD] t=%u Hard reset received, no PD source heard on this attach\n", unsigned(systick::millis()));
        else K2LOG("[PD] t=%u Hard reset received from the source\n", unsigned(systick::millis()));
        g_st.prep.abort();
        vconn_force_off(pd::VconnWhy::Abort);   // a hard reset ends the VCONN role (the source drops VBUS and every role)
        wr(kReset, kPdReset);
        flush_fifos();
        g_st.msg_id = 0;
        g_st.new_source = true;
        if (!inline_now()) g_st.detach.hard_reset(systick::millis());   // the source resets our link: its VBUS gap is no detach
        sink().on_hard_reset_rx(systick::millis());
        sync_role();
#if K2_HOST_REPORT
        if (g_st.lh) {   // the host's Hard Reset: both ends are back to their default roles (UFP)
            g_st.lh_dfp = false;
            write_sw1();
            g_st.lh->on_hard_reset(systick::millis());
        }
#endif
        ident().abort(pd::IdWhy::HardReset);
        probe().abort(pd::IdOut::Reset);
        reread().on_link_reset();   // an attach still waiting for its contract goes on: the sink re-requests after a hard reset
        iq().on_hard_reset(systick::millis());   // the charger's or the device's: a run sniffs the renegotiation and goes on
#if K2_PDLIMIT
        if (g_st.lim_on) lim().on_hard_reset(systick::millis());
#endif
}

// One pass: read, then send one message at most. `again`: the pass before left the answer to the source's list behind another answer.
// True = it did so now.
[[gnu::always_inline]] static inline bool service_pass(bool again) {
    if (g_st.retry_lock != emk_retry::Lock::Off) [[unlikely]] {   // the cable-alone retry steps here instead of the PD loop
        retry_service();
        return false;
    }
    pdtrace::service_called();
    // Legacy-only: a source that kept announcing during its give-up cycle refilled the caps; once it has
    // been quiet they are stale and would make the inline guard refuse every legacy trigger (PdContract).
    if (g_st.legacy_only && g_st.engine.caps.valid && pd_quiet_ms() >= link::kCapsStaleMs) g_st.engine.reset_source();
    // INT_N (EXTI12 falling edge or pin low) triggers an immediate drain; when quiet, poll every
    // kRxFallbackPollMs (8 ms, well inside tSenderResponse ~24-30 ms) so an unmasked edge is never missed.
    constexpr std::uint32_t kRxFallbackPollMs = 8;
    const std::uint32_t svc_now = systick::millis();
    const bool poll_due = again ||
                          g_st.irq ||
                          int_n_asserted() ||
                          g_st.rx_held.valid ||
                          g_st.caps_late.valid ||
                          g_st.hr_latched ||
                          g_st.rx_wait_on ||
                          g_st.ra ||
                          vconn_switch_on() ||
                          g_st.bus_guard.stepped ||
                          g_st.bus_guard.streak != 0 ||
                          static_cast<std::uint32_t>(svc_now - g_st.last_rx_poll_ms) >= kRxFallbackPollMs;
    if (poll_due) {
        g_st.last_rx_poll_ms = svc_now;
        for (int pass = 0; pass < 8; pass++) {
            g_st.irq = false;  // cleared first: an edge during this pass sets it again
            std::uint8_t ia = 0;  // a hard reset from the source shows up here, or was latched by an earlier clear_irqs() / transmit() read
            bool hard_reset = false;
            if (g_st.active_cc != 0) {
                if (rd_ia(ia) && (ia & kIntHardRst)) { hard_reset = true; pdtrace::irq(ia, 0, 0); }
                if (g_st.hr_latched) hard_reset = true;
            }
            g_st.hr_latched = false;
            if (hard_reset) on_source_hard_reset();

            g_st.rx_nonempty = false;
            bool deferred = false;   // a frame is still arriving: its INT_N edge (CRC good) or the next poll brings the next look
            bool rx_failed = false;  // I2C NACK on STATUS1/FIFO: do not treat as non-empty, poison quiet_since, trace poll_gap, or spin passes
            for (int pkt = 0; pkt < 4; pkt++) {
                // A frame transmit() took out of the FIFO comes first (rx_ack_peek), then the FIFO.
                const bool held = g_st.rx_held.valid;
                std::array<std::uint8_t, 3> pre;  // token, PD header
                std::array<std::uint8_t, 36> body;  // data objects + 4 CRC bytes
                const Rx rx = held ? Rx::Ok : rx_take(pre, body);
                if (rx == Rx::Fail) { rx_failed = true; break; }
                // The streak is the RX look's own (STATUS1, then the FIFO): a good read of another register does not end it.
                if (!held && g_st.bus_guard.ok()) bus_fast_again();
                if (rx == Rx::Empty) {
                    if (g_st.caps_late.valid && caps_acked_after_all()) [[unlikely]] continue;
                    break;
                }
                g_st.rx_nonempty = true;
                g_st.last_rx_ms = systick::millis();
                if (rx == Rx::Wait) { deferred = true; break; }
                std::uint32_t edge_us = 0;
                if (pkt == 0) {
                    if (g_st.rxstamp.take(edge_us) && rx == Rx::Ok) pdtrace::stamp_rx(edge_us);   // the INT_N edge, not this read (a dropped frame spends it)
                    pdtrace::poll_gap();
                }
                if (rx != Rx::Ok) { g_st.fresh_rx_ms = g_st.last_rx_ms; break; }   // dropped with the FIFO (rx_take traced it): it may have been anything
                if (held) {
                    pre = g_st.rx_held.pre;
                    body = g_st.rx_held.body;
                    g_st.rx_held.valid = false;
                }
                const std::uint16_t header = pre[1] | (pre[2] << 8);
                const unsigned num_do = (header >> 12) & 7;

                pdtrace::rx(pre[0], header, {body.data(), num_do * 4 + 4});
                if (num_do == 0 && !(header & 0x8000) && (header & 0x1F) == pd::kCtlSoftReset) pdtrace::reset(pdtrace::ResetKind::SoftRx);
                clear_irqs();
                // A Hard Reset caught by that read: this frame is the old link's (the Baseus sent it after a caps nobody
                // answered in time). Drop it; the next pass resets the engine and the FIFO.
                if (g_st.hr_latched) break;
                // Lab listen attach: the frame is in the trace; nothing acknowledges, answers or queues it (a PD frame still counts as the
                // source's traffic, so the Rd seek and the dark-attach rule leave the line alone).
                if (g_st.listen.running()) {
                    g_st.listen.frame();
                    g_st.pd_traffic = true;
                    continue;
                }

                sink().set_stamp_us(edge_us);   // consumed by the sink's on_message if this frame reaches it
                handle_frame(sop_from_token(pre[0]), header, {body.data(), num_do * 4});
                sink().set_stamp_us(0);
            }
            if (rx_failed) {
                if (g_st.bus_guard.fail(systick::millis())) bus_nack_recover();
                break;
            }
#ifndef K2_HOST_PINS
            // Clear stale INTERRUPT flags (e.g. I_CRC_CHK from an auto-consumed GoodCRC) so INT_N releases high.
            if (!g_st.rx_nonempty && !hard_reset && !deferred && !pins::fusb_int.read()) {
                std::uint8_t dummy = 0;
                rd_int(dummy);
            }
#endif
            if (!g_st.irq && (!g_st.rx_nonempty || deferred)) break;
        }
    }
    bool more = false;
    if (g_st.listen.running()) g_st.tx_allowed = false;   // the choke point stays shut: no sink engine runs, nothing is sent
    else if (g_st.active_cc != 0) {
        active_tick();
        more = sink().caps_request_in_slot();
    }
    else if (reread_running()) reread().tick(systick::millis(), false, reread_link());   // an attach whose source has not shown yet: its wait still ends
    if (g_st.iq_inited) iq_report();   // also after a detach ended a run
#if K2_PDLIMIT
    if (g_st.lim_on) lim_report();
#endif
    if (g_st.reread_log_pending || g_st.reread_owns_rd || g_st.reread_made_contract) reread_housekeeping(systick::millis());
    ident_result_gate(systick::millis());
    if (g_st.ident_wait || g_st.ident_was_running || g_st.ident_owns_rd) ident_service(systick::millis());
    trace_sink();
    return more;
}

// The list started the source's 24 ms: the Request that answers it does not wait for the main loop to come round, but RX is read first
// (a newer list or a Soft_Reset may have landed during the send). Any other Request waits. Three messages at most: two answers, the Request.
void service() {
    bool again = false;
    for (int n = 0; n < 3; n++) {
        again = service_pass(again);
        if (!again) return;
    }
}

// ---- active PD API ----

// A sink other than the K2 asked the source for power in this attach (a Request with the power-role bit clear: the
// K2 never hears its own TX). Cleared with the attach and with the detach (g_st.requests_base).
bool far_sink_seen() { return g_st.engine.contract.requests != g_st.requests_base; }

void sink_cc(std::int32_t cc1_mv, std::int32_t cc2_mv) {
    if (g_st.retry_lock != emk_retry::Lock::Off) return;   // levels under the cable retry's VCONN are not the port's (and the recheck would end it)
    g_st.cc1_mv.set(cc1_mv);   // kept for the attach scan's ADC cross-check (pd::rd_window_line) and its re-run on fresh levels
    g_st.cc2_mv.set(cc2_mv);
    if (g_st.ra) ra_wire_poll();   // ra-on-the-cable-cc, CC2: judged on levels read now, never on one stored before the attach
    // pattern slow-rp-wake: keep the OPEN level per line from before our Rd went on - the Rd seek reads it back to tell
    // a sleeping source's standby pull-up (~3.0-3.3 V open, collapsing under our Rd) from a coupled net. Under our Rd the
    // level is our own divider and says nothing, so nothing is noted while any Rd is presented. These levels also arrive
    // one tick late: the feed ignores the first kOpenSettleMs after any Rd change (the old Rd's tail) and takes a level
    // only when two samples agree (CC2's measurement-pulse spike is no standby signature).
    rdseek().feed_open(systick::millis(), (g_st.sw0 & (kPdwn1 | kPdwn2)) != 0, cc1_mv, cc2_mv);
    cc_window_recheck();   // fresh levels while attached with no PD decoded yet: re-run the Rd-window cross-check
    g_st.scan_pace.feed_window_line(pd::rd_window_line(cc1_mv, cc2_mv));   // a new live net kicks the unattached scan
    // The CC line closest to 1.5 V; the other one is the unused line of the cable.
    auto dist = [](std::int32_t v) { const std::int32_t d = v - pd::kSinkBandCenterMv; return d < 0 ? -d : d; };
    g_st.cc_sink_mv.set(dist(cc1_mv) <= dist(cc2_mv) ? cc1_mv : cc2_mv);
    // No verdict is drawn from a sink-band level while the K2 presents no Rd: a floating CC2 reads ~1.75 V on a USB-A port with
    // nothing plugged in (hardware 2026-11-15), so a level is never evidence of a sink behind the K2.
}

void scan_continue() {
    if (g_st.retry_lock == emk_retry::Lock::Owned && g_st.retry.owner == EmkRetry::Owner::Rescan) { rescan_run(false); return; }
    if (g_st.scan_step != 0 && g_st.retry_lock == emk_retry::Lock::Off) scan_if_due();
}
void scan_service(std::int32_t vbus_mv) {
    if (g_st.active_cc != 0 || g_st.retry_lock != emk_retry::Lock::Off) return;
    if (vbus_mv >= 0) g_st.scan_pace.feed_vbus(vbus_mv);
    scan_if_due();
}
void sink_vbus(std::int32_t mv) {
    g_st.vbus_mv.set(mv);
    g_st.scan_pace.feed_vbus(mv);   // VBUS rising through 3.5 V kicks the unattached scan
    sink().on_vbus(mv, systick::millis());
}
std::uint8_t active_cc() { return g_st.active_cc; }
std::uint8_t floating_cc() { return g_st.float_cc; }
void set_mi_sink_key(std::uint8_t k) { sink().set_mi_key(k); }
std::uint8_t mi_sink_key() { return sink().mi_key(); }

}  // namespace k2::fusb302

// EXTI lines 10..15 share this vector; only line 12 is enabled.
extern "C" void EXTI15_10_IRQHandler() {
#ifndef K2_HOST_PINS
    k2::reg::exti().PR = 1u << 12;
#endif
    k2::fusb302::on_int_n();
}
