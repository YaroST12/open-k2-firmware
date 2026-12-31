// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Cold setup, self-powered boot/pin, VCONN/SOP' e-marker scan, CC/Ra probes, logging, and lab/UI control paths for FUSB302.
// Compiled under COLD_SIZE_FLAGS (-Oz) by keeping hot-section markers out of this translation unit; hot/tick/ISR stay in fusb302.cpp.
#include "fusb302_internal.hpp"

#include <array>
#include <span>

#include "k2/core/log.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/crm.hpp"
#include "k2/drivers/i2c.hpp"
#include "k2/drivers/pin_mark.hpp"
#include "k2/drivers/pins.hpp"
#include "k2/drivers/regs.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/pd/emk_variant.hpp"
#include "k2/pd/pd_rescan.hpp"
#include "k2/pd/pd_survey.hpp"
#include "k2/pd/pdtrace.hpp"

namespace k2::fusb302 {

namespace {

using systick::delay_ms;
namespace phy = pd::phy;
using namespace pd::phy;
using namespace detail;

void exti_init() {
#ifndef K2_HOST_PINS
    reg::crm().APB2EN |= reg::Crm::APB2EN_AFIO | reg::Crm::APB2EN_GPIOB;
    pins::fusb_int.pull_up();
    auto& af = reg::afio();
    af.EXTICR[3] = (af.EXTICR[3] & ~(0xFu << 0)) | (1u << 0);  // line 12 = EXTICR4[3:0]: port B
    auto& ex = reg::exti();
    ex.RTSR &= ~(1u << 12);
    ex.FTSR |= 1u << 12;
    ex.PR = 1u << 12;
    ex.IMR |= 1u << 12;
    reg::nvic().ISER[1] = 1u << (40 - 32);
#endif
}

constexpr std::array<std::array<std::uint8_t, 14>, emk_variant::kAttempts> make_di_frames() {
    std::array<std::array<std::uint8_t, 14>, emk_variant::kAttempts> f{};
    for (std::size_t i = 0; i < f.size(); i++) f[i] = emk_variant::discover_identity_frame(emk_variant::kTable[i]);
    return f;
}
constexpr auto kDiFrames = make_di_frames();
constexpr std::size_t kNoAnswer = emk_variant::kAttempts;

using Try = emk_scan::Try;   // one query's end: the blocking scan and the stepped one (k2/pd/emk_scan.hpp) share it

// One Discover Identity in table row `attempt` with MessageID `id`; `count` adds a GoodCRC to the acknowledged variants.
Try send_identity(std::uint8_t sw0, std::size_t attempt, std::uint8_t id, bool attached, bool count) {
    const emk_variant::Variant var = emk_variant::kTable[attempt];
    flush_fifos();
    delay_ms(5);   // real ms; 2 nominal was ~5.6 real
    clear_irqs();
    if (attached && g_st.hr_latched) return Try::Abort;
    if (g_st.vconn_fault != pd::VconnFault::None) return Try::Abort;   // VCONN tripped (that read opened the switch): the read ends
    std::array<std::uint8_t, 14> di = kDiFrames[attempt];
    di[6] = std::uint8_t(di[6] | ((id & 7u) << 1));   // header bits 11..9
    const std::uint32_t acks0 = g_st.engine.cable_acks;
    fifo_write_tx(std::uint16_t(di[5] | (di[6] << 8)), {di.data() + 7, 4}, di);
    wr(kControl0, kTxStart);
    bool tx_seen = false, acked = false;

    for (int t = 0; t < 40; t++) {  // up to 80 ms for the answer
        delay_ms(2);
        std::uint8_t ia = 0;
        if ((!tx_seen || attached) && rd_ia(ia)) {
            if (ia & kIntHardRst) {
                g_st.hr_latched = true;
                if (attached) return Try::Abort;
            }
            if (!tx_seen && (ia & (kIntTxSent | kIntRetryFail))) {
                tx_seen = true;
                acked = (ia & kIntTxSent) != 0;
                if (acked && count && g_st.read_info.acks < 255) g_st.read_info.acks++;
                K2LOG("[EMK] sw0=0x%02X attempt %d (PD %d.0, SVDM %d.0): SOP' %s after %d ms\n", sw0, int(attempt),
                            var.spec_rev == 1 ? 2 : 3, int(var.svdm), acked ? K2_P("GoodCRC") : K2_P("RETRYFAIL (no GoodCRC)"), (t + 1) * 2);
            }
        }
        std::array<std::uint8_t, 3> pre;  // token, PD header
        std::array<std::uint8_t, 36> body;  // data objects + 4 CRC bytes
        const Rx rx = rx_take(pre, body);
        if (g_st.vconn_fault != pd::VconnFault::None) return Try::Abort;
        if (rx != Rx::Ok) continue;   // nothing, still arriving, or dropped
        const pd::Sop sop = sop_from_token(pre[0]);
        const std::uint16_t header = pre[1] | (pre[2] << 8);
        const unsigned num_do = (header >> 12) & 7;
        pdtrace::rx(pre[0], header, {body.data(), num_do * 4 + 4});
        K2LOG("[EMK] rx sop=%d type=%d num_do=%d\n", int(sop), int(header & 0x1F), int(num_do));
        if (sop == pd::Sop::Sop || num_do == 0) continue;  // our GoodCRC / the source: keep waiting
        g_st.engine.on_message(sop, header, {body.data(), num_do * 4}, g_st.active_cc);
        if (g_st.engine.cable.valid && g_st.engine.cable_acks != acks0) return Try::Answered;
    }
    if (acked)
        K2LOG("[EMK] sw0=0x%02X attempt %d (PD %d.0, SVDM %d.0): acked, no answer\n", sw0, int(attempt),
              var.spec_rev == 1 ? 2 : 3, int(var.svdm));
    return acked ? Try::Acked : Try::Silent;
}

std::size_t scan_orientation(std::uint8_t sw0, std::uint8_t sw1, bool pc13, bool attached) {
    cc_switches(pc13);
    wr(kPower, kPwrAll);
    wr(kSwitches0, sw0);
    wr(kSwitches1, sw1);
    delay_ms(100);  // VCONN must power up the cable's e-marker before it can answer (40 nominal was ~110-210 real ms)

    bool first_acked = false;
    for (std::size_t attempt = 0; attempt < emk_variant::kAttempts; attempt++) {
        const Try t = send_identity(sw0, attempt, 0, attached, true);
        if (t == Try::Abort) return kNoAnswer;
        if (attempt == 0) first_acked = t != Try::Silent;
        if (t != Try::Answered) continue;
        if (attempt == 0 || first_acked) return attempt;
        // A fallback answered on a line where the first row got no GoodCRC: re-ask it (fresh MessageID, else a retransmission).
        for (std::size_t k = 0; k < emk_variant::kFirstRetries; k++) {
            const Try up = send_identity(sw0, 0, g_st.scan_id, attached, false);
            g_st.scan_id = std::uint8_t((g_st.scan_id + 1) & 7u);
            if (up == Try::Answered) {
                K2LOG("[EMK] sw0=0x%02X attempt %d superseded: first variant answered on re-ask %d\n", sw0, int(attempt), int(k + 1));
                return 0;
            }
            if (up == Try::Abort) break;   // keep the fallback the cable already gave
        }
        return attempt;
    }
    return kNoAnswer;
}

void log_found_cable() {
    const pd::Emarker& e = g_st.engine.cable;
    K2LOG("[EMARK] E-Marker detected: VID=0x%04X (%s), PID=0x%04X\n", e.vid, e.vendor_str.c_str(), e.pid);
    K2LOG("[EMARK] Rating: %d.0A / %dV (%dW), Speed: %s\n", e.max_current_a, e.max_voltage_v,
                e.max_power_w, e.speed_str);
    K2LOG("[EMARK] Cable Type: %s, HW: v%d, FW: v%d, XID: 0x%08X\n", e.is_active ? K2_P("Active") : K2_P("Passive"),
                e.hw_rev, e.fw_rev, unsigned(e.xid));
    log_cable(e);
}

bool sniff_emarker() {
    if (g_st.engine.cable.valid) {
        K2LOG("[EMARK] Source attached: cable data captured from the source's own SOP' exchange\n");
        log_found_cable();
        return true;
    }
    K2LOG("[EMARK] Source attached: no VCONN injection (it would drop the charger), listening only\n");
    K2LOG("[EMARK] The source asks the cable once at attach: replug the charger end, or scan with the source removed\n");
    return false;
}

constexpr std::uint32_t kFullReplyMs = 32;

// One SOP'/SOP'' request of a cable session, cut at its waits so the blocking exchange and the stepped session share it: xch_send
// after the 5 ms FIFO flush, xch_look every 2 ms while it waits, xch_end once it is over.
std::uint16_t xch_send(const emk_learn::Request& req) {
    const unsigned n = req.n > emk_learn::kMaxObjs ? emk_learn::kMaxObjs : req.n;
    constexpr unsigned kMsgVdm = 0x0F;
    const bool pp = req.sop == cable_full::kSopDouble;
    const std::uint8_t msg_id = pp ? g_st.cable_id2 : g_st.cable_id;
    const std::uint16_t header = std::uint16_t(kMsgVdm | (unsigned(req.spec_rev & 3u) << 6) | (unsigned(msg_id & 7u) << 9) |
                                               (n << 12));
    std::array<std::uint8_t, 4 + 1 + 2 + 4 * emk_learn::kMaxObjs + 3> buf;
    unsigned len = 0;
    for (std::uint8_t b : pp ? std::array<std::uint8_t, 4>{0x12, 0x1B, 0x12, 0x1B} : std::array<std::uint8_t, 4>{0x12, 0x12, 0x1B, 0x1B})
        buf[len++] = b;   // SOP'' or SOP'
    buf[len++] = std::uint8_t(0x80 | (2 + 4 * n));
    buf[len++] = std::uint8_t(header);
    buf[len++] = std::uint8_t(header >> 8);
    const unsigned objs_at = len;
    for (unsigned i = 0; i < n; i++)
        for (unsigned k = 0; k < 4; k++) buf[len++] = std::uint8_t(req.w[i] >> (8 * k));
    buf[len++] = 0xFF;   // JAM_CRC
    buf[len++] = 0x14;   // EOP
    buf[len++] = 0xFE;   // TXOFF
    clear_irqs();
    fifo_write_tx(header, {buf.data() + objs_at, 4 * n}, {buf.data(), len});
    wr(kControl0, kTxStart);
    return header;
}

// One look at the request in flight; true = it is over (answered, RETRYFAIL or a VCONN trip).
bool xch_look(bool pp, bool& sent, bool& failed, emk_learn::Reply& rep) {
    std::uint8_t ia = 0;
    if (rd_ia(ia)) {
        if (ia & kIntHardRst) g_st.hr_latched = true;
        if (ia & kIntTxSent) sent = true;
        if (ia & kIntRetryFail) failed = true;
    }
    while (!failed && !rep.got) {
        std::array<std::uint8_t, 3> pre;
        std::array<std::uint8_t, 36> body;
        const Rx rx = rx_take(pre, body);
        if (rx == Rx::Bad) continue;   // dropped with the FIFO: look again
        if (rx != Rx::Ok) break;       // nothing, still arriving (the next 2 ms pass looks again), or unreadable
        const std::uint16_t h = std::uint16_t(pre[1] | (pre[2] << 8));
        const unsigned num_do = (h >> 12) & 7;
        pdtrace::rx(pre[0], h, {body.data(), num_do * 4 + 4});
        if (sop_from_token(pre[0]) != (pp ? pd::Sop::SopPP : pd::Sop::SopP)) continue;   // the plug answers on the SOP it was asked on
        if (num_do == 0 && (h & 0x1F) == pd::kCtlGoodCrc) { sent = true; continue; }
        rep.got = true;
        rep.header = h;
        rep.n = std::uint8_t(num_do);
        for (unsigned i = 0; i < num_do && i < rep.w.size(); i++)
            rep.w[i] = std::uint32_t(body[4 * i]) | (std::uint32_t(body[4 * i + 1]) << 8) |
                       (std::uint32_t(body[4 * i + 2]) << 16) | (std::uint32_t(body[4 * i + 3]) << 24);
    }
    return failed || rep.got || g_st.vconn_fault != pd::VconnFault::None;
}

bool xch_end(bool pp, std::uint16_t header, bool sent, bool failed, const emk_learn::Reply& rep) {
    std::uint8_t& msg_id = pp ? g_st.cable_id2 : g_st.cable_id;
    if (!failed) msg_id = (msg_id + 1) & 7;
    K2LOG("[EMK] cable tx sop%d hdr 0x%04X id %d: %s%s\n", pp ? 2 : 1, header, int((header >> 9) & 7),
                failed ? K2_P("RETRYFAIL (no GoodCRC)") : sent || rep.got ? K2_P("GoodCRC") : K2_P("no GoodCRC seen"),
                rep.got ? K2_P(", answered") : "");
    return !failed && g_st.vconn_fault == pd::VconnFault::None && (sent || rep.got);
}

bool cable_exchange_impl(const emk_learn::Request& req, emk_learn::Reply& rep, std::uint32_t timeout_ms) {
    rep = {};
    if (!g_st.cable_open) return false;
    const bool pp = req.sop == cable_full::kSopDouble;
    flush_fifos();
    delay_ms(5);   // real ms; 2 nominal was ~5.6 real
    const std::uint16_t header = xch_send(req);
    bool sent = false, failed = false;
    const std::uint32_t t0 = systick::millis();
    while (systick::millis() - t0 < timeout_ms && g_st.vconn_fault == pd::VconnFault::None) {
        delay_ms(2);
        if (xch_look(pp, sent, failed, rep)) break;
    }
    return xch_end(pp, header, sent, failed, rep);
}

// The wake-sniff's setup: Rd on the Rp line, passive (no Auto-CRC), FIFOs and IRQs clear. Returns the cable answer count to
// compare against.
std::uint32_t wake_setup(std::uint8_t rp_cc) {
    cc_switches(false);
    wr(kPower, kPwrAll);
    wr(kSwitches0, rp_cc == 1 ? std::uint8_t(kPdwn1 | kMeasCc1) : std::uint8_t(kPdwn2 | kMeasCc2));
    wr(kSwitches1, phy::sw1(rp_cc, false));
    wr(kControl1, kControl1Passive);
    flush_fifos();
    clear_irqs();
    return g_st.engine.cable_acks;
}

// One look of the wake-sniff at `now` (t0: its start): 1 = the cable answered the source, -1 = no Rp under the Rd in time
// (give up), 0 = nothing yet.
int wake_look(std::uint8_t rp_cc, std::uint32_t acks0, std::uint32_t t0, std::uint32_t now, bool& rp_seen) {
    if (!rp_seen) {
        std::uint8_t st0 = 0;
        if (rd(kStatus0, st0) && (st0 & 0x03) != 0) rp_seen = true;
        else if (now - t0 >= emk_attached::kWakeRpConfirmMs) {
            K2LOG("[EMK] wake-sniff: no Rp under Rd on CC%u, falling back\n", unsigned(rp_cc));
            return -1;
        }
    }
    std::array<std::uint8_t, 3> pre;
    std::array<std::uint8_t, 36> body;
    const Rx rx = rx_take(pre, body);
    if (rx != Rx::Ok) return 0;
    const pd::Sop sop = sop_from_token(pre[0]);
    const std::uint16_t header = std::uint16_t(pre[1] | (pre[2] << 8));
    const unsigned num_do = (header >> 12) & 7;
    pdtrace::rx(pre[0], header, {body.data(), num_do * 4 + 4});
    if (sop == pd::Sop::Sop || num_do == 0) return 0;
    g_st.engine.on_message(sop, header, {body.data(), num_do * 4}, rp_cc);
    if (!g_st.engine.cable.valid || g_st.engine.cable_acks == acks0) return 0;
    K2LOG("[EMK] wake-sniff: cable answered on CC%u after %u ms\n", unsigned(rp_cc), unsigned(systick::millis() - t0));
    return 1;
}

bool wake_sniff_emarker(std::uint8_t rp_cc) {
    const std::uint32_t acks0 = wake_setup(rp_cc);
    const std::uint32_t t0 = systick::millis();
    std::uint32_t usb_t = t0;
    bool rp_seen = false;
    while (systick::millis() - t0 < emk_attached::kWakeSniffMs) {
        delay_ms(2);
        const std::uint32_t now = systick::millis();
        if (now - usb_t >= 10) {
#ifndef K2_HOST_PINS
            usb::service();
#endif
            usb_t = now;
        }
        const int w = wake_look(rp_cc, acks0, t0, now, rp_seen);
        if (w != 0) return w > 0;
    }
    return false;
}

raprobe::Refusal rap_begin(const raprobe::Args& a, VbusFn vbus_mv, bool verdict);
void rap_verdict(raprobe::Refusal why, const raprobe::Result& res);

ScanPre scan_snapshot() {
    ScanPre pre{kPwrAll, 0, 0};
    std::uint8_t v;
    if (rd(kPower, v)) pre.power = v;
    if (rd(kSwitches0, v)) pre.sw0 = v;
    if (rd(kSwitches1, v)) pre.sw1 = v;
    return pre;
}

// The standalone VCONN boost: PB15 high, PC14/PC15 floated (Mode::Analog) so their 3.3 V push-pull drivers do not clamp the CC
// switch gates. True = on (the restore takes it back).
bool scan_boost(bool on) {
#ifndef K2_HOST_PINS
    if (on) {
        pins::sw_pb15.set();
        pins::sw_pb15.mode(reg::Mode::OutPp50);
        pins::cc2_switch.mode(reg::Mode::Analog);
        pins::cc1_switch.mode(reg::Mode::Analog);
    } else {
        pins::sw_pb15.clear();
        pins::sw_pb15.mode(reg::Mode::Analog);
        pins::cc2_switch.mode(reg::Mode::OutPp50);
        pins::cc1_switch.mode(reg::Mode::OutPp50);
    }
#endif
    return on;
}

// Every VCONN scan ends here: boost off, CC path, the snapshot, Auto-CRC as the link wants it, CONTROL1, FIFOs and IRQs.
void scan_restore(const ScanPre& pre, bool pb15_on, bool tx_was_allowed, bool found) {
    g_st.cable_read = false;
    g_st.tx_allowed = tx_was_allowed;
    if (pb15_on) scan_boost(false);
    cc_switches(false, cc_mask());
    wr(kPower, pre.power);
    wr(kSwitches0, pre.sw0);
    wr(kSwitches1, std::uint8_t((pre.sw1 & ~kAutoCrc) | (g_st.crc_on ? kAutoCrc : 0)));
    wr(kControl1, ctl1());
    flush_fifos();
    clear_irqs();
    g_st.detach.reset();
    std::uint8_t p = 0, a = 0, b = 0, c1 = 0;
    rd(kPower, p); rd(kSwitches0, a); rd(kSwitches1, b); rd(kControl1, c1);
    K2LOG("[EMK] restored POWER=0x%02X SW0=0x%02X SW1=0x%02X CTRL1=0x%02X found=%d\n", p, a, b, c1,
                int(found));
}

// The VCONN read's preamble: the refusals (false, logged), the snapshot, the plan, the CC path. The blocking read and the stepped
// one (cable_scan_start) both start here.
bool scan_begin(ScanPre& pre, emk_attached::Plan& plan, bool& tx_was_allowed) {
    g_st.read_info = {};
    if (cmd_detach_refuses()) return false;
    if (!emkra::vconn_switch_allowed(g_st.ra)) {
        K2LOG("[EMARK] Refused: the Ra mode is on (the chip's VCONN switch would fight the Ra on CC1)\n");
        return false;
    }
    if (inline_now()) {
        K2LOG("[EMARK] Refused: inline with a live sink; the VCONN/SOP' scan never runs inline\n");
        return false;
    }
    cc_open_close(false);   // a cable read owns the line: a detach gap in progress ends here (cc_switches would keep the path shut)
    g_st.vconn_fault = pd::VconnFault::None;   // this read's own trips only
    tx_was_allowed = g_st.tx_allowed;
    g_st.tx_allowed = true;
    g_st.engine.reset_cable();
    g_st.answered = {};
    g_st.cable_full = {};
    g_st.pull_down = raclass::PullDown::NotProbed;
    g_st.scanned_valid = false;
    pre = scan_snapshot();
    K2LOG("[EMARK] Scanning for E-Marker (Dual-orientation SOP')...\n");
    K2LOG("[EMK] snapshot POWER=0x%02X SW0=0x%02X SW1=0x%02X inline=%d active_cc=%d cable_acks=%u\n",
                pre.power, pre.sw0, pre.sw1, int(inline_now()), int(g_st.active_cc), unsigned(g_st.engine.cable_acks));
    std::uint8_t st0 = 0;
    const bool rd_up = (g_st.active_cc == 1 || g_st.active_cc == 2) &&
                       (pre.sw0 & (g_st.active_cc == 1 ? pd::phy::kPdwn1 : pd::phy::kPdwn2)) != 0;
    if (rd_up && !rd(kStatus0, st0)) st0 = 0;
    emk_attached::Facts facts;
    facts.active_cc = g_st.active_cc;
    facts.sw0 = pre.sw0;
    facts.vbus_mv = g_st.vbus_mv.get();
    facts.caps_valid = g_st.engine.caps.valid;
    facts.sink_busy = sink().status().state != pd::SinkState::Idle;
    plan = emk_attached::plan(emk_attached::attached(facts), g_st.active_cc);
    g_st.read_info = {plan.attached ? emk_attached::Mode::Attached : emk_attached::Mode::Alone, 0};
    if (rd_up)
        K2LOG("[EMK] scan mode %s: active_cc=%d vbus_mv=%d caps=%d sink=%d (diag vbus_ok=%d contract=%d)\n",
              emk_attached::mode_text(g_st.read_info.mode).data(), int(g_st.active_cc), int(g_st.vbus_mv.get()), int(g_st.engine.caps.valid),
              int(sink().status().state), int((st0 & ccprobe::kStatus0VbusOk) != 0), int(g_st.engine.contract.valid));
    cc_switches(plan.pc13);
    g_st.cable_read = true;
    return true;
}

// The VCONN rows are over: `row` of the orientation `orient` answered (kNoAnswer: none did). True = a cable answered.
bool scan_answer(std::uint8_t orient, std::size_t row) {
    g_st.read_info.fault = g_st.vconn_fault;
    g_st.answered = emk_variant::answered_from(orient, row);
    if (!g_st.answered.valid()) return false;
    K2LOG("[EMARK] Response on Orientation %s, %s\n", emk_variant::orientation_text(g_st.answered).c_str(),
          emk_variant::combo_text(g_st.answered).c_str());
    return true;
}

// The read's end: the cable session when the cable answered a scan, the restore, then the result (the alone miss's pull-down
// probe, the found cable's logs and keep).
bool scan_end(const ScanPre& pre, bool pb15_on, bool tx_was_allowed, bool found, bool sniffed, bool attached, CableBody body, void* ctx,
              bool step_probe) {
    if (found && !sniffed && body != nullptr) {
        g_st.cable_open = true;
        g_st.cable_id = g_st.scan_id;
        g_st.cable_id2 = 0;
        K2LOG("[EMK] cable session open\n");
        body(ctx);
        g_st.cable_open = false;
        K2LOG("[EMK] cable session closed\n");
    }
    scan_restore(pre, pb15_on, tx_was_allowed, found);

    if (!found) {
        K2LOG("[EMARK] No E-Marker detected / Standard 3A cable\n");
        if (attached) return false;
        if (step_probe) {   // the stepped read: the probe steps from service(), its verdict lands at its end (ra_probe_running)
            if (const raprobe::Refusal why = rap_begin(raprobe::Args{}, g_st.vbus_source, true); why != raprobe::Refusal::None)
                rap_verdict(why, g_st.retry.res());
            return false;
        }
        raprobe::Result res;
        rap_verdict(ra_probe(raprobe::Args{}, g_st.vbus_source, res), res);
        return false;
    }
    log_found_cable();
    if (!inline_now()) { g_st.scanned_cable = pd::cable_limits(g_st.engine.cable); g_st.scanned_valid = true; emark_keep_take(g_st.scanned_cable, g_st.active_cc != 0); }
    return true;
}

bool read_emarker_impl(bool confirmed, pd::EmarkerMode mode, CableBody body, void* ctx) {
    if (mode == pd::EmarkerMode::Sniff) return sniff_emarker();
    (void)confirmed;
    ScanPre pre;
    emk_attached::Plan plan;
    bool tx_was_allowed = false;
    if (!scan_begin(pre, plan, tx_was_allowed)) return false;

    bool found = false;
    bool sniffed = false;
    bool pb15_on = false;
    if (!plan.attached) {
        const std::uint8_t rp_cc = emk_attached::wake_rp_line(g_st.cc1_mv.get(), g_st.cc2_mv.get(), g_st.active_cc);
        if (rp_cc != 0) {
            sniffed = wake_sniff_emarker(rp_cc);
            if (sniffed) {
                found = true;
                g_st.read_info = {emk_attached::Mode::Attached, 0};
            } else {
                wr(kSwitches0, 0);
                delay_ms(50);   // real ms; 20 nominal was ~54-106 real
            }
        }
    }
    if (!found) {
        if (!plan.attached) pb15_on = scan_boost(true);   // standalone only: on an attached read the boost changed nothing (board.hpp, 2026-12-07)
        std::size_t row = kNoAnswer;
        g_st.scan_id = 1;   // every scan request goes out as MessageID 0
        std::uint8_t orient = 0;
        for (std::uint8_t i = 0; i < plan.count && row == kNoAnswer && g_st.vconn_fault == pd::VconnFault::None; i++) {
            row = scan_orientation(plan.steps[i].sw0, plan.steps[i].sw1, plan.pc13, plan.attached);
            orient = plan.steps[i].orientation;
        }
        found = scan_answer(orient, row);
    }
    return scan_end(pre, pb15_on, tx_was_allowed, found, sniffed, plan.attached, body, ctx, false);
}

bool probe_pin_level(const pins::Pin &p) {
#ifdef K2_HOST_PINS
    return p.read();
#else
    return (reg::gpio(p.port).ODR & p.mask()) != 0;
#endif
}
unsigned probe_pin_mode(const pins::Pin &p) {
#ifdef K2_HOST_PINS
    (void)p;
    return unsigned(reg::Mode::OutPp50);
#else
    const reg::R32 &cr = p.n < 8 ? reg::gpio(p.port).CRL : reg::gpio(p.port).CRH;
    return (cr >> ((p.n & 7u) * 4u)) & 0xFu;
#endif
}
std::uint8_t probe_levels() {
    return std::uint8_t((probe_pin_level(pins::cc_vconn_gnd) ? 1 : 0) | (probe_pin_level(pins::cc1_switch) ? 2 : 0) |
                        (probe_pin_level(pins::cc2_switch) ? 4 : 0));
}
std::uint16_t probe_modes() {
    return std::uint16_t(probe_pin_mode(pins::cc_vconn_gnd) | probe_pin_mode(pins::cc1_switch) << 4 |
                         probe_pin_mode(pins::cc2_switch) << 8);
}
void probe_set_levels(std::uint8_t v) {
    pins::cc_vconn_gnd.write(v & 1);
    pins::cc1_switch.write((v >> 1) & 1);
    pins::cc2_switch.write((v >> 2) & 1);
}
void probe_set_modes(std::uint16_t m) {
    pins::cc_vconn_gnd.mode(reg::Mode((m >> 0) & 0xF));
    pins::cc1_switch.mode(reg::Mode((m >> 4) & 0xF));
    pins::cc2_switch.mode(reg::Mode((m >> 8) & 0xF));
}

// ---- the pull-down probe (k2/pd/ra_probe.hpp) in steps: owner Probe of the retry's lock ----
constexpr std::uint32_t kPresenceTailMs = 80;   // the averaged CC levels (15 ms ring, refreshed ~20 ms) hold no VCONN phase after it
// Each step is a few register reads and at most one phase change, from service() (a stepped read) or ra_probe()'s loop. The
// lock keeps poll()/service() aside and any other chip access ends it first (put back, unclear), as the stepped scan.
using PrOwner = EmkRetry::Owner;

void rap_note_vbus(std::int32_t v) {
    if (v < 0) return;
    raprobe::Result& res = g_st.retry.res();
    const std::uint16_t u = std::uint16_t(v > 0xFFFE ? 0xFFFE : v);
    if (res.vbus_max_mv == raprobe::kNoRaw || u > res.vbus_max_mv) res.vbus_max_mv = u;
}

bool rap_source_on_line(std::uint16_t r1, std::uint16_t r2) {
    return r1 == raprobe::kNoRaw || r2 == raprobe::kNoRaw || raprobe::source_level(raprobe::raw_to_mv(r1), raprobe::raw_to_mv(r2));
}

void rap_release() {
    const raprobe::Result& res = g_st.retry.res();
    wr(kSwitches0, res.sw0);
    probe_set_levels(res.pc);
}

void rap_phase(std::uint8_t phase, std::uint32_t now_us) {
    EmkRetry& r = g_st.retry;
    const raprobe::Result& res = r.res();
    if (phase != raprobe::kPhaseIdle) {
        probe_set_levels(raprobe::phase_pc(phase, res.pc, res.vconn_pc));
        wr(kSwitches0, raprobe::phase_sw0(phase, res.sw0));
    }
    r.pphase = phase;
    r.psample = 0;
    r.settling = false;
    r.p_t0 = r.p_checked = now_us;
}

// The put-back, read back (twice at most).
void rap_verify() {
    raprobe::Result& res = g_st.retry.res();
    for (int attempt = 0; attempt < 2; attempt++) {
        rap_release();
        std::uint8_t b0 = 0xFF, b1 = 0xFF;
        if (rd(kSwitches0, b0) && rd(kSwitches1, b1) && b0 == res.sw0 && b1 == res.sw1 && probe_levels() == res.pc) {
            res.flags |= raprobe::kFlagRestored;
            break;
        }
    }
}

// The end: the put-back checked unless nothing was driven, the lock free, the alone miss's verdict.
void rap_end(bool verify) {
    EmkRetry& r = g_st.retry;
    g_st.retry_lock = emk_retry::Lock::Off;
    if (verify) rap_verify();
    if (r.verdict) rap_verdict(raprobe::Refusal(r.res().refusal), r.res());
}

void rap_abort() {
    EmkRetry& r = g_st.retry;
    raprobe::Result& res = r.res();
    rap_release();
    res.flags |= raprobe::kFlagAborted;
    if (r.pphase == raprobe::kPhaseIdle && !r.settling) {   // VBUS rose before any VCONN: a refusal, as the blocking probe gave
        res.refusal = std::uint8_t(raprobe::Refusal::VbusHigh);
        rap_end(false);
        return;
    }
    rap_end(true);
}

// One step: the abort checks of every wait (VBUS, a VCONN trip), then the sample or the phase change that is due.
void rap_service() {
    EmkRetry& r = g_st.retry;
    raprobe::Result& res = r.res();
    const std::uint32_t now = systick::micros();
    if (r.pphase == raprobe::kPhases) {   // the presence pulse's tail: the averaged CC levels lose the VCONN phases
        if (now - r.p_t0 >= kPresenceTailMs * 1000u) rap_end(false);
        return;
    }
    std::uint8_t st = 0, ia = 0;
    if (vconn_switch_on()) rd_ia(ia);   // service() reads INTERRUPTA only while attached: catch a latched VCONN trip here
    bool up = (rd(kStatus0, st) && raprobe::vbus_abort(-1, st)) || g_st.vconn_fault != pd::VconnFault::None;
    if (!up && r.vbus && now - r.p_checked >= 5000) {
        r.p_checked = now;
        const std::int32_t v = r.vbus();
        rap_note_vbus(v);
        up = raprobe::vbus_abort(v, 0);
    }
    if (up) { rap_abort(); return; }
    const std::uint32_t el = now - r.p_t0;
    if (r.settling) {
        if (el < raprobe::kSettleMs * 1000u) return;
        std::uint16_t r1 = 0, r2 = 0;
        if (!adc::latest_cc(r1, r2) || rap_source_on_line(r1, r2)) {
            res.flags |= raprobe::kFlagAborted;
            rap_end(true);
            return;
        }
        rap_phase(raprobe::kPhaseVconn2, now);
        return;
    }
    if (el < raprobe::kSampleMs[r.psample] * 1000u) return;
    raprobe::Sample& smp = res.s[raprobe::sample_index(r.pphase, r.psample)];
    std::uint16_t r1 = 0, r2 = 0;
    if (adc::latest_cc(r1, r2)) { smp.cc1_raw = r1; smp.cc2_raw = r2; }
    res.n++;
    if (++r.psample < raprobe::kSamplesPerPhase) return;
    if (r.pphase == raprobe::kPhaseIdle) {
        if (rap_source_on_line(smp.cc1_raw, smp.cc2_raw)) {   // an Rp-like level: no VCONN on it
            res.refusal = std::uint8_t(raprobe::Refusal::SourceLevel);
            rap_end(false);
            return;
        }
        rap_phase(raprobe::kPhaseVconn1, now);
    } else if (r.pphase == raprobe::kPhaseVconn1) {
        rap_release();
        r.settling = true;
        r.p_t0 = now;
    } else {
        rap_release();
        if (!r.tail) { rap_end(true); return; }
        rap_verify();
        r.pphase = raprobe::kPhases;
        r.p_t0 = now;
    }
}

raprobe::Refusal rap_begin(const raprobe::Args& a, VbusFn vbus_mv, bool verdict) {
    std::uint8_t sw0 = 0, sw1 = 0, st0 = 0;
    const bool bus = rd(kSwitches0, sw0) && rd(kSwitches1, sw1) && rd(kStatus0, st0);   // ends any other lock holder first
    EmkRetry& r = g_st.retry;
    r = {};
    raprobe::Result& out = *::new (static_cast<void*>(r.res_raw)) raprobe::Result{};
    const auto refuse = [&](raprobe::Refusal why) {
        out.refusal = std::uint8_t(why);
        return why;
    };
    if (!bus) return refuse(raprobe::Refusal::Bus);
    raprobe::Ctx c;
    c.inline_sink = g_st.is_inline;
    const pd::SinkState ss = sink().status().state;
    c.contract = ss != pd::SinkState::Idle && ss != pd::SinkState::Failed;
    c.rd = g_st.rd_op || g_st.rd_start || g_st.pin_rd != 0 || (sw0 & (kPdwn1 | kPdwn2)) != 0;
    c.ra_mode = g_st.ra;
    c.engine_running = ident_running() || probe_running() || reread_running() || g_st.prep.active();
    c.vconn_on = g_st.vconn_applied || g_st.vconn.state() != pd::VconnState::Off;
    c.vbus_flag = (st0 & raprobe::kStatus0VbusOk) != 0;
    c.vbus_mv = vbus_mv ? vbus_mv() : -1;
    if (const raprobe::Refusal why = raprobe::refusal(c); why != raprobe::Refusal::None) return refuse(why);

    out.sw0 = sw0;
    out.sw1 = sw1;
    out.pc = probe_levels();
    g_st.vconn_fault = pd::VconnFault::None;
    out.vconn_pc = std::uint8_t(a.vconn_pc & 6u);
    rap_note_vbus(c.vbus_mv);
    r.owner = PrOwner::Probe;
    r.vbus = vbus_mv;
    r.verdict = verdict;
    rap_phase(raprobe::kPhaseIdle, systick::micros());
    g_st.retry_lock = emk_retry::Lock::Owned;
    return raprobe::Refusal::None;
}

void rap_verdict(raprobe::Refusal why, const raprobe::Result& res) {
    g_st.pull_down = raclass::classify(res);
    if (why != raprobe::Refusal::None)
        K2LOG("[EMK] pull-down probe: refused reason=%u verdict=%s\n", unsigned(why), raclass::name(g_st.pull_down));
    else
        K2LOG("[EMK] pull-down probe: verdict=%s n=%u flags=%u\n", raclass::name(g_st.pull_down), unsigned(res.n), unsigned(res.flags));
}

// Starts Identify on the partner the K2 sinks from, with what marks it dual-role before it is asked anything.
void ident_begin(std::uint32_t now) {
    g_st.ident_identity = {};
    g_st.ident_ext = {};
    g_st.ident_svids = {};
    g_st.ident_num_svids = 0;
    const pd::SourceCaps& c = g_st.engine.caps;
    ident().start(c.valid ? c.spec_rev : 2, now, g_st.drp_seen, c.valid && c.num_pdos ? c.pdos[0].raw : 0);
}

}  // namespace

// ---- the cable reading across the K2's own re-attaches (pd::EmarkKeep) ----
static void emark_keep_log(pd::EmarkKeep::Drop d) {
    using D = pd::EmarkKeep::Drop;
    if (d == D::None) return;
    const char* why = d == D::Detach ? K2_P("detach the K2 did not make") : d == D::Bound ? K2_P("re-attach too late")
                    : d == D::Inline ? K2_P("inline") : d == D::Differs ? K2_P("new read differs") : K2_P("new plug");
    K2LOG("[EMARK] reading dropped: %s\n", why);
}
void detail::emark_keep_take(const pd::CableLimits& c, bool attached) {
    if (!c.observed) return;
    emark_keep_log(g_st.emark_keep.take(c.max_mv, c.max_ma, attached, systick::millis()));
}
void detail::emark_keep_k2_off() { g_st.emark_keep.k2_off(systick::millis()); }
void detail::emark_keep_detach() { emark_keep_log(g_st.emark_keep.on_detach(systick::millis(), inline_now())); }
void detail::emark_keep_attach(bool seek_move) {
    const std::uint32_t now = systick::millis();
    if (seek_move) g_st.emark_keep.k2_off(now);   // the K2 moved its own Rd to the other line: the same plug
    const std::uint32_t age = g_st.emark_keep.age(now);
    pd::EmarkKeep::Drop why = pd::EmarkKeep::Drop::None;
    if (!g_st.emark_keep.on_attach(now, inline_now(), why)) { emark_keep_log(why); return; }
    if (g_st.physical_session == g_st.session.id() && g_st.physical_valid) return;
    g_st.physical_cable = {g_st.emark_keep.mv(), g_st.emark_keep.ma(), true};
    g_st.physical_valid = true;
    g_st.physical_session = g_st.session.id();
    K2LOG("[EMARK] kept across K2 re-attach: %u mV %u mA, %u ms\n", unsigned(g_st.physical_cable.max_mv), unsigned(g_st.physical_cable.max_ma), unsigned(age));
}

void self_power_early(bootmode::Mode mode, bool warm) {
    bus_check();   // before the first chip access of this boot
#ifndef K2_HOST_PINS
    reg::crm().APB2EN |= reg::Crm::APB2EN_GPIOC;
#endif
    for (const auto& p : {pins::cc_vconn_gnd, pins::cc1_switch, pins::cc2_switch}) p.mode(reg::Mode::OutPp50);
    g_st.mark_read = mode == bootmode::Mode::Plain && warm;
    const std::uint16_t mark = g_st.mark_read ? pinmark::read() : std::uint16_t(0);
    g_st.mark_raw = mark;
    g_st.pin_rd = bootmode::initial_rd(mode, warm, mark) & (kPdwn1 | kPdwn2);
    g_st.initial_pin_rd = g_st.pin_rd;
    g_st.pin_moved = false;
    g_st.lab_pin = false;
    g_st.rd_inherited = mode == bootmode::Mode::Plain && g_st.pin_rd != 0;
    set_boot_pin(g_st.pin_rd);
    wr(kSwitches0, g_st.pin_rd);
    set_cc_mask(bootmode::cc_mask(mode));
    cc_switches(false, cc_mask());
}

void self_power_early_ra() {
    if (g_st.pin_rd != kPdwn2) return;
    g_st.ra_early = true;
    pins::cc_vconn_gnd.write(true);
    boot_note(1, std::uint8_t((cc_mask() & 3) | 4));
}

void self_power_drop() {
    g_st.rd_inherited = false;
    set_boot_pin(0);
    self_power_leave();
    g_st.ra_early = false;
    if (!g_st.ra) pins::cc_vconn_gnd.write(g_st.vconn_applied);
    apply_rd();
}

bool rd_inherited() { return g_st.rd_inherited && g_st.pin_rd != 0; }

BootRecord boot_record() {
    return {g_st.initial_pin_rd, g_st.pin_rd, g_st.boot_pin_rd, g_st.rd_inherited, g_st.pin_moved, g_st.mark_read, g_st.mark_raw};
}

unsigned boot_note_count() { return g_st.boot_note_n + g_st.readback_n; }

BootNote boot_note_at(unsigned i) {
    if (i < g_st.boot_note_n) return g_st.boot_notes[i];
    i -= g_st.boot_note_n;
    return i < g_st.readback_n ? g_st.readbacks[i] : BootNote{};
}

void boot_readback_service() {
    if (g_st.readback_n >= kBootReadbacks) return;
    const std::uint32_t t = systick::millis();
    if (t < kReadbackAtMs[g_st.readback_n]) return;
    std::uint8_t v = 0;
    if (!rd(kSwitches0, v)) v = 0xFF;
    g_st.readbacks[g_st.readback_n++] = {std::uint16_t(t), 2, v};
}

void self_power_release() {
    if (!g_st.rd_inherited) return;
    g_st.rd_inherited = false;
    set_boot_pin(0);
    self_power_leave();
}

bool self_power_move(std::uint8_t line) {
    if (g_st.pin_moved || g_st.pin_rd == 0 || (line != 1 && line != 2)) return false;
    const std::uint8_t bit = line == 1 ? kPdwn1 : kPdwn2;
    if (g_st.pin_rd == bit) return false;
    g_st.pin_moved = true;
    g_st.pin_rd = bit;
    set_boot_pin(bit);
    if (g_st.active_cc == 0) wr(kSwitches0, g_st.pin_rd);
    return true;
}

void self_power_leave() {
    if (g_st.pin_rd == 0) return;
    g_st.pin_rd = 0;
    if (g_st.active_cc == 0) wr(kSwitches0, 0);
}

void self_power_restore() {
    if (g_st.boot_pin_rd == 0 || g_st.pin_rd == g_st.boot_pin_rd) return;
    g_st.pin_rd = g_st.boot_pin_rd;
    if (g_st.active_cc == 0) wr(kSwitches0, g_st.pin_rd);
}

bool self_powered() { return g_st.pin_rd != 0; }
std::uint8_t pin_rd() { return g_st.pin_rd; }
LineTrial line_trial() {
    LineTrial t;
    t.moves = g_st.linefb.moves();
    t.live = g_st.active_cc != 0 && g_st.linefb.live(systick::millis());
    t.line = t.live ? g_st.active_cc : 0;
    t.cut = g_st.active_cc != 0 && (g_st.sw0 & (kPdwn1 | kPdwn2)) != 0 ? g_st.cut.held() : 0;   // "Rd held": only with an Rd on
    return t;
}

bool debug_pin(std::uint8_t line) {
    if (line > 2 || inline_now() || cmd_detach_refuses()) return false;
    if (line == 0) {
        g_st.lab_pin = false;
        g_st.rd_inherited = false;
        set_boot_pin(0);
        self_power_leave();
        K2LOG("[PIN] released\n");
        return true;
    }
    const std::uint8_t bit = line == 1 ? kPdwn1 : kPdwn2;
    g_st.pin_moved = false;
    g_st.pin_rd = bit;
    g_st.rd_inherited = true;
    g_st.lab_pin = true;
    set_boot_pin(bit);
    if (g_st.active_cc == 0) wr(kSwitches0, g_st.pin_rd);
    K2LOG("[PIN] Rd pinned on CC%u (mark written)\n", unsigned(line));
    return true;
}

bool init() {
    pdtrace::init();
    g_st.engine.reset();
    g_st.physical_valid = false;
    g_st.physical_session = 0;
    g_st.emark_keep = {};
    g_st.read_info = {};
    g_st.pull_down = raclass::PullDown::NotProbed;
    sink().bind(&g_st.engine.caps);
    sink().bind_epr_info(&g_st.engine.epr_info);
    sink().bind_readout(&g_st.engine.asked);
    g_st.msg_id = 0;
    g_st.rd_op = false;
    rdseek().clear();
    rdseek().rd_changed(systick::millis());
    g_st.idle_wake.reset();
    g_st.run_owner = false;
    g_st.wake_attach = false;
    g_st.attach_sniff_done = false;
    g_st.attach_sniff_forced = false;
    g_st.hr_sniff = false;
    g_st.cable_this_attach = false;
    g_st.hr_tool_armed = false;
    g_st.attach_at_ms = 0;
    g_st.caps_acked = false;
    g_st.ident_wait = false;
    g_st.ident_alone = false;
    g_st.ident_owns_rd = false;
    g_st.ident_was_running = false;
    g_st.ident_result_valid = false;
    g_st.ident_alone_hold = false;
    g_st.ident_session = 0;
    g_st.ident_num_svids = 0;
    g_st.cc_open = false;   // a boot starts with the path as cc_switches below says

#ifndef K2_HOST_PINS
    reg::crm().APB2EN |= reg::Crm::APB2EN_GPIOC;
#endif
    for (const auto& p : {pins::cc_vconn_gnd, pins::cc1_switch, pins::cc2_switch}) p.mode(reg::Mode::OutPp50);
    // On a plain boot (g_st.pin_rd == 0), open PC14/PC15 before SW_RES so the chip's power-on default
    // SWITCHES0 = 0x03 (Rd on both CC lines) cannot reach the live CC bus during the reset window.
    // Pinned / comeback boots use PD_RESET only and keep the switches closed throughout.
    cc_switches(false, g_st.pin_rd != 0 ? cc_mask() : std::uint8_t(0));

    bus_check();   // a no-op after self_power_early() ran it
    if (!rd(kDeviceId, g_st.device_id)) {
        K2LOG("[FUSB302] ERROR: Failed to read DEVICE_ID\n");
        if (g_st.pin_rd == 0) cc_switches(false, cc_mask());
        return false;
    }
    K2LOG("[FUSB302] Detected ID: 0x%02X (version 0x%X, rev 0x%X)\n", g_st.device_id,
                (g_st.device_id >> 4) & 0xF, g_st.device_id & 0xF);

    wr(kReset, g_st.pin_rd != 0 ? kPdReset : kSwReset);
    wr(kSwitches0, g_st.pin_rd);
    if (g_st.pin_rd == 0) cc_switches(false, cc_mask());
    K2LOG("[FUSB302] Hardware CC switches enabled (mask %d)\n", cc_mask());
    delay_ms(25);   // real ms; 10 nominal was ~27 real
    g_st.active_cc = 0;
    configure_passive();
    flush_fifos();
    detect_cc_orientation();
    exti_init();
    g_st.irq = true;
    return true;
}

void park() { wr(kReset, kSwReset); }

void legacy_only(bool on) {
    if (on == g_st.legacy_only) return;
    g_st.legacy_only = on;
    if (!on) return;
    rescan_finish();
    K2LOG("[PD] Legacy-only: dropping PD (CC open), sink policy off\n");
    g_st.prep.abort();
    sink().detach();
    if (!inline_now()) {
        pins::cc1_switch.clear();
        pins::cc2_switch.clear();
        delay_ms(300);
        cc_switches(false, cc_mask());
    }
    g_st.detach.reset();
    g_st.engine.reset_source();
    g_st.new_source = true;
    g_st.pd_traffic = false;
    g_st.last_rx_ms = systick::millis();
}

std::uint32_t pd_quiet_ms() { return std::uint32_t(systick::millis() - g_st.last_rx_ms); }
std::uint32_t pd_fresh_ms() { return std::uint32_t(systick::millis() - g_st.fresh_rx_ms); }

namespace detail {
// The rescan's plan from where it stands: one pass takes the ops that are due, `wait` takes them all. The strict > keeps a delay at least
// its length whatever the tick's phase.
void rescan_run(bool wait) {
    auto& r = g_st.retry;
    g_st.retry_lock = emk_retry::Lock::InPass;
    for (const auto plan = pd::rescan_plan(false); r.op < plan.size(); r.op++) {
        const pd::Op op = plan[r.op];
        if (op.kind == pd::OpKind::Delay) {
            const std::uint32_t gone = systick::millis() - r.t;
            if (gone <= op.value) {
                if (!wait) { g_st.retry_lock = emk_retry::Lock::Owned; return; }
                delay_ms(op.value - gone);
            }
        } else if (op.value) {
            cc_switches(false, cc_mask());
        } else {
            pins::cc1_switch.clear();
            pins::cc2_switch.clear();
        }
        r.t = systick::millis();
    }
    g_st.retry_lock = emk_retry::Lock::Off;
    g_st.detach.reset();
    g_st.new_source = true;
}
}  // namespace detail

void rescan() {
    if (g_st.legacy_only || cmd_detach_refuses()) return;
    if (downstream_now()) {
        K2LOG("[PD] Rescan (inline): passive, waiting for the next Source_Capabilities\n");
        g_st.new_source = true;
        return;
    }
    if (rescan_running()) return;
    K2LOG("[PD] Rescan requested: Cycling CC lines\n");
    sink().note_own_cut();
    if (g_st.retry_lock == emk_retry::Lock::Owned) retry_preempt(__builtin_return_address(0));
    auto& r = g_st.retry;
    r = {};
    r.owner = EmkRetry::Owner::Rescan;
    r.t = systick::millis();
    rescan_run(false);
}

bool rescan_running() { return g_st.retry_lock != emk_retry::Lock::Off && g_st.retry.owner == EmkRetry::Owner::Rescan; }
void rescan_finish() { if (rescan_running()) rescan_run(true); }

bool cc_open(std::uint32_t ms) {
    if (downstream_now() || ms < 1 || ms > 1000) return false;
    rescan_finish();
    K2LOG("[PD] CC open %u ms\n", static_cast<unsigned>(ms));
    sink().note_own_cut();
    pins::cc1_switch.clear();
    pins::cc2_switch.clear();
#ifndef K2_HOST_PINS
    const std::uint32_t t0 = systick::millis();
    while (systick::millis() - t0 < ms) {}
#else
    delay_ms(ms);
#endif
    cc_switches(false, cc_mask());
    g_st.detach.reset();
    g_st.new_source = true;
    return true;
}

void arm_attach_sniff() {
    g_st.prep.abort();
    sink().detach();
    g_st.engine.reset_source();
    g_st.attach_sniff_done = false;
    g_st.attach_sniff_forced = true;
    g_st.hr_sniff = false;
    g_st.cable_this_attach = false;
    g_st.attach_at_ms = systick::millis();
    g_st.caps_acked = false;
    g_st.engine.cable = {};
    g_st.cable_full = {};   // it goes with the identity: the next one sniffed may be another cable's
    g_st.engine.usb.on_cable_reset();
    g_st.crc_on = false;
    g_st.crc.reset();
    write_sw1();
    wr(kControl1, kControl1Passive);
    flush_rx();
}

bool read_emarker(bool confirmed, pd::EmarkerMode mode) { return read_emarker_impl(confirmed, mode, nullptr, nullptr); }

bool cable_session(bool confirmed, CableBody body, void* ctx) {
    if (body == nullptr) return false;
    return read_emarker_impl(confirmed, pd::EmarkerMode::Vconn, body, ctx);
}

bool cable_exchange(const emk_learn::Request& req, emk_learn::Reply& rep, std::uint32_t timeout_ms) {
    return cable_exchange_impl(req, rep, timeout_ms);
}

namespace {
bool full_exchange(void*, const emk_learn::Request& req, emk_learn::Reply& rep) { return cable_exchange_impl(req, rep, kFullReplyMs); }

// The cable session body of cable_scan_full: Discover SVIDs/Modes (and SOP'' on an active cable) in the variant the scan got answered in.
void full_log(bool ok) {
    K2LOG("[EMK] full read: %s svids=%d modes=0x%02X active=%d id2=%d svids2=%d\n", ok ? "done" : K2_P("link lost"),
          int(g_st.cable_full.p1.nsvid), unsigned(g_st.cable_full.p1.mode_ack), int(g_st.engine.cable.is_active),
          int(g_st.cable_full.id2_ack), int(g_st.cable_full.p2.nsvid));
}

void full_body(void*) {
    const emk_variant::Variant var{g_st.answered.spec_rev, g_st.answered.svdm};
    full_log(cable_full::read(&full_exchange, nullptr, var, g_st.engine.cable.is_active, g_st.cable_full));
}
}  // namespace

bool cable_scan_full(bool confirmed) { return read_emarker_impl(confirmed, pd::EmarkerMode::Vconn, &full_body, nullptr); }

// ---- the cable-alone read retry (k2/pd/emk_retry.hpp) ----
// Steps from service() (the main loop's 1 ms tick and the paint idle hook): each pass is one short I2C slice, no delay_ms. While it
// holds VCONN, poll()/scan_service()/attach_scan() stand aside and any other register or CC-pin access ends it (restore first):
// wr/rd/fifo_read/fifo_write_tx/cc_switches/pc13_write call retry_preempt(). Its own register writes bypass the Black Box trace.
namespace {
namespace er = emk_retry;

void quiet_wr(Reg r, std::uint8_t v) {
    i2c::write_reg(i2c::Bus::Fusb, kAddr, r, v);
    if (r == kSwitches0) g_st.sw0 = v;   // vconn_switch_on() reads it for the OCP cut
}

void retry_visit(std::uint32_t now) {
    auto& r = g_st.retry;
    const emk_attached::Step s = r.plan.steps[r.cur.step % r.plan.count];
    quiet_wr(kPower, kPwrAll);
    quiet_wr(kSwitches0, s.sw0);
    quiet_wr(kSwitches1, s.sw1);
    r.phase = er::Phase::PowerUp;
    r.t = r.visit_t = now;
}

void retry_flush(std::uint32_t now) {
    auto& r = g_st.retry;
    quiet_wr(kControl0, kTxFlush);
    quiet_wr(kControl1, ctl1());
    g_st.rx_held.valid = false;
    g_st.rx_wait_on = false;
    r.phase = er::Phase::Flush;
    r.t = now;
}

void retry_send(std::uint32_t now) {
    auto& r = g_st.retry;
    std::uint8_t i = 0, a = 0, b = 0;
    rd_int(i); rd_ia(a); rd(kInterruptB, b);
    std::array<std::uint8_t, 14> di = kDiFrames[r.cur.attempt];
    di[6] = std::uint8_t(di[6] | ((r.id & 7u) << 1));
    r.id = std::uint8_t((r.id + 1) & 7u);
    r.acks0 = g_st.engine.cable_acks;
    i2c::write(i2c::Bus::Fusb, kAddr, kFifos, di);
    quiet_wr(kControl0, kTxStart);
    r.tx_seen = r.acked = false;
    r.phase = er::Phase::Wait;
    r.t = r.poll_t = now;
    if (r.tries < 0xFFFF) r.tries++;
    if ((r.tries & 255u) == 0) K2LOG("[EMK] retry: %u tries\n", unsigned(r.tries));
}

// One look at a query in flight; true = it ended (`o` says how).
bool retry_look(std::uint32_t now, er::Outcome& o) {
    auto& r = g_st.retry;
    std::uint8_t ia = 0;
    if ((!r.tx_seen || r.plan.attached) && rd_ia(ia)) {
        if (ia & kIntHardRst) g_st.hr_latched = true;
        if (!r.tx_seen && (ia & (kIntTxSent | kIntRetryFail))) {
            r.tx_seen = true;
            r.acked = (ia & kIntTxSent) != 0;
        }
    }
    for (int k = 0; k < 2; k++) {
        std::array<std::uint8_t, 3> pre;
        std::array<std::uint8_t, 36> body;
        if (rx_take(pre, body) != Rx::Ok) break;
        const std::uint16_t header = std::uint16_t(pre[1] | (pre[2] << 8));
        const unsigned num_do = (header >> 12) & 7;
        if (sop_from_token(pre[0]) == pd::Sop::Sop || num_do == 0) continue;
        g_st.engine.on_message(sop_from_token(pre[0]), header, {body.data(), num_do * 4}, g_st.active_cc);
        if (g_st.engine.cable.valid && g_st.engine.cable_acks != r.acks0) {
            o = er::Outcome::Answered;
            return true;
        }
    }
    o = r.acked ? er::Outcome::Acked : er::Outcome::Silent;
    return (r.tx_seen && !r.acked) || now - r.t >= er::kAnswerMs;   // no GoodCRC: nothing will answer
}

void retry_end(bool found) {
    auto& r = g_st.retry;
    g_st.retry_lock = er::Lock::Off;
    scan_restore(r.pre, r.pb15, r.tx_was_allowed, found);
    rdseek().invalidate_open();   // the open CC levels read under VCONN are not the port's
    r.phase = er::Phase::PowerUp;
}

// ---- the stepped one-shot scan and the attached miss's CC cycle (k2/pd/emk_scan.hpp) ----
// The blocking read_emarker_impl / scan_orientation / send_identity / wake_sniff_emarker cut at their waits: the same registers
// in the same order, each wait a phase that service() checks once a pass. They hold the retry's lock (owner Scan / Gap), so
// poll() and service() stand aside as they did in the waits, and any other chip access ends them first (retry_preempt).
namespace es = emk_scan;
using Owner = EmkRetry::Owner;

void sscan_visit(std::uint32_t now) {
    auto& r = g_st.retry;
    const emk_attached::Step& s = r.plan.steps[r.scur.step];
    cc_switches(r.plan.pc13);
    wr(kPower, kPwrAll);
    wr(kSwitches0, s.sw0);
    wr(kSwitches1, s.sw1);
    r.sphase = es::Phase::PowerUp;
    r.t = now;
}

void sscan_rows(std::uint32_t now) {
    auto& r = g_st.retry;
    if (!r.plan.attached) r.pb15 = scan_boost(true);   // standalone only, as the blocking read
    g_st.scan_id = 1;
    sscan_visit(now);
}

void sscan_flush(std::uint32_t now) {
    auto& r = g_st.retry;
    flush_fifos();
    r.sphase = es::Phase::Flush;
    r.t = now;
}

// The found cable's session in steps (it blocked 10-150 ms in cable_scan_finish): the same requests, waits and logs as full_body
// over cable_exchange, one phase a pass. The lock stays held, so poll() and service() stand aside as they did in the blocking one.
void sess_next(std::uint32_t now) {
    auto& r = g_st.retry;
    emk_learn::Request req;
    if (!cable_full::request(r.fcur, g_st.cable_full, {g_st.answered.spec_rev, g_st.answered.svdm}, req)) {
        full_log(!r.fcur.lost);
        g_st.cable_open = false;
        K2LOG("[EMK] cable session closed\n");
        r.sess_done = true;
        r.sphase = es::Phase::Done;
        return;
    }
    flush_fifos();
    r.sphase = es::Phase::SessFlush;
    r.t = now;
}

void sess_send(std::uint32_t now) {
    auto& r = g_st.retry;
    emk_learn::Request req;
    cable_full::request(r.fcur, g_st.cable_full, {g_st.answered.spec_rev, g_st.answered.svdm}, req);
    r.xhdr = xch_send(req);
    r.xsent = r.xfailed = false;
    r.sphase = es::Phase::SessWait;
    r.t = r.poll_t = now;
}

void sess_look(std::uint32_t now) {
    auto& r = g_st.retry;
    emk_learn::Request req;
    cable_full::request(r.fcur, g_st.cable_full, {g_st.answered.spec_rev, g_st.answered.svdm}, req);
    const bool pp = req.sop == cable_full::kSopDouble;
    emk_learn::Reply rep;
    if (!xch_look(pp, r.xsent, r.xfailed, rep) && now - r.t < kFullReplyMs) return;
    const bool ok = xch_end(pp, r.xhdr, r.xsent, r.xfailed, rep);
    cable_full::answer(r.fcur, ok, req.w[0], rep, g_st.engine.cable.is_active, g_st.cable_full);
    sess_next(now);
}

void sscan_done(bool found) {
    auto& r = g_st.retry;
    r.found = found;
    r.sphase = es::Phase::Done;
    if (!found || !r.full || r.sniffed) return;
    g_st.cable_open = true;
    g_st.cable_id = g_st.scan_id;
    g_st.cable_id2 = 0;
    K2LOG("[EMK] cable session open\n");
    cable_full::begin(r.fcur, g_st.cable_full);
    sess_next(systick::millis());
}

void sscan_next(std::uint32_t now, Try t) {
    auto& r = g_st.retry;
    const bool reask = r.scur.reask != 0;
    const unsigned k = reask ? unsigned(emk_variant::kFirstRetries - r.scur.reask + 1u) : 0u;
    if (reask) g_st.scan_id = std::uint8_t((g_st.scan_id + 1) & 7u);
    else r.fallback = r.scur.attempt;
    const std::uint8_t orient = r.plan.steps[r.scur.step].orientation;
    switch (es::after(r.scur, t, r.plan.count, g_st.vconn_fault != pd::VconnFault::None)) {
    case es::Next::Query: sscan_flush(now); break;
    case es::Next::Visit: sscan_visit(now); break;
    case es::Next::Found:
        if (reask && t == Try::Answered)
            K2LOG("[EMK] sw0=0x%02X attempt %d superseded: first variant answered on re-ask %d\n", r.plan.steps[r.scur.step].sw0,
                  int(r.fallback), int(k));
        sscan_done(scan_answer(orient, r.scur.row));
        break;
    case es::Next::Miss: sscan_done(scan_answer(orient, kNoAnswer)); break;
    }
}

// send_identity after its flush wait: the IRQs cleared, the abort checks, the Discover Identity out.
void sscan_send(std::uint32_t now) {
    auto& r = g_st.retry;
    clear_irqs();
    if ((r.plan.attached && g_st.hr_latched) || g_st.vconn_fault != pd::VconnFault::None) {
        sscan_next(now, Try::Abort);
        return;
    }
    const bool reask = r.scur.reask != 0;
    std::array<std::uint8_t, 14> di = kDiFrames[reask ? 0u : r.scur.attempt];
    di[6] = std::uint8_t(di[6] | (((reask ? g_st.scan_id : 0u) & 7u) << 1));
    r.acks0 = g_st.engine.cable_acks;
    fifo_write_tx(std::uint16_t(di[5] | (di[6] << 8)), {di.data() + 7, 4}, di);
    wr(kControl0, kTxStart);
    r.tx_seen = r.acked = false;
    r.sphase = es::Phase::Wait;
    r.t = r.poll_t = now;
}

// One pass of send_identity's answer loop; true = the query ended with `t`.
bool sscan_look(std::uint32_t now, Try& t) {
    auto& r = g_st.retry;
    const bool reask = r.scur.reask != 0;
    const std::size_t row = reask ? 0u : r.scur.attempt;
    const std::uint8_t sw0 = r.plan.steps[r.scur.step].sw0;
    const emk_variant::Variant var = emk_variant::kTable[row];
    std::uint8_t ia = 0;
    if ((!r.tx_seen || r.plan.attached) && rd_ia(ia)) {
        if (ia & kIntHardRst) {
            g_st.hr_latched = true;
            if (r.plan.attached) { t = Try::Abort; return true; }
        }
        if (!r.tx_seen && (ia & (kIntTxSent | kIntRetryFail))) {
            r.tx_seen = true;
            r.acked = (ia & kIntTxSent) != 0;
            if (r.acked && !reask && g_st.read_info.acks < 255) g_st.read_info.acks++;
            K2LOG("[EMK] sw0=0x%02X attempt %d (PD %d.0, SVDM %d.0): SOP' %s after %d ms\n", sw0, int(row),
                        var.spec_rev == 1 ? 2 : 3, int(var.svdm), r.acked ? K2_P("GoodCRC") : K2_P("RETRYFAIL (no GoodCRC)"), int(now - r.t));
        }
    }
    std::array<std::uint8_t, 3> pre;
    std::array<std::uint8_t, 36> body;
    const Rx rx = rx_take(pre, body);
    if (g_st.vconn_fault != pd::VconnFault::None) { t = Try::Abort; return true; }
    if (rx == Rx::Ok) {
        const pd::Sop sop = sop_from_token(pre[0]);
        const std::uint16_t header = std::uint16_t(pre[1] | (pre[2] << 8));
        const unsigned num_do = (header >> 12) & 7;
        pdtrace::rx(pre[0], header, {body.data(), num_do * 4 + 4});
        K2LOG("[EMK] rx sop=%d type=%d num_do=%d\n", int(sop), int(header & 0x1F), int(num_do));
        if (sop != pd::Sop::Sop && num_do != 0) {
            g_st.engine.on_message(sop, header, {body.data(), num_do * 4}, g_st.active_cc);
            if (g_st.engine.cable.valid && g_st.engine.cable_acks != r.acks0) { t = Try::Answered; return true; }
        }
    }
    if (now - r.t < es::kAnswerMs) return false;
    if (r.acked)
        K2LOG("[EMK] sw0=0x%02X attempt %d (PD %d.0, SVDM %d.0): acked, no answer\n", sw0, int(row),
              var.spec_rev == 1 ? 2 : 3, int(var.svdm));
    t = r.acked ? Try::Acked : Try::Silent;
    return true;
}

void sscan_wake_miss(std::uint32_t now) {
    auto& r = g_st.retry;
    wr(kSwitches0, 0);
    r.sphase = es::Phase::WakeSettle;
    r.t = now;
}

// The attached miss's CC cycle is over (or something else wants the chip): the path back as cc_open() leaves it, then the attach
// sniff as rescan::emarker_cycle arms it.
void gap_end() {
    g_st.retry_lock = er::Lock::Off;
    cc_switches(false, cc_mask());
    g_st.detach.reset();
    g_st.new_source = true;
    arm_attach_sniff();
}

void sscan_service(std::uint32_t now) {
    auto& r = g_st.retry;
    switch (r.sphase) {
    case es::Phase::Wake: {
        if (now - r.poll_t < es::kPollMs) break;
        r.poll_t = now;
        if (now - r.t >= emk_attached::kWakeSniffMs) { sscan_wake_miss(now); break; }
        const int w = wake_look(r.rp_cc, r.acks0, r.t, now, r.rp_seen);
        if (w > 0) {
            r.sniffed = true;
            g_st.read_info = {emk_attached::Mode::Attached, 0};
            sscan_done(true);
        } else if (w < 0) {
            sscan_wake_miss(now);
        }
        break;
    }
    case es::Phase::WakeSettle:
        if (now - r.t >= es::kWakeSettleMs) sscan_rows(now);
        break;
    case es::Phase::PowerUp:
        if (now - r.t >= es::kPowerUpMs) sscan_flush(now);
        break;
    case es::Phase::Flush:
        if (now - r.t >= es::kFlushMs) sscan_send(now);
        break;
    case es::Phase::Wait: {
        if (now - r.poll_t < es::kPollMs) break;
        r.poll_t = now;
        Try t = Try::Silent;
        if (sscan_look(now, t)) sscan_next(now, t);
        break;
    }
    case es::Phase::Gap:
        if (now - r.t >= r.gap_ms) gap_end();
        break;
    case es::Phase::SessFlush:
        if (now - r.t >= es::kFlushMs) sess_send(now);
        break;
    case es::Phase::SessWait:
        if (now - r.poll_t < es::kPollMs) break;
        r.poll_t = now;
        sess_look(now);
        break;
    case es::Phase::Done: break;
    }
}
}  // namespace

namespace detail {

void retry_service() {
    auto& r = g_st.retry;
    if (g_st.retry_lock != er::Lock::Owned) return;
    if (r.owner == Owner::Rescan) { rescan_run(false); return; }
    g_st.retry_lock = er::Lock::InPass;
    const std::uint32_t now = systick::millis();
    if (r.owner == Owner::Probe) {
        rap_service();
        if (g_st.retry_lock == er::Lock::InPass) g_st.retry_lock = er::Lock::Owned;
        return;
    }
    if (r.owner != Owner::Retry) {   // the stepped scan or the CC cycle
        sscan_service(now);
        if (g_st.retry_lock == er::Lock::InPass) g_st.retry_lock = er::Lock::Owned;
        return;
    }
    const bool orphan = now - r.owner_t >= er::kOwnerMs;   // the page that started it stopped polling (left without a stop)
    const bool cut = r.plan.attached
        ? (g_st.active_cc == 0 || g_st.hr_latched || (g_st.vbus_mv.get() >= 0 && g_st.vbus_mv.get() < pd::kVSafe0Mv))
        : (g_st.vbus_mv.get() >= pd::kVSafe5MinMv);
    if (g_st.vconn_fault != pd::VconnFault::None || cut || inline_now() || orphan) {
        K2LOG("[EMK] retry: ended after %u tries (fault=%d vbus=%dmV inline=%d orphan=%d)\n", unsigned(r.tries), int(g_st.vconn_fault),
              int(g_st.vbus_mv.get()), int(inline_now()), int(orphan));
        g_st.read_info.fault = g_st.vconn_fault;
        retry_end(false);
        return;
    }
    switch (r.phase) {
    case er::Phase::PowerUp:
        if (now - r.t >= er::kPowerUpMs) retry_flush(now);
        break;
    case er::Phase::Flush:
        if (now - r.t >= er::kFlushMs) retry_send(now);
        break;
    case er::Phase::Wait: {
        if (now - r.poll_t < er::kPollMs) break;
        r.poll_t = now;
        er::Outcome o;
        if (!retry_look(now, o)) break;
        switch (er::after(r.cur, o, now - r.visit_t >= er::kPowerUpMs + er::kDwellMs)) {
        case er::Next::Query: retry_flush(now); break;
        case er::Next::Visit: retry_visit(now); break;
        case er::Next::Found:
            r.phase = er::Phase::Found;
            g_st.answered = emk_variant::answered_from(r.plan.steps[r.cur.step % r.plan.count].orientation, r.cur.row);
            K2LOG("[EMK] retry: answered on try %u, %s\n", unsigned(r.tries), emk_variant::combo_text(g_st.answered).c_str());
            break;
        }
        break;
    }
    case er::Phase::Found: break;
    }
    if (g_st.retry_lock == er::Lock::InPass) g_st.retry_lock = er::Lock::Owned;
}

void retry_preempt(const void* by) {
    auto& r = g_st.retry;
    if (r.owner == Owner::Rescan) { rescan_run(true); return; }   // never cut short: the taker goes on after the settle, as after a blocking one
    if (r.owner == Owner::Gap) {   // the cycle ends early: the caller gets the chip with the path back
        K2LOG("[EMK] CC cycle: ended early, chip taken by 0x%08X\n", unsigned(reinterpret_cast<std::uintptr_t>(by)));
        gap_end();
        return;
    }
    if (r.owner == Owner::Probe) {   // the probe ends unclear, everything put back, before the caller gets the chip
        K2LOG("[EMK] pull-down probe: ended early, chip taken by 0x%08X\n", unsigned(reinterpret_cast<std::uintptr_t>(by)));
        g_st.retry_lock = er::Lock::Off;
        rap_abort();
        return;
    }
    if (r.owner == Owner::Scan) {   // restored; cable_scan_poll() restarts it once the taker is done
        g_st.cable_open = false;     // a session in steps ends here; the restart reads the cable again
        r.taker = std::uint32_t(reinterpret_cast<std::uintptr_t>(by));
        K2LOG("[EMK] scan: interrupted by 0x%08X, %u restarts so far\n", unsigned(r.taker), unsigned(r.restarts));
        g_st.retry_lock = er::Lock::Off;
        scan_restore(r.pre, r.pb15, r.tx_was_allowed, false);
        r.wait = true;
        r.wait_t = systick::millis();
        return;
    }
    K2LOG("[EMK] retry: ended after %u tries, chip taken by 0x%08X\n", unsigned(g_st.retry.tries), unsigned(reinterpret_cast<std::uintptr_t>(by)));
    retry_end(false);
}

}  // namespace detail

bool cable_retry_start(bool direct) {
    auto& r = g_st.retry;
    rescan_finish();
    if (g_st.retry_lock != er::Lock::Off || g_st.cable_read) return false;
    if (direct) {
        r = {};
        if (!scan_begin(r.pre, r.plan, r.tx_was_allowed)) return false;
        wr(kControl1, ctl1());
        r.pb15 = r.plan.attached ? false : scan_boost(true);
    } else {
        if (g_st.read_info.mode != emk_attached::Mode::Alone ||
            g_st.read_info.fault != pd::VconnFault::None || g_st.answered.valid() ||
            !emkra::vconn_switch_allowed(g_st.ra) || inline_now() ||
            g_st.vbus_mv.get() >= pd::kVSafe5MinMv)
            return false;
        cc_open_close(false);
        g_st.vconn_fault = pd::VconnFault::None;
        r = {};
        r.tx_was_allowed = g_st.tx_allowed;
        g_st.tx_allowed = true;
        r.pre = scan_snapshot();
        r.plan = emk_attached::plan(false, 0);
        cc_switches(false);   // the CC path closed, PC13 low (emk_attached::plan)
        g_st.cable_read = true;
        wr(kControl1, ctl1());
        r.pb15 = scan_boost(true);
    }
    r.id = 1;
    r.owner_t = systick::millis();
    retry_visit(r.owner_t);
    g_st.retry_lock = er::Lock::Owned;
    K2LOG("[EMK] retry: start (%s)\n", emk_attached::mode_text(g_st.read_info.mode).data());
    return true;
}

er::State cable_retry_poll() {
    if (g_st.retry_lock == er::Lock::Off || g_st.retry.owner != Owner::Retry) return er::State::Off;
    g_st.retry.owner_t = systick::millis();
    return g_st.retry.phase == er::Phase::Found ? er::State::Found : er::State::Running;
}

std::uint16_t cable_retry_tries() { return g_st.retry.tries; }

bool cable_retry_running() { return g_st.retry_lock != er::Lock::Off; }   // any holder: the retry, a stepped read, the CC cycle

void cable_retry_stop() {
    if (g_st.retry_lock == er::Lock::Off || g_st.retry.owner != Owner::Retry) return;
    K2LOG("[EMK] retry: stopped after %u tries\n", unsigned(g_st.retry.tries));
    retry_end(false);
}

// The answer is in: the cable session (SVIDs, modes) in the variant that answered, then the restore. One blocking slice, once.
bool cable_retry_finish() {
    auto& r = g_st.retry;
    if (g_st.retry_lock != er::Lock::Owned || r.owner != Owner::Retry || r.phase != er::Phase::Found) return false;
    g_st.retry_lock = er::Lock::InPass;
    K2LOG("[EMARK] Response on Orientation %s, %s\n", emk_variant::orientation_text(g_st.answered).c_str(),
          emk_variant::combo_text(g_st.answered).c_str());
    g_st.cable_open = true;
    g_st.cable_id = r.id;
    g_st.cable_id2 = 0;
    full_body(nullptr);
    g_st.cable_open = false;
    const bool was_attached = r.plan.attached;
    retry_end(true);
    g_st.read_info = {was_attached ? emk_attached::Mode::Attached : emk_attached::Mode::Alone, 0};
    log_found_cable();
    g_st.scanned_cable = pd::cable_limits(g_st.engine.cable);
    g_st.scanned_valid = true;
    if (!inline_now()) emark_keep_take(g_st.scanned_cable, was_attached || g_st.active_cc != 0);
    return true;
}

namespace {
// The read from its start (a first start, or a restart after another chip user took it: `restarts` carries over).
bool scan_launch(bool full, std::uint8_t restarts) {
    ScanPre pre;
    emk_attached::Plan plan;
    bool tx_was_allowed = false;
    if (!scan_begin(pre, plan, tx_was_allowed)) return false;
    auto& r = g_st.retry;
    r = {};
    r.restarts = restarts;
    r.owner = Owner::Scan;
    r.pre = pre;
    r.plan = plan;
    r.tx_was_allowed = tx_was_allowed;
    r.full = full;
    const std::uint32_t now = systick::millis();
    r.poll_t = now;
    if (!plan.attached) r.rp_cc = emk_attached::wake_rp_line(g_st.cc1_mv.get(), g_st.cc2_mv.get(), g_st.active_cc);
    if (r.rp_cc != 0) {
        r.acks0 = wake_setup(r.rp_cc);
        r.sphase = es::Phase::Wake;
        r.t = now;
    } else {
        sscan_rows(now);
    }
    g_st.retry_lock = er::Lock::Owned;
    return true;
}
}  // namespace

bool cable_scan_start(bool full) {
    rescan_finish();
    if (ra_probe_running() && !g_st.retry.verdict) {   // a presence pulse yields to Read cable (put back, its check unclear)
        g_st.retry_lock = er::Lock::Off;
        rap_abort();
    }
    if (g_st.retry_lock != er::Lock::Off) {
        if (g_st.retry.owner != Owner::Retry) return false;   // a scan, a CC cycle or a read's own probe runs
        cable_retry_stop();   // Read cable ends the Link page's retry (the blocking read did, at its first chip access)
    }
    g_st.retry.wait = false;
    g_st.retry.cut = es::Cut::None;
    return scan_launch(full, 0);
}

es::State cable_scan_poll() {
    auto& r = g_st.retry;
    if (r.owner == Owner::Scan && r.wait && g_st.retry_lock == er::Lock::Off) {   // taken: restart once the taker is done
        const std::uint32_t now = systick::millis();
        const pd::SinkState ss = sink().status().state;
        const bool sink_idle = ss == pd::SinkState::Idle || ss == pd::SinkState::Ready || ss == pd::SinkState::Failed;
        if (r.restarts >= es::kMaxRestarts) {
            r.wait = false;
            r.cut = es::Cut::Interrupted;
            K2LOG("[EMK] scan: gave up after %u restarts, interrupted by 0x%08X %u times\n", unsigned(r.restarts), unsigned(r.taker),
                  unsigned(r.restarts + 1));
            return es::State::Off;
        }
        if (now - r.wait_t < es::kRestartQuietMs || pd_quiet_ms() < es::kRestartQuietMs || !sink_idle) {
            if (now - r.wait_t < es::kRestartWaitMs) return es::State::Running;
            r.wait = false;
            r.cut = es::Cut::Busy;
            K2LOG("[EMK] scan: gave up, the chip stayed busy %u ms after 0x%08X took it\n", unsigned(now - r.wait_t), unsigned(r.taker));
            return es::State::Off;
        }
        const std::uint8_t n = std::uint8_t(r.restarts + 1);
        const bool full = r.full;
        K2LOG("[EMK] scan: restart %u of %u after 0x%08X\n", unsigned(n), unsigned(es::kMaxRestarts), unsigned(r.taker));
        if (!scan_launch(full, n)) {
            r.wait = false;
            r.cut = es::Cut::Refused;
            return es::State::Off;
        }
        return es::State::Running;
    }
    if (g_st.retry_lock == er::Lock::Off || r.owner != Owner::Scan) return es::State::Off;
    return r.sphase == es::Phase::Done ? es::State::Done : es::State::Running;
}

es::Cut cable_scan_cut() { return g_st.retry.cut; }

bool cable_scan_finish() {
    auto& r = g_st.retry;
    if (g_st.retry_lock != er::Lock::Owned || r.owner != Owner::Scan || r.sphase != es::Phase::Done) return false;   // no restart here
    g_st.retry_lock = er::Lock::Off;   // the session's exchanges and the restore are the read's own
    return scan_end(r.pre, r.pb15, r.tx_was_allowed, r.found, r.sniffed, r.plan.attached, nullptr, nullptr, true);   // the session ran in steps
}

bool cable_gap_start(std::uint32_t ms) {
    rescan_finish();
    if (downstream_now() || g_st.retry_lock != er::Lock::Off || ms < 1 || ms > 1000) return false;
    K2LOG("[PD] CC open %u ms\n", static_cast<unsigned>(ms));
    pins::cc1_switch.clear();
    pins::cc2_switch.clear();
    auto& r = g_st.retry;
    r = {};
    r.owner = Owner::Gap;
    r.sphase = es::Phase::Gap;
    r.t = systick::millis();
    r.gap_ms = std::uint16_t(ms);
    g_st.retry_lock = er::Lock::Owned;
    return true;
}

bool cable_gap_running() { return g_st.retry_lock != er::Lock::Off && g_st.retry.owner == Owner::Gap; }

const cable_full::Full& cable_extra() {
    static const cable_full::Full none;
    return g_st.engine.cable.valid ? g_st.cable_full : none;
}

void debug_cc_matrix(uint8_t v, uint16_t modes) {
    pins::cc_vconn_gnd.mode(reg::Mode((modes >> 0) & 0xF));
    pins::cc1_switch.mode(reg::Mode((modes >> 4) & 0xF));
    pins::cc2_switch.mode(reg::Mode((modes >> 8) & 0xF));
    pins::cc_vconn_gnd.write(emkra::pc13_high(v & 1, g_st.ra));
    pins::cc1_switch.write((v >> 1) & 1);
    pins::cc2_switch.write((v >> 2) & 1);
}

ccprobe::Refusal cc_probe(const ccprobe::Args &a, VbusFn vbus_mv, ccprobe::Result &out) {
    out = {};
    std::uint8_t sw0 = 0, sw1 = 0, st0 = 0;
    if (!rd(kSwitches0, sw0) || !rd(kSwitches1, sw1) || !rd(kStatus0, st0)) return ccprobe::Refusal::Bus;

    ccprobe::Ctx c;
    c.attached = g_st.active_cc != 0 || g_st.is_inline;
    const pd::SinkState ss = sink().status().state;
    c.contract = ss != pd::SinkState::Idle && ss != pd::SinkState::Failed;
    c.rd = g_st.rd_op || g_st.rd_start || g_st.ra || g_st.pin_rd != 0 || (sw0 & (kPdwn1 | kPdwn2)) != 0;
    c.engine_running = ident_running() || probe_running() || reread_running() || g_st.prep.active();
    c.vconn_on = g_st.vconn_applied || g_st.vconn.state() != pd::VconnState::Off;
    c.vbus_mv = vbus_mv ? vbus_mv() : -1;
    ccprobe::Refusal why = ccprobe::refusal(c);
    if (why == ccprobe::Refusal::None && (st0 & ccprobe::kStatus0VbusOk)) why = ccprobe::Refusal::VbusHigh;
    if (why != ccprobe::Refusal::None) return why;

    out.sw0 = sw0; out.sw1 = sw1;
    out.pc = probe_levels();
    out.modes = probe_modes();
    const ccprobe::Plan plan = ccprobe::plan(a.ms);
    if (a.modes != ccprobe::kModesKeep) probe_set_modes(a.modes);
    probe_set_levels(a.pc);
    wr(kSwitches0, a.sw0);
    const std::uint32_t t0 = systick::micros();

    bool vbus_up = false;
    const auto take = [&](ccprobe::Sample &s) {
        s.t_us = systick::micros() - t0;
        std::uint16_t r1 = 0, r2 = 0;
        if (adc::latest_cc(r1, r2)) { s.cc1_raw = r1; s.cc2_raw = r2; }
        const std::int32_t v = vbus_mv ? vbus_mv() : -1;
        if (v >= 0) s.vbus_mv = std::uint16_t(v > 0xFFFE ? 0xFFFE : v);
        std::uint8_t a1 = 0, a2 = 0;
        wr(kSwitches0, ccprobe::measure_sw0(a.sw0, 1)); rd(kStatus0, a1);
        wr(kSwitches0, ccprobe::measure_sw0(a.sw0, 2)); rd(kStatus0, a2);
        wr(kSwitches0, a.sw0);
        s.st0_cc1 = a1; s.st0_cc2 = a2;
        vbus_up = ccprobe::vbus_abort(v, std::uint8_t(a1 | a2));
    };

    std::uint8_t n = 0;
    std::uint32_t vbus_checked = 0;
    for (; n < plan.n && !vbus_up; n++) {
        const std::uint32_t due = std::uint32_t(plan.at_ms[n]) * 1000u;
        while (!vbus_up) {
            const std::uint32_t el = systick::micros() - t0;
            if (el >= due) break;
            service();
            std::uint8_t s = 0;
            if (rd(kStatus0, s) && ccprobe::vbus_abort(-1, s)) { vbus_up = true; break; }
            if (vbus_mv && el - vbus_checked >= 5000) {
                vbus_checked = el;
                if (ccprobe::vbus_abort(vbus_mv(), 0)) { vbus_up = true; break; }
            }
            if (due - el > 1500) delay_ms(1); else systick::delay_us(50);
        }
        take(out.s[n]);
    }
    out.n = n;
    if (vbus_up) out.flags |= ccprobe::kFlagAborted;

    for (int attempt = 0; attempt < 2; attempt++) {
        wr(kSwitches0, sw0);
        probe_set_levels(out.pc);
        if (a.modes != ccprobe::kModesKeep) probe_set_modes(out.modes);
        std::uint8_t b0 = 0xFF, b1 = 0xFF;
        if (rd(kSwitches0, b0) && rd(kSwitches1, b1) && b0 == sw0 && b1 == sw1 && probe_levels() == out.pc &&
            probe_modes() == out.modes) {
            out.flags |= ccprobe::kFlagRestored;
            break;
        }
    }
    return ccprobe::Refusal::None;
}

loopprobe::CcRefusal loop_cc_hold(std::span<const std::uint8_t> plan, std::uint16_t hold_us, VbusFn vbus_mv,
                                  loopprobe::CcResult &out) {
    using loopprobe::CcRefusal;
    out = {};
    const auto refuse = [&](CcRefusal why) {
        out.refusal = std::uint8_t(why);
        return why;
    };
    if (!loopprobe::cc_plan_ok(plan)) return refuse(CcRefusal::BadPlan);
    std::uint8_t sw0 = 0;
    if (!rd(kSwitches0, sw0)) return refuse(CcRefusal::Bus);
    out.sw0 = sw0;
    out.pc = probe_levels();
    const pd::SinkState ss = sink().status().state;
    if (ss != pd::SinkState::Idle && ss != pd::SinkState::Failed) return refuse(CcRefusal::Contract);
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active() || g_st.rd_op || g_st.rd_start || g_st.ra)
        return refuse(CcRefusal::Engine);
    if (g_st.vconn_applied || g_st.vconn.state() != pd::VconnState::Off || (sw0 & (kVconnCc1 | kVconnCc2)) != 0)
        return refuse(CcRefusal::Vconn);
    const auto vbus = [&] { return vbus_mv ? vbus_mv() : std::int32_t(-1); };
    if (vbus() > loopprobe::kCcVbusLimitMv) return refuse(CcRefusal::VbusHigh);

    std::uint8_t n = 0;
    for (const std::uint8_t cfg : plan) {
        const std::uint8_t v = loopprobe::cc_sw0(sw0, cfg);
        wr(kSwitches0, v);
        systick::delay_us(hold_us);
        loopprobe::CcRow &row = out.rows[n++];
        row.cfg = cfg;
        std::uint8_t back = 0xFF;
        if (!rd(kSwitches0, back) || back != v) out.flags |= loopprobe::kCcDisturbed;
        std::uint16_t r1 = 0xFFFF, r2 = 0xFFFF;
        adc::latest_cc(r1, r2);
        row.cc1_raw = r1;
        row.cc2_raw = r2;
        std::uint8_t a1 = 0, a2 = 0;
        const bool ok1 = wr(kSwitches0, ccprobe::measure_sw0(v, 1));
        systick::delay_us(loopprobe::kCcMeasureUs);
        const bool ok2 = ok1 && rd(kStatus0, a1) && wr(kSwitches0, ccprobe::measure_sw0(v, 2));
        systick::delay_us(loopprobe::kCcMeasureUs);
        const bool ok = ok2 && rd(kStatus0, a2);
        row.bc = std::uint8_t((a1 & 3u) | (a2 & 3u) << 2 | (ok ? 0x10u : 0u));
        const std::int32_t mv = vbus();
        row.vbus_mv = std::uint16_t(mv < 0 ? 0xFFFF : (mv > 0xFFFE ? 0xFFFE : mv));
        wr(kSwitches0, sw0);
        if (mv > loopprobe::kCcVbusLimitMv) {
            out.flags |= loopprobe::kCcAborted;
            break;
        }
        service();
    }
    out.n = n;

    for (int attempt = 0; attempt < 2; attempt++) {
        wr(kSwitches0, sw0);
        std::uint8_t b0 = 0xFF;
        if (rd(kSwitches0, b0) && b0 == sw0 && probe_levels() == out.pc) {
            out.flags |= loopprobe::kCcRestored;
            break;
        }
    }
    return CcRefusal::None;
}

raprobe::Refusal ra_probe(const raprobe::Args &a, VbusFn vbus_mv, raprobe::Result &out) {
    raprobe::Refusal why = rap_begin(a, vbus_mv, false);
    while (ra_probe_running()) {   // the same steps service() runs for a stepped read, here back to back
        service();
        delay_ms(1);
    }
    out = g_st.retry.res();
    if (why == raprobe::Refusal::None) why = raprobe::Refusal(out.refusal);
    return why;
}

bool ra_probe_running() { return g_st.retry_lock != er::Lock::Off && g_st.retry.owner == Owner::Probe; }

bool presence_start() {
    if (rap_begin(raprobe::Args{}, g_st.vbus_source, false) != raprobe::Refusal::None) return false;
    g_st.retry.tail = true;
    return true;
}

raclass::PullDown presence_verdict() { return ra_probe_running() ? raclass::PullDown::NotProbed : raclass::classify(g_st.retry.res()); }

pd::Err refresh_source_caps() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only) return pd::Err::Busy;
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active()) return pd::Err::Busy;
    return sink().request_source_caps(systick::millis());
}

pd::Err request_pps_status() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only) return pd::Err::Busy;
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active()) return pd::Err::Busy;
    return sink().request_pps_status(systick::millis());
}

pd::Err request_revision() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only) return pd::Err::Busy;
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active()) return pd::Err::Busy;
    return sink().request_revision(systick::millis());
}

pd::Err request_source_cap_ext() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only) return pd::Err::Busy;
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active()) return pd::Err::Busy;
    return sink().request_source_cap_ext(systick::millis());
}

bool sink_soft_reset() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only) return false;
    if (ident_running() || probe_running() || reread_running() || g_st.prep.active()) return false;
    if (sink().status().state != pd::SinkState::Ready) return false;
    sink().soft_reset(systick::millis());
    trace_sink();
    K2LOG("[PD] Soft_Reset sent on a live contract\n");
    return true;
}

bool get_source_caps(bool confirmed) {
    if (g_st.active_cc == 0 || inline_now()) {
        K2LOG("[PD] Get_Source_Cap refused (no CC / inline: an inline K2 never transmits)\n");
        return false;
    }
    (void)confirmed;
    g_st.getcap_armed = true;
    g_st.getcap_at = systick::millis();
    g_st.getcap_force = true;
    return true;
}

bool identify_start(bool confirmed) {
    if (cmd_detach_refuses()) return false;
    if (inline_now()) {
        K2LOG("[ID] Identify refused (inline: an inline K2 never transmits)\n");
        return false;
    }
    if (ident_running() || g_st.ident_wait || probe_running() || reread_running() || g_st.prep.active()) return false;
    (void)confirmed;
    const bool alone = pd::identify_alone(false, g_st.vbus_mv.get() >= 0, g_st.vbus_mv.get(), g_st.session.fresh(), g_st.wait_kind);
    if (alone && (g_st.active_cc == 0 || !g_st.session.fresh())) {
        if (!set_rd_for_run(true, false)) {
            K2LOG("[ID] Identify refused (Rd refused: a sink is inline)\n");
            return false;
        }
        g_st.ident_owns_rd = true;
        K2LOG("[ID] alone: Rd presented, waiting for a Ready contract\n");
    } else if (g_st.active_cc == 0) {
        K2LOG("[ID] Identify refused (no CC: nothing to ask)\n");
        return false;
    } else if (alone) {
        const pd::Err e = request_inner({1, 0, 0}, false);
        g_st.reread_made_contract = false;
        K2LOG("[ID] alone: CC%u held, Request PDO 1 err=%u\n", unsigned(g_st.active_cc), unsigned(e));
    }
    if (alone) {
        g_st.ident_wait = true;
        g_st.ident_alone = true;
        g_st.ident_wait_at = systick::millis();
        g_st.ident_ready_at = 0;
        g_st.ident_result_valid = false;
        g_st.ident_alone_hold = false;
        return true;
    }
    const pd::SinkState ss = sink().status().state;
    if (ss != pd::SinkState::Idle && ss != pd::SinkState::Ready && ss != pd::SinkState::Failed) return false;
    g_st.ident_session = g_st.session.id();
    g_st.ident_result_valid = true;
    g_st.ident_alone_hold = false;
    ident_begin(systick::millis());
    g_st.ident_was_running = true;
    K2LOG("[ID] Identify started\n");
    return true;
}

bool probe_start(bool reuse, unsigned asks) {
    if (g_st.active_cc == 0 || inline_now() || ident_running() || g_st.prep.active()) return false;
    const pd::SinkState ss = sink().status().state;
    if (ss != pd::SinkState::Idle && ss != pd::SinkState::Ready && ss != pd::SinkState::Failed) return false;
    g_st.probe_log_pending = true;
    const auto& e = g_st.engine;
    const std::uint8_t known = reuse ? pd::known_steps(e.vdm, e.ext, e.caps, e.epr_info) : std::uint8_t(0);
    probe().start(e.caps.valid ? e.caps.spec_rev : 2, systick::millis(), known, std::span(e.vdm.identity.vdos).first(e.vdm.identity.num_vdos),
                  ss == pd::SinkState::Ready ? &g_st.engine : nullptr, asks);
    K2LOG("[PROBE] started known=%u\n", unsigned(known));
    return true;
}

bool reread_start(std::uint8_t mask, bool every) {
    if (cmd_detach_refuses() || inline_now() || g_st.legacy_only || ident_running() || probe_running() || reread_running() || g_st.prep.active()) return false;
    const pd::SinkState ss = sink().status().state;
    const bool have_contract = ss == pd::SinkState::Ready;
    if (!have_contract && ss != pd::SinkState::Idle && ss != pd::SinkState::Failed) return false;
    if (have_contract && g_st.active_cc == 0) return false;
    if (g_st.force_cc != 0 && g_st.active_cc != g_st.force_cc) {
        if (have_contract) return false;
        if (g_st.active_cc != 0) detach_reset(0);
        K2LOG("[REREAD] forced line CC%u\n", unsigned(g_st.force_cc));
    }
    const unsigned held = g_st.engine.caps.valid ? g_st.engine.caps.num_pdos : 0;
    g_st.reread_log_pending = true;
    g_st.reread_wire = false;
    pd::RereadOpts opts;
    opts.ask = &g_st.engine;
    opts.asks = every ? pd::kAskCount : pd::kAskAttach;
    if (every) g_st.engine.asked.ask = {}, g_st.engine.asked.len = {};   // an explicit read asks anew
    reread().start(g_st.engine.caps.valid ? g_st.engine.caps.spec_rev : 2, mask, std::uint8_t(held), systick::millis(), true, opts);
    pdtrace::mark(pdtrace::kMarkReread, reread().status().mask, std::uint16_t(held));
    K2LOG("[REREAD] started mask=0x%02X with %u PDOs held, contract %d\n", unsigned(reread().status().mask), held, int(have_contract));
    if (!have_contract) {
        if (g_st.active_cc == 0 || !g_st.session.fresh() || !g_st.engine.caps.valid) {
            if (!g_st.rd_start && set_rd_for_run(true, false)) g_st.reread_owns_rd = g_st.reread_made_contract = true;
            K2LOG("[REREAD] attach: %s, Rd %s\n",
                  g_st.active_cc == 0 ? K2_P("no CC yet") : K2_P("no caps yet"),
                  g_st.rd_start ? K2_P("presented") : K2_P("refused"));
        } else {
            const pd::Err e = request_inner({1, 0, 0}, false);
            g_st.reread_made_contract = e == pd::Err::Ok;
            K2LOG("[REREAD] attach: Request PDO 1 err=%u\n", unsigned(e));
        }
    }
    return true;
}

bool survey_wire_start(std::uint8_t mask, bool auto_read) {
    if (inline_now() || g_st.legacy_only || g_st.active_cc == 0 || ident_running() || probe_running() || reread_running() ||
        g_st.prep.active() || sink().status().state != pd::SinkState::Ready || g_st.reread_log_pending)
        return false;
    const unsigned held = g_st.engine.caps.valid ? g_st.engine.caps.num_pdos : 0;
    g_st.reread_log_pending = true;
    g_st.reread_wire = true;
    g_st.reread_auto = auto_read;
    pd::RereadOpts opts;
    opts.survey_order = true;
    opts.pace_ms = pd::kSurveyPaceMs;
    opts.total_ms = pd::kSurveyWireMs;
    opts.ask = &g_st.engine;
    opts.asks = pd::kAskAttach;
    reread().start(g_st.engine.caps.valid ? g_st.engine.caps.spec_rev : 2, mask, std::uint8_t(held), systick::millis(), false, opts);
    pdtrace::mark(pdtrace::kMarkReread, reread().status().mask, std::uint16_t(held));
    K2LOG("[SURVEY] wire started mask=0x%02X, %u PDOs held\n", unsigned(reread().status().mask), held);
    return true;
}

void survey_wire_abort() {
    if (reread_running()) reread().abort();   // drops a queued, unsent message; one already on the wire is not recalled
}

void set_force_line(std::uint8_t line) {
    g_st.force_cc = line <= 2 ? line : 0;
    K2LOG("[PD] CC scan forced line %u\n", unsigned(g_st.force_cc));
}

void set_idle_wake(bool on) {
    const bool holding = g_st.idle_wake.line() != 0;
    if (on == g_st.idle_wake.enabled()) return;
    g_st.idle_wake.set_enabled(on);
    K2LOG("[FUSB302] Wake sleeping port %s\n", on ? "ON" : "OFF");
    if (on) return;
    if (holding && g_st.active_cc == 0) wr(kSwitches0, idle_rd());
    else if (g_st.wake_attach && g_st.active_cc != 0 && idle_owner_free()) {
        K2LOG("[FUSB302] Detach: the wake's attach on CC%u ends with the setting\n", unsigned(g_st.active_cc));
        detach_reset(0);
    }
}

namespace {
// The Ra mode's refusal facts over the driver's state (shared by ra_set and ra_set_attached).
emkra::Ctx ra_ctx_now() {
    const pd::SinkState ss = sink().status().state;
    emkra::Ctx c;
    c.inline_sink = inline_now();
    c.contract = ss != pd::SinkState::Idle && ss != pd::SinkState::Failed;
    c.self_hold = pd::self_hold_wanted(g_st.pin_rd, downstream_now(), g_st.legacy_only) || reread_own_hold() ||
                  pd::auto_own_hold(sink().status()) || pd::run_left_hold(sink().status(), g_st.run_left_contract);
    c.busy = ident_running() || probe_running() || reread_running() || g_st.prep.active();
    c.pinned_rd = g_st.pin_rd;
    c.vconn = g_st.vconn_applied || g_st.vconn.state() != pd::VconnState::Off;
    return c;
}
}  // namespace

bool ra_allowed(bool take_over) {
    if (g_st.ra) return true;
    emkra::Ctx ctx = ra_ctx_now();
    if (take_over && pd::plain_5v(sink().status())) ctx.self_hold = true;
    const emkra::Refuse why = emkra::check(ctx);
    g_st.ra_refused = why;
    if (why == emkra::Refuse::None) return true;
    K2LOG("[EMKRA] refused: %s\n", emkra::refuse_name(why));
    return false;
}

bool ra_set(bool on, bool take_over) {
    if (!on && g_st.ra_early && !g_st.ra) {
        g_st.ra_early = false;
        pins::cc_vconn_gnd.write(g_st.vconn_applied);
        K2LOG("[EMKRA] early off\n");
        return true;
    }
    if (on == g_st.ra) return true;
    g_st.ra_port = false;
    g_st.wire = 0;
    g_st.under_ra.reset();
    if (!on) {
        g_st.ra = false;
        g_st.ra_run = false;
        pins::cc_vconn_gnd.write(g_st.vconn_applied);
        if (g_st.active_cc == 0) wr(kSwitches0, idle_rd()); else apply_rd();
        K2LOG("[EMKRA] off\n");
        return true;
    }
    if (!ra_allowed(take_over)) return false;
    if (g_st.active_cc != 0 && g_st.pin_rd == 0) { sink().note_own_cut(); detach_reset(0); }
    g_st.ra = true;
    g_st.ra_early = false;
    g_st.force_cc = emkra::kLine;
    cc_switches(false, cc_mask());
    if (g_st.active_cc == 0) wr(kSwitches0, idle_rd());
    K2LOG("[EMKRA] on: PC13 high (Ra on CC1), Rd on CC2 only, attach scan forced to CC%u\n", unsigned(g_st.force_cc));
    return true;
}

// The Ra mode on a source that is attached: nothing detaches, the Rd line (CC2, where the Ra mode keeps it anyway) is not touched, PC13
// goes high. For a PD Spec START whose plain wake just brought a power bank back: a detach darkens it again, so the cable is shown by the
// caller's Hard Reset instead. Only with the K2's own 5 V hold on CC2 (the Ra is CC1: on CC1 it would sit on the PD line); false = nothing changed.
bool ra_set_attached() {
    if (g_st.ra) return true;
    const emkra::Refuse why = emkra::check_attached(ra_ctx_now(), g_st.active_cc);
    g_st.ra_refused = why;
    if (why != emkra::Refuse::None) return false;   // the caller says why (ra_refusal); a poll that retries must not flood the log
    g_st.ra = true;
    g_st.ra_early = false;
    g_st.force_cc = emkra::kLine;
    cc_switches(false, cc_mask());
    apply_rd();
    K2LOG("[EMKRA] on (attached): PC13 high, the source stays attached on CC%u\n", unsigned(g_st.active_cc));
    return true;
}

bool cc_detach() {
    if (inline_now() || g_st.pin_rd != 0) return false;
    g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
    g_st.reread_made_contract = false;
    reread().abort();
    g_st.force_cc = 0;
    g_st.rd_op = false;
    g_st.rd_gate.reset();
    ra_set(false);
    set_rd_for_run(false, false);
    emark_keep_k2_off();   // the K2's own detach: the cable it read comes back with the re-attach
    detach_reset(0);
    g_st.rd_hold.start(systick::millis());
    cc_open_begin(pd::kRdHoldMs);   // the hold is a real detach: the Ra and the switches go too, and the scan stays out of it
    K2LOG("[PD] CC detach: Rd off for %u ms\n", unsigned(pd::kRdHoldMs));
    return true;
}

bool cmd_detached() { return g_st.cmd_detached; }
std::uint32_t cmd_detached_ms() { return g_st.cmd_detached_at; }

pd::CmdDetach cmd_detach(pd::CmdDetachFacts f) {
    f.detached = g_st.cmd_detached;
    f.inline_link = f.inline_link || inline_now() || downstream_now() || trigger_refusal() != pd::TriggerRefusal::None;
    const bool own_read = g_st.reread_wire && g_st.reread_auto;   // the K2 asks on its own: cc_detach() aborts it
    const bool cable_read = (g_st.retry.owner == Owner::Scan && (g_st.retry_lock != emk_retry::Lock::Off || g_st.retry.wait)) || cable_gap_running();
    f.busy = f.busy || g_st.run_owner || g_st.lh || g_st.listen.running() || ident_running() || g_st.ident_wait || probe_running() ||
             (reread_running() && !own_read) || cable_read || g_st.vconn.state() != pd::VconnState::Off;
    f.pinned = f.pinned || g_st.pin_rd != 0;
    const pd::CmdDetach r = pd::cmd_detach_verdict(f);
    if (r != pd::CmdDetach::Done) {
        K2LOG("[PD] detach by command: %s\n", pd::cmd_detach_name(r));
        return r;
    }
    const std::int32_t vbus = g_st.vbus_mv.get();
    g_st.cmd_line = g_st.active_cc;
    if (rescan_running()) g_st.retry_lock = emk_retry::Lock::Off;   // its open path stays open from here: no pulse of it between
    cc_open_begin(0);   // the line opens here, before any bookkeeping: this instant is the one reported
    g_st.cmd_detached_at = systick::millis();
    g_st.cmd_detached = true;
    cc_detach();
    pdtrace::mark(pdtrace::kMarkCmdDetach, 1, std::uint16_t(std::max<std::int32_t>(vbus, 0)));
    K2LOG("[PD] detach by command at %u ms: CC%u open, VBUS was %d mV\n", unsigned(g_st.cmd_detached_at), unsigned(g_st.cmd_line), int(vbus));
    return r;
}

bool reread_abort() {
    if (inline_now() || g_st.run_owner) return false;
    g_st.force_cc = 0;
    ra_set(false);
    reread().abort();
    const std::uint32_t now = systick::millis();
    if (g_st.reread_owns_rd || g_st.reread_made_contract) {
        g_st.reread_release_at = now;
    } else if (g_st.rd_start && g_st.pin_rd == 0 && !ident_running() && !probe_running()) {
        K2LOG("[REREAD] abort: lab-held attach adopted, Rd and contract released\n");
        g_st.reread_owns_rd = true;
        g_st.reread_made_contract = sink().status().state != pd::SinkState::Idle;
        g_st.reread_release_at = now;
    }
    return true;
}

// The driver's own engines that own the wire: the two inline transmitters refuse to start beside them (or each other).
static bool engines_busy() {
    return ident_running() || g_st.ident_wait || probe_running() || reread_running() || g_st.prep.active() ||
           g_st.vconn.state() != pd::VconnState::Off || g_st.getcap_armed || g_st.sop_prime_hook != nullptr;
}

// A run (charger test, PD Spec, stress, twin) times the source's messages itself and a host owns a looped link: an Alert there is
// only logged. The other sequences have the line for a moment: the question waits.
void detail::alert_policy() {
    using A = pd::Sink::AlertAsk;
    sink().set_alert_ask(g_st.run_owner || g_st.lh ? A::Drop : engines_busy() ? A::Wait : A::Ask);
}

pd::IqRefusal interrogate_start(const pd::IqFacts& outside) {
    pd::IqFacts f = outside;
    f.cc = g_st.active_cc != 0;
    f.inline_link = inline_now();
    f.busy = f.busy || engines_busy();
#if K2_PDLIMIT
    f.busy = f.busy || (g_st.lim_on && lim().armed());
#endif
    const pd::SinkStatus& ss = sink().status();
    f.own_contract = f.own_contract || ss.held || (ss.state != pd::SinkState::Idle && ss.state != pd::SinkState::Failed);
    f.self_powered = f.self_powered || self_powered();
    const std::uint32_t now = systick::millis();
    const pd::IqRefusal r = iq().start(f, now);
    if (r == pd::IqRefusal::None) {
        g_st.iq_phase = pd::IqPhase::Idle;
        g_st.iq_closed = 0;
        K2LOG("[IQ] t=%u started (contract sniffed: %u, source id %u)\n", unsigned(now), unsigned(iq().watch().contract().ready),
              unsigned(iq().watch().next_id()));
    } else {
        K2LOG("[IQ] refused: %s\n", pd::iq_refusal_name(r));
    }
    return r;
}

void interrogate_abort() {
    if (iq_running()) iq().abort(pd::IqWhy::Stopped, systick::millis());
}

#if K2_PDLIMIT
pd::LimRefusal limit_arm(const pd::LimConfig& cfg, const pd::LimFacts& outside, bool seed) {
    pd::LimFacts f = outside;
    f.busy = f.busy || engines_busy() || iq_running();
    const pd::LimRefusal r = pd::lim_gate(f, cfg);
    if (r != pd::LimRefusal::None) {
        K2LOG("[LIM] refused: %s\n", pd::lim_refusal_name(r));
        return r;
    }
    // A far sink's Request on this attach means the always-fed sniffer holds its contract: limit it now, no replug.
    lim().arm(cfg, systick::millis(), seed && far_sink_seen() ? &iq().watch() : nullptr);
    g_st.lim_on = true;
    g_st.lim_logged = pd::LimState::Armed;
    g_st.lim_logged_inj = 0;
    g_st.lim_logged_rdo = 0;
    g_st.lim_logged_ref = 0;
    if (cfg.limit_mw) K2LOG("[LIM] t=%u armed: limit %u mW\n", unsigned(systick::millis()), unsigned(cfg.limit_mw));
    else {
        char lb[pd::kLimLabelMax + 1]{};
        pd::lim_label(cfg, lb);
        K2LOG("[LIM] t=%u armed: %s\n", unsigned(systick::millis()), lb);
    }
    return r;
}

pd::LimRefusal limit_arm(std::uint32_t limit_mw, const pd::LimFacts& outside, bool seed) {
    return limit_arm(pd::lim_config_watts(limit_mw), outside, seed);
}

void limit_disarm() {
    if (g_st.lim_on) lim().disarm();   // lim_report() logs it and lets the hot paths go
}

bool limit_armed() { return g_st.lim_on && lim().armed(); }
const pd::LimStatus& limit_status() { return lim().status(); }
bool limit_holds_sink() { return g_st.lim_on && lim().sink_holds_forged(); }
bool limit_seed_ready() { return far_sink_seen() && iq().watch().contract().ready; }
namespace detail {
void lim_report() {
    const pd::LimStatus& s = lim().status();
    const unsigned t = systick::millis();
    if (s.injections != g_st.lim_logged_inj) {
        g_st.lim_logged_inj = s.injections;
        K2LOG("[LIM] t=%u forged list %u: %u objects, limit %u mW\n", t, unsigned(s.injections), unsigned(s.forged_n),
              unsigned(s.limit_mw));
        for (unsigned i = 0; i < s.forged_n; i++) K2LOG("[LIM] forged pos %u PDO 0x%08X\n", i + 1, unsigned(s.forged[i]));
        K2LOG("[LIM] forged list MessageID %u (%s)\n", unsigned(s.forged_id), s.forged_dup ? K2_P("the sink's newest") : K2_P("fresh"));
    }
    if (s.refusals != g_st.lim_logged_ref) {
        g_st.lim_logged_ref = s.refusals;
        if (s.refusals != 0)
            K2LOG("[LIM] t=%u charger refused the Request to our list (%u of %u)\n", t, unsigned(s.refusals), unsigned(pd::kLimMaxRejects));
    }
    if (s.req_rdo == 0) g_st.lim_logged_rdo = 0;   // a detach cleared it: the next attach's first Request logs again
    else if (s.req_rdo != g_st.lim_logged_rdo) {
        g_st.lim_logged_rdo = s.req_rdo;
        K2LOG("[LIM] t=%u sink Request pos %u RDO 0x%08X: %u mW (limit %u mW)\n", t, unsigned(s.req_pos), unsigned(s.req_rdo),
              unsigned(s.req_mw), unsigned(s.limit_mw));
    }
    if (s.state != g_st.lim_logged) {
        g_st.lim_logged = s.state;
        if (s.state == pd::LimState::Off) K2LOG("[LIM] t=%u off: %s\n", t, pd::lim_why_name(s.why));
        else K2LOG("[LIM] t=%u %s\n", t, pd::lim_state_name(s.state));
    }
    if (!lim().armed() && !lim().sink_holds_forged()) g_st.lim_on = false;   // fed on until the sink has a real list again
}
}  // namespace detail
#endif  // K2_PDLIMIT

bool vconn_request() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only || sink().status().state != pd::SinkState::Ready || !emkra::vconn_switch_allowed(g_st.ra)) {
        K2LOG("[VCONN] request refused: cc=%u inline=%d sink state %u\n", unsigned(g_st.active_cc), int(inline_now()), unsigned(sink().status().state));
        return false;
    }
    const bool ok = g_st.vconn.request(systick::millis());
    K2LOG("[VCONN] request %s\n", ok ? K2_P("queued") : K2_P("refused: a swap is running"));
    if (ok) vconn_mark();
    return ok;
}

bool vconn_roundtrip() {
    if (g_st.active_cc == 0 || inline_now() || g_st.legacy_only || sink().status().state != pd::SinkState::Ready) {
        K2LOG("[VCONN] round trip refused: cc=%u inline=%d sink state %u\n", unsigned(g_st.active_cc), int(inline_now()), unsigned(sink().status().state));
        return false;
    }
    const bool ok = g_st.vconn.request(systick::millis(), true);
    g_st.vconn_give = ok;
    K2LOG("[VCONN] round trip %s (ra=%d)\n", ok ? K2_P("queued") : K2_P("refused: a swap is running"), int(g_st.ra));
    if (ok) vconn_mark();
    return ok;
}

bool data_reset() {
    if (g_st.active_cc == 0 || inline_now() || sink().status().state != pd::SinkState::Ready) return false;
    const bool ok = g_st.vconn.send_raw(14);
    K2LOG("[VCONN] Data_Reset %s\n", ok ? K2_P("queued") : K2_P("refused: TX slot busy"));
    return ok;
}

VconnInfo vconn_info() {
    VconnInfo v;
    v.state = std::uint8_t(g_st.vconn.state());
    v.why = std::uint8_t(g_st.vconn.why());
    v.applied = g_st.vconn_applied ? 1 : 0;
    v.swaps_rx = g_st.vconn.swaps_rx();
    v.active_cc = g_st.active_cc;
    cc_net_mv(v.cc1_mv, v.cc2_mv);
    return v;
}

bool send_sop_prime_frame(std::span<const std::uint8_t> tokens) {
    if (g_st.active_cc == 0) return false;
    if (!g_st.tx_allowed) {
        K2LOG("[FUSB302] SOP' TX refused (passive)\n");
        return false;
    }
    std::uint16_t header = 0;
    std::span<const std::uint8_t> objs;
    if (tokens.size() >= 10) {
        header = std::uint16_t(tokens[5] | (tokens[6] << 8));
        objs = tokens.subspan(7, tokens.size() - 10);
    }
    if (!fifo_write_tx(header, objs, tokens)) {
        // A NAK on a FIFO data byte is not retried by the I2C layer (the bytes would double). Seen so far: replies written 0.5 ms
        // after an SOP' message, mostly a Soft_Reset (2026-12-15; a rewrite 0.1 ms later NAKed again; cause unknown): back off,
        // flush the partial frame, write it again. At most 0.9 ms of waits, well inside
        // the source's 24-30 ms response window; without it the cable read missed its answer and an EPR entry failed "cable not
        // EPR capable" (Baseus 140W, 2026-12-15).
        static constexpr std::uint16_t kBackoffUs[] = {300, 600};
        bool ok = false;
        unsigned tries = 1, waited = 0;
        for (const std::uint16_t us : kBackoffUs) {
            systick::delay_us(us);
            waited += us;
            ++tries;
            if (wr(kControl0, kTxFlush) && fifo_write_tx(header, objs, tokens)) { ok = true; break; }
        }
        K2LOG("[FUSB302] SOP' TX FIFO write NAK: %u tries, %u us of back-off, %s\n", tries, waited, ok ? "sent" : K2_P("given up"));
        if (!ok) {
            wr(kControl0, kTxFlush);   // the next TX_START must not send the half frame
            return false;
        }
    }
    if (!wr(kControl0, kTxStart)) return false;
    if (inline_now()) iq().on_sopp_reply(systick::millis());
    return true;
}

// ---- cold logging & housekeeping (moved from fusb302.cpp for -Oz) ----

namespace {

inline constexpr std::uint32_t kIdentWaitTimeoutMs = 4000;
inline constexpr std::uint32_t kIdentSettleMs = 200;
inline constexpr std::uint32_t kIdentGoneMs = 2000;

void alone_handback() {
    g_st.ident_alone = false;
    g_st.ident_alone_hold = true;
    sink().detach();
    K2LOG("[ID] alone: line released\n");
}

}  // namespace

namespace detail {

[[gnu::noinline]] void log_pdo(int n, const pd::Pdo& p) {
    const int v = p.max_mv, vmin = p.min_mv, a = p.max_ma, w = int(round::mw_to_w(p.max_mw));
    using T = pd::PdoType;
    switch (p.type) {
        case T::Fixed:
            K2LOG("[PD]  PDO %d: FIXED %d.%02dV @ %d.%02dA (%dW)\n", n, v / 1000, (v % 1000) / 10,
                        a / 1000, (a % 1000) / 10, w);
            break;
        case T::Battery:
            K2LOG("[PD]  PDO %d: BATT %d-%dV @ %dW\n", n, vmin / 1000, v / 1000, w);
            break;
        case T::Variable:
            K2LOG("[PD]  PDO %d: VAR %d-%dV @ %d.%02dA\n", n, vmin / 1000, v / 1000, a / 1000,
                        (a % 1000) / 10);
            break;
        case T::Pps:
            K2LOG("[PD]  PDO %d: PPS %d.%dV-%d.%dV @ %d.%02dA (%dW)\n", n, vmin / 1000,
                        (vmin % 1000) / 100, v / 1000, (v % 1000) / 100, a / 1000, (a % 1000) / 10, w);
            break;
        case T::Avs:
            K2LOG("[PD]  PDO %d: AVS %d-%dV @ %d.%02dA (%dW)\n", n, vmin / 1000, v / 1000, a / 1000,
                        (a % 1000) / 10, w);
            break;
        default: break;
    }
}

[[gnu::noinline]] void log_epr_info(pd::EprInfo s) {
    switch (s) {
        case pd::EprInfo::Got:
            K2LOG("[PD] EPR caps info: list received (%d PDOs)\n", g_st.engine.epr_info.num_pdos);
            for (unsigned i = 0; i < g_st.engine.epr_info.num_pdos && i < g_st.engine.epr_info.pdos.size(); i++)
                K2LOG("[PD] EPR caps info: PDO%u raw=%08X\n", i + 1, unsigned(g_st.engine.epr_info.pdos[i].raw));
            break;
        case pd::EprInfo::Refused: K2LOG("[PD] EPR caps info: refused (Reject / Not_Supported)\n"); break;
        case pd::EprInfo::Timeout: K2LOG("[PD] EPR caps info: no answer\n"); break;
        default: break;
    }
}

[[gnu::noinline]] void log_ext(unsigned type) {
    const pd::ExtInfo& x = g_st.engine.ext;
    switch (type) {
        case pd::kExtSourceCapsExt:
            K2LOG("[PD] Source_Cap_Ext: VID=0x%04X PID=0x%04X XID=0x%08X FW=%d HW=%d PDP=%dW EPR=%dW\n",
                        x.caps_ext.vid, x.caps_ext.pid, unsigned(x.caps_ext.xid), x.caps_ext.fw,
                        x.caps_ext.hw, x.caps_ext.pdp_w, x.caps_ext.epr_pdp_w);
            break;
        case pd::kExtStatus:
            K2LOG("[PD] Status: temp=%dC input=0x%02X events=0x%02X tstat=%d pstat=0x%02X pstate=0x%02X\n",
                        x.status.internal_temp_c, x.status.present_input, x.status.event_flags, x.status.temp_status,
                        x.status.power_status, x.status.power_state);
            break;
        case pd::kExtBatteryCaps:
            K2LOG("[PD] Battery_Cap: design=%d.%dWh last_full=%d.%dWh\n", x.battery.design_dwh / 10,
                        x.battery.design_dwh % 10, x.battery.last_full_dwh / 10, x.battery.last_full_dwh % 10);
            break;
        case pd::kExtManufacturerInfo:
            K2LOG("[PD] Manufacturer_Info: VID=0x%04X PID=0x%04X \"%s\"\n", x.mfr.vid, x.mfr.pid,
                        x.mfr.name);
            break;
        case pd::kExtCountryCodes:
        case pd::kExtCountryInfo: {
            const auto a = g_st.engine.asked.answer(type == pd::kExtCountryCodes ? pd::kAskCountryCodes : pd::kAskCountryInfo);
            if (a.size() < 4) break;
            if (type == pd::kExtCountryCodes)
                K2LOG("[PD] Country_Codes: %u, the first %02X %02X (ASCII)\n", a[0], a[2], a[3]);
            else
                K2LOG("[PD] Country_Info: for %02X %02X (ASCII), %u B kept\n", a[0], a[1], unsigned(a.size()));
            break;
        }
        case pd::kExtPpsStatus:
            K2LOG("[PD] PPS_Status: %dmV %dmA ptf=%d omf=%d\n", x.pps.out_mv, x.pps.out_ma, x.pps.ptf,
                        x.pps.omf);
            break;
        default: K2LOG("[PD] Extended message 0x%02X\n", type); break;
    }
}

[[gnu::noinline]] void log_source_msg(std::uint16_t header, std::span<const std::uint8_t> p) {
    if (!(header & 0x100) || p.size() < 4) return;   // a sink's (inline)
    const unsigned type = header & 0x1F;
    if (type == pd::kDataAlert) {
        const unsigned t = p[3];   // Alert Data Object bits 31..24
        K2LOG("[PD] Alert from the source: battery=%u ocp=%u otp=%u opcond=%u input=%u ovp=%u ext=%u (event %u)\n", (t >> 1) & 1, (t >> 2) & 1,
              (t >> 3) & 1, (t >> 4) & 1, (t >> 5) & 1, (t >> 6) & 1, t >> 7, p[0] & 0xFu);
        return;
    }
    if (type == pd::kDataBatteryStatus) {
        const pd::BatteryStatus& b = g_st.engine.ext.battery_status;
        K2LOG("[PD] Battery_Status: present=%u invalid_ref=%u state=%u (0 charging 1 discharging 2 idle 3 unknown) charge=0x%04X x 0.1 Wh (FFFF unknown)\n",
              unsigned(b.present), unsigned(b.invalid_ref), unsigned(b.charging), unsigned(b.present_dwh));
        return;
    }
    const pd::SourceInfo s = pd::parse_source_info(p);
    K2LOG("[PD] Source_Info: max=%uW present=%uW reported=%uW guaranteed_port=%u, SIDO2=%u (0 = the rest is unknown): dps=%u max_half_w=%u "
          "guaranteed_half_w=%u\n", s.max_w, s.present_w, s.reported_w, unsigned(s.guaranteed_port), unsigned(s.two), unsigned(s.dps),
          s.max_half_w, s.guaranteed_half_w);
}

[[gnu::noinline]] void log_asks(unsigned asked) {
    const pd::SourceReadout& r = g_st.engine.asked;
    for (unsigned q = 0; q < pd::kAskCount; q++)
        if (((asked >> q) & 1) && !r.len[q])   // an answer has its own line
            K2LOG("[PD] question %u (0 Source_Info 1 Status 2 Battery_Cap 3 Battery_Status 4 Country_Codes 5 Country_Info): %u "
                  "(1 no answer 2 not supported 3 rejected)\n", q, unsigned(r.ask[q]));
}

[[gnu::noinline]] void log_cable(const pd::Emarker& e) {
    K2LOG("[EMARK] SOP%s PD%s, VDO v%d, latency %s, %s%s, EPR=%d\n", e.sop == 1 ? "'" : "''",
                e.spec_rev == 1 ? "2.0" : "3.x", e.vdo_version, e.latency_str, e.termination_str,
                e.type_c_plug ? K2_P(", Type-C plug") : "", e.epr_capable);
    if (e.vdo2_valid)
        K2LOG("[EMARK] Active VDO2: max %dC, shutdown %dC, U3 power %d, USB4=%d, lanes=%d, gen2=%d, optical=%d\n",
                    e.max_temp_c, e.shutdown_temp_c, e.u3_power, e.usb4_supported, e.usb_lanes, e.usb_gen2,
                    e.optical_isolated);
    if (g_st.engine.cable_thunderbolt()) K2LOG("[EMARK] Cable advertises Thunderbolt SVID 0x8087\n");
}

void log_vdm(std::uint16_t header, std::span<const std::uint8_t> payload) {
    if (payload.size() < 4) return;
    const std::uint32_t hdr = payload[0] | (payload[1] << 8) | (payload[2] << 16) | (std::uint32_t(payload[3]) << 24);
    const unsigned cmd_type = (hdr >> 6) & 3, cmd = hdr & 0x1F;
    const pd::VdmInfo& v = (header >> 8) & 1 ? g_st.engine.vdm : g_st.engine.sink_vdm;
    K2LOG("[VDM] hdr=0x%08X SVID=0x%04X (%s) type=%u cmd=%u\n", unsigned(hdr), unsigned(hdr >> 16),
                pd::svid_name(hdr >> 16).c_str(), cmd_type, cmd);
    if (cmd_type == 1 && cmd == 3)   // Discover Modes: the mode VDOs as sent
        for (std::size_t i = 4; i + 3 < payload.size(); i += 4)
            K2LOG("[VDM] Mode %d=0x%08X\n", int(i / 4), unsigned(k2::le::get32(&payload[i])));
    if (cmd_type != 1 || (hdr >> 16) != pd::kSvidPd) return;
    if (cmd == 1 && v.identity.valid) {
        K2LOG("[VDM] Identity: VID=0x%04X (%s) PID=0x%04X bcd=0x%04X%s%s\n", v.identity.vid,
                    v.identity.vendor.c_str(), v.identity.pid, v.identity.bcd, v.identity.model ? K2_P(" model=") : "",
                    v.identity.model ? v.identity.model : "");
        for (std::size_t i = 4; i + 3 < payload.size(); i += 4) {
            const std::uint32_t w = payload[i] | (payload[i + 1] << 8) | (payload[i + 2] << 16) |
                                    (std::uint32_t(payload[i + 3]) << 24);
            K2LOG("[VDM] Identity VDO%d=0x%08X\n", int(i / 4), unsigned(w));
        }
    } else if (cmd == 2) {
        for (int i = 0; i < v.num_svids; i++)
            K2LOG("[VDM] SVID %d: 0x%04X (%s)\n", i + 1, v.svids[i], pd::svid_name(v.svids[i]).c_str());
    }
}

void log_trigger(const pd::Choice& c, pd::Err e) {
    const pd::Plan& p = sink().plan();
    if (e == pd::Err::Ok)
        K2LOG("[PD] t=%u Trigger pos %d (asked %d mV %d mA) -> %d mV %d mA RDO 0x%08X session %u: ok\n",
                    unsigned(systick::millis()), c.pos, c.mv, c.ma, p.mv, p.ma, unsigned(p.rdo),
                    unsigned(g_st.session.id()));
    else
        K2LOG("[PD] Trigger pos %d (asked %d mV %d mA): %s\n", c.pos, c.mv, c.ma, pd::err_name(e));
}

void log_boot_notes() {
    for (unsigned i = 0; i < g_st.boot_note_n; i++)
        K2LOG("[BOOT] t=%u %s=0x%02X\n", unsigned(g_st.boot_notes[i].ms), g_st.boot_notes[i].kind == 0 ? "sw0" : "cc", unsigned(g_st.boot_notes[i].val));
    for (unsigned i = 0; i < g_st.readback_n; i++)
        K2LOG("[BOOT] t=%u sw0 readback=0x%02X\n", unsigned(g_st.readbacks[i].ms), unsigned(g_st.readbacks[i].val));
    K2LOG("[BOOT] cc write trace: %u kept, %u more not kept; Rd pin 0x%X inherited %u\n", g_st.boot_note_n, g_st.boot_note_lost,
          unsigned(g_st.pin_rd), unsigned(g_st.rd_inherited));
}

void iq_report() {
    if (!g_st.iq_inited) return;
    const pd::IqStatus& s = iq().status();
    if (s.closed != g_st.iq_closed) {
        g_st.iq_closed = s.closed;
        K2LOG("[IQ] t=%u Q %s id %u try %u: %s (device msgs %u, GoodCRC %u, charger msgs %u)\n", unsigned(systick::millis()),
              pd::iq_step_name(s.q.step), unsigned(s.q.id), unsigned(s.q.attempt), pd::iq_result_name(s.q.result),
              unsigned(s.q.dev_msgs), unsigned(s.q.dev_goodcrc), unsigned(s.q.src_msgs));
    }
    if (s.phase == g_st.iq_phase && s.step == g_st.iq_step) return;
    g_st.iq_phase = s.phase;
    g_st.iq_step = s.step;
    pdtrace::mark(pdtrace::kMarkInterrogate,
                  std::uint16_t(unsigned(s.phase) | unsigned(s.step) << 4 | unsigned(s.why) << 8 | unsigned(s.match) << 12),
                  std::uint16_t(s.asked_mask | s.ok_mask << 8));
    K2LOG("[IQ] t=%u %s, step %s\n", unsigned(systick::millis()), pd::iq_phase_name(s.phase), pd::iq_step_name(s.step));
    if (!pd::iq_finished(s.phase)) return;
    if (s.why == pd::IqWhy::SourceResets) {
        K2LOG("[IQ] the charger Hard Resets when it is asked: asking this charger is not possible, stopped after the first reset\n");
    }
    if (s.why == pd::IqWhy::SourceRestarts) {
        K2LOG("[IQ] the charger renegotiates when it is asked: asking this charger is not possible, stopped at the first restart\n");
    }
    K2LOG("[IQ] end %s (%s)\n", pd::iq_phase_name(s.phase), pd::iq_why_name(s.why));
    K2LOG("[IQ] contract %s: asked 0x%02X answered 0x%02X refused 0x%02X silent 0x%02X\n", pd::iq_match_name(s.match),
          unsigned(s.asked_mask), unsigned(s.ok_mask), unsigned(s.refused_mask), unsigned(s.silent_mask));
    K2LOG("[IQ] counts: %u sent, %u device GoodCRC, resets %u sent %u seen\n", unsigned(s.sent), unsigned(s.dev_acks),
          unsigned(s.resets_sent), unsigned(s.resets_seen));
    K2LOG("[IQ] contracts: first pos %u RDO 0x%08X PDO 0x%08X, second pos %u RDO 0x%08X PDO 0x%08X\n", unsigned(s.first.pos),
          unsigned(s.first.rdo), unsigned(s.first.src_pdo), unsigned(s.second.pos), unsigned(s.second.rdo), unsigned(s.second.src_pdo));
    K2LOG("[IQ] answers: id %04X:%04X, %u sink PDOs, ext %u bytes, revision 0x%08X, %u SVIDs, %u modes\n", unsigned(s.id.vid),
          unsigned(s.id.pid), unsigned(s.num_sink_pdos), unsigned(s.sink_ext_len), unsigned(s.revision), unsigned(s.num_svids),
          unsigned(s.num_modes));
    K2LOG("[IQ] late 0x%02X, %u EPR sink PDOs%s\n", unsigned(s.late_mask), unsigned(s.num_epr_pdos), s.epr_partial ? K2_P(" (first chunk only)") : "");
    if (s.spoof)
        K2LOG("[IQ] spoof: SOP' cable queried %u times (charger or device), %u replies, real cable answered %u\n", unsigned(s.sopp_queries),
              unsigned(s.sopp_replies), unsigned(s.sopp_real));
}

pd::RereadLink reread_link() {
    return {.contract = sink().status().state == pd::SinkState::Ready,
            .pdos = std::uint8_t(g_st.engine.caps.valid ? g_st.engine.caps.num_pdos : 0),
            .rev = std::uint8_t(g_st.engine.caps.valid ? g_st.engine.caps.spec_rev : 0),
            .svids = std::span<const std::uint16_t>(g_st.engine.vdm.svids.data(), g_st.engine.vdm.num_svids),
            .hold = sink().chain_active(systick::millis()),   // a message of ours in the source's re-announce slot draws its Hard Reset
            .settled = chain_settled()};
}

void reread_housekeeping(std::uint32_t now) {
    if (!reread_running() && g_st.reread_log_pending) {
        g_st.reread_log_pending = false;
        const pd::RereadStatus& rs = reread().status();
        g_st.engine.usb.on_modes_silent(rs.modes_silent);
        const unsigned held = g_st.engine.caps.valid ? g_st.engine.caps.num_pdos : 0;
        pdtrace::mark(pdtrace::kMarkReread, std::uint16_t(0x8000 | (rs.skipped_mask << 8) | rs.ok_mask),
                      std::uint16_t((rs.avs_seen ? 0x8000 : 0) | (rs.caps_rx << 8) | rs.pdos_last));
        K2LOG("[REREAD] %s ok=0x%02X skipped=0x%02X notsup=0x%02X caps_rx=%u pdos %u -> %u (last list %u) avs=%d attach_failed=%d\n",
              rs.state == pd::RereadState::Aborted ? K2_P("aborted") : "done", unsigned(rs.ok_mask), unsigned(rs.skipped_mask),
              unsigned(rs.notsup_mask), unsigned(rs.caps_rx), unsigned(rs.pdos_before), held, unsigned(rs.pdos_last), int(rs.avs_seen), int(rs.attach_failed));
        log_asks(rs.asked);
        // An attach run that failed or was aborted made nothing worth keeping; the survey's wire run never made the attach, so
        // stopping its questions (a load, a tool, a source Soft_Reset) keeps the linger (HW 2026-12-03: the woken attach went dark).
        const bool nothing = !g_st.reread_wire && (rs.attach_failed || rs.state == pd::RereadState::Aborted);
        g_st.reread_wire = false;
        g_st.reread_release_at = nothing ? now : now + kRereadLingerMs;
    }
    if (g_st.run_owner && (g_st.reread_owns_rd || g_st.reread_made_contract)) {
        g_st.reread_release_at = now + kRereadLingerMs;
        return;
    }
    if ((g_st.reread_owns_rd || g_st.reread_made_contract) && !reread_running() && !g_st.reread_log_pending &&
        !ident_running() && !g_st.ident_wait &&
        std::int32_t(now - g_st.reread_release_at) >= 0) {
        const pd::SinkStatus& ss = sink().status();
        const bool quiet = ss.state == pd::SinkState::Idle || ss.state == pd::SinkState::Ready || ss.state == pd::SinkState::Failed;
        if (!quiet) return;
        if (ss.state == pd::SinkState::Ready && ss.pos != 1) {
            sink().release(now);
            return;
        }
        K2LOG("[REREAD] attach released: contract %d, Rd %d\n", int(g_st.reread_made_contract), int(g_st.reread_owns_rd));
        if (g_st.ident_result_valid && g_st.ident_session == g_st.session.id() && ident().status().dual_role != 0)
            g_st.ident_alone_hold = true;
        if (g_st.reread_owns_rd) set_rd_for_run(false, false);
        g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
        g_st.reread_made_contract = false;
        g_st.legacy_only = false;
        sink().detach();
    }
}

void ident_wait_refuse() {
    if (!g_st.ident_wait) return;
    g_st.ident_wait = false;
    K2LOG("[ID] alone: no Ready contract within %u ms, Identify not sent (sink state %d)\n",
          unsigned(systick::millis() - g_st.ident_wait_at), int(sink().status().state));
    if (g_st.ident_alone) alone_handback();
}

void ident_result_gate(std::uint32_t now) {
    if (g_st.wait_kind == raguard::WaitKind::NoSource || g_st.wait_kind == raguard::WaitKind::ChargerWaiting) {
        if (!g_st.ident_gone_timing) { g_st.ident_gone_timing = true; g_st.ident_gone_since = now; }
        if (now - g_st.ident_gone_since >= kIdentGoneMs) {
            g_st.ident_result_valid = false;
            g_st.ident_alone_hold = false;
            g_st.ident_num_svids = 0;
            g_st.ident_gone_timing = false;
        }
    } else g_st.ident_gone_timing = false;
}

void ident_service(std::uint32_t now2) {
    if (g_st.ident_wait) {
        const bool ready = !inline_now()
                           && sink().status().state == pd::SinkState::Ready && g_st.session.fresh() && g_st.active_cc != 0;
        if (ready && g_st.ident_ready_at == 0) g_st.ident_ready_at = now2;
        if (ready && now2 - g_st.ident_ready_at >= kIdentSettleMs) {
            g_st.ident_wait = false;
            g_st.ident_session = g_st.session.id();
            g_st.ident_result_valid = true;
            g_st.ident_alone_hold = false;
            ident_begin(now2);
            g_st.ident_was_running = true;
            K2LOG("[ID] alone: Ready contract after %u ms, Identify started\n", unsigned(g_st.ident_ready_at - g_st.ident_wait_at));
        } else if (now2 - g_st.ident_wait_at >= kIdentWaitTimeoutMs) {
            ident_wait_refuse();
        }
    }
    if (g_st.ident_was_running && !ident_running()) {
        g_st.ident_was_running = false;
        const pd::IdStatus& st = ident().status();
        const pd::VdmInfo& iv = inline_now() && g_st.engine.sink_vdm.num_svids ? g_st.engine.sink_vdm : g_st.engine.vdm;
        g_st.ident_identity = g_st.engine.vdm.identity.valid ? g_st.engine.vdm.identity : g_st.engine.sink_vdm.identity;
        g_st.ident_ext = g_st.engine.ext;
        g_st.ident_num_svids = std::min<std::uint8_t>(iv.num_svids, std::uint8_t(g_st.ident_svids.size()));
        for (std::uint8_t i = 0; i < g_st.ident_num_svids; i++) g_st.ident_svids[i] = iv.svids[i];
        K2LOG("[ID] result: state %d ok 0x%03X skipped 0x%03X retries %u why %d drp 0x%X ext %u\n", int(st.state), unsigned(st.ok_mask),
              unsigned(st.skipped_mask), unsigned(st.retries), int(st.why), unsigned(st.dual_role), unsigned(st.sink_ext_len));
        if (g_st.ident_alone) {
            g_st.engine.vdm = {};
            g_st.engine.ext = {};
            alone_handback();
        }
    }
    if (g_st.ident_owns_rd && !ident_running() && !g_st.ident_wait) {
        g_st.ident_owns_rd = false;
        if (g_st.rd_start) {
            set_rd_for_run(false, false);
            K2LOG("[ID] alone attach released: Rd off\n");
        }
    }
}

pd::Err answer_prepared(std::uint32_t now) {
    pd::Choice& c = g_st.prep_choice;
    if (c.pos <= 7) c.pos = pd::same_offer(g_st.engine.caps, c, g_st.prep_raw);
    return c.pos ? sink().answer_caps(c, now) : sink().answer_5v(0, now);   // not offered: 5 V, a later list may have it
}

pd::Err request_inner(const pd::Choice& c, bool over_load) {
    if (g_st.legacy_only) return pd::Err::Busy;
    if (const pd::TriggerRefusal r = trigger_refusal(); r != pd::TriggerRefusal::None) {
        if (!over_load || !pd::over_load_allowed(over_load_facts())) {
            K2LOG("[PD] trigger refused: inline (%s)\n", pd::trigger_refusal_name(r));
            return pd::Err::Inline;
        }
        K2LOG("[PD] trigger over-load: far sink attached, no far PD message this attach (lab only)\n");
    }
    if (g_st.active_cc == 0) return pd::Err::NoCaps;
    if (sink().hv_lock() && c.pos > 1) {
        K2LOG("[LOOP] request pos %d %d mV refused: 5V lock\n", c.pos, c.mv);
        return pd::Err::OverCap;
    }
    if (ident_running() || probe_running() || g_st.prep.active()) return pd::Err::Busy;
    if (!g_st.session.fresh()) {
        K2LOG("[PD] Trigger refused: no Source_Capabilities in this attach (session %u)\n",
                    unsigned(g_st.session.id()));
        return pd::Err::NoCaps;
    }
    if (!g_st.caps_acked && sink().status().state != pd::SinkState::Ready && g_st.engine.caps.valid && c.pos != 0 && c.pos <= g_st.engine.caps.num_pdos) {
        const pd::Pdo& d = g_st.engine.caps.pdos[c.pos - 1];
        g_st.prep_choice = c;
        g_st.prep_raw = d.raw;
        if (d.type == pd::PdoType::Fixed || !c.mv) g_st.prep_choice.mv = d.max_mv;
        g_st.prep.start(systick::millis(), g_st.caps_count, false);
        K2LOG("[PD] Trigger pos %d %d mV %d mA: preparing (last caps not ACKed)\n", c.pos, c.mv, c.ma);
        return pd::Err::Ok;
    }
    const pd::Err e = sink().trigger(c, systick::millis());
    log_trigger(c, e);
    trace_sink();
    return e;
}

}  // namespace detail

bool rp_on_line() {
    if (g_st.active_cc != 0) return true;
    std::uint8_t sw0 = 0, mdac = 0;
    if (!rd(kSwitches0, sw0) || !rd(kMeasure, mdac)) return false;
    const std::uint8_t pd_bits = std::uint8_t(sw0 & (kPdwn1 | kPdwn2));
    wr(kMeasure, kMdac210mV);
    bool seen = false;
    for (const std::uint8_t meas : {kMeasCc1, kMeasCc2}) {
        wr(kSwitches0, std::uint8_t(pd_bits | meas));
        delay_ms(5);   // MEAS_CC settle, real ms (2 nominal was ~5.6 real)
        std::uint8_t st = 0;
        if (rd(kStatus0, st) && (st & kComp)) seen = true;
    }
    wr(kSwitches0, sw0);
    wr(kMeasure, mdac);
    return seen;
}

void set_inline(bool on, bool load) {
    g_st.inline_load = load;
    if (on == g_st.is_inline) return;
    g_st.is_inline = on;
    if (on) { ident_wait_refuse(); emark_keep_log(g_st.emark_keep.drop_inline()); }
    apply_rd();
    g_st.cc_sink_mv.set(-1);
    g_st.detach.inline_begin();
    pdtrace::link(g_st.is_inline, false);
    usb::log(on ? K2_P("[PD] Inline: real sink attached, active operations need confirm\n")
                : K2_P("[PD] Inline cleared\n"));
}

void set_wait_kind(raguard::WaitKind kind) {
    g_st.wait_kind = kind;
    // The toggle outlives the attach (our Rd voids the trace: Unknown); an empty port or a steady Rp ends it.
    if (kind == raguard::WaitKind::DualRolePort) {
        // the verdict flaps to NoSource while a probed line is blanked: named again only after 10 s without it
        const std::uint32_t now = systick::millis();
        if (g_st.drp_ms == 0 || now - g_st.drp_ms >= 10000) K2LOG("[PD] Dual-role port on CC: its Rp comes and goes\n");
        g_st.drp_ms = now | 1;
        g_st.drp_seen = true;
    }
    else if (kind == raguard::WaitKind::NoSource || kind == raguard::WaitKind::ChargerWaiting) g_st.drp_seen = false;
    ident_result_gate(systick::millis());
}
raguard::WaitKind wait_kind() { return g_st.wait_kind; }
bool source_is_drp() {
    return g_st.drp_seen ||
           (g_st.engine.caps.valid && g_st.engine.caps.num_pdos && pd::id_pdo_drp(g_st.engine.caps.pdos[0].raw));
}
bool caps_this_attach() { return g_st.session.fresh(); }
bool list_left() { return g_st.caps_acked && g_st.session.fresh() && sink().status().state == pd::SinkState::Idle && !own_rd(); }

void unit_detach() {
    listen_lost();
    g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
    g_st.reread_made_contract = false;
    reread().abort();
    g_st.prep.abort();
    const bool pinned = g_st.pin_rd != 0;   // a K2 on the brick's VBUS: opening the path would be the Rd glitch that killed it (hardware 2026-11-06)
    self_power_leave();
    set_rd_for_run(false, true);
    sink().note_own_cut();
    g_st.rd_op = false;
    g_st.rd_gate.reset();
    reset_contract_linger();
    apply_rd();
    if (!pinned) cc_open_begin(pd::kDetachDarkMs + kCcOpenSlackMs);   // the unit gap is a detach too: held for the caller's longest dark wait (unit_attach closes it)
    sink().detach();
    g_st.legacy_only = false;
    g_st.detach.reset();
    g_st.engine.reset_source();
    g_st.new_source = true;
    g_st.pd_traffic = false;
    g_st.last_rx_ms = systick::millis();
    usb::log(K2_P("[PD] Unit detach: Rd off, sink forgotten\n"));
}
void unit_attach(bool legacy) {
    listen_lost();
    g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
    g_st.reread_made_contract = false;
    g_st.legacy_only = legacy;
    self_power_restore();
    sink().note_own_cut();
    sink().detach();
    g_st.detach.reset();
    g_st.engine.reset_source();
    g_st.new_source = true;
    g_st.pd_traffic = false;
    g_st.last_rx_ms = systick::millis();
    if (legacy && !g_st.sop_prime_hook) {
        g_st.crc.reset();
        if (g_st.crc_on) { g_st.crc_on = false; write_sw1(); }
    }
    set_rd_for_run(true, false);
    usb::log(legacy ? K2_P("[PD] Unit attach: PD-silent\n") : K2_P("[PD] Unit attach: PD\n"));
}
void try_other_line_once() { g_st.other_try_until = (systick::millis() + kAttachTryMs) | 1u; }   // never 0 = no try
void unit_hold(bool legacy) {
    listen_lost();
    g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
    g_st.reread_made_contract = false;
    reread().abort();
    g_st.prep.abort();
    g_st.legacy_only = legacy;
    sink().note_own_cut();
    sink().detach();
    g_st.hold_tx = 0;
    if (!legacy) sink().soft_reset(systick::millis(), true);
    g_st.detach.reset();
    g_st.engine.reset_source();
    g_st.new_source = true;
    g_st.pd_traffic = false;
    g_st.last_rx_ms = systick::millis();
    usb::log(legacy ? K2_P("[PD] Unit hold: PD-silent, Rd kept\n") : K2_P("[PD] Unit hold: Soft_Reset, Rd kept\n"));
}
bool rd_for_run(bool on) {
    if (on) g_st.run_left_contract = false;   // a new owner of the line; run_left_mark() is the charger test's end alone
    listen_lost();
    g_st.reread_owns_rd = false; g_st.ident_owns_rd = false;
    g_st.reread_made_contract = false;
    if (g_st.ra && !g_st.ra_port) {   // the port cable's Ra is not a run's: `pd release` and a run's end leave it
        g_st.ra_run = on;
        if (!on) ra_set(false);
    }
    return set_rd_for_run(on, false);
}
void run_left_mark() { g_st.run_left_contract = true; }
void rd_for_run_pause() {
    listen_lost(); g_st.reread_owns_rd = false; g_st.ident_owns_rd = false; g_st.reread_made_contract = false;
    set_rd_for_run(false, true);
    cc_open_begin(pd::kRdOffGapMs + kCcOpenSlackMs);   // the Rd off is not a detach while the Ra or the switches load the line: open it for the gap
}
bool rd_for_run_on() { return g_st.rd_start; }

// ---- lab listen attach (pd::Listen, include/k2/pd/pd_listen.hpp) ----
namespace {
void listen_end_log(const char* how) {
    K2LOG("[LISTEN] End: %s after %u frames (window %u s, port label %u, VBUS %d mV), Rd off, passive idle\n", how, unsigned(g_st.listen.frames()),
          unsigned(g_st.listen.secs()), unsigned(g_st.listen.port()), int(g_st.vbus_mv.get()));
}
// The window opens: Rd on with Auto-CRC off and the passive CONTROL1 (ENSOP1 ENSOP2 RX_FLUSH ENSOP1DB ENSOP2DB; plain SOP has no enable
// bit and is always received), the TX choke point shut. Called once the detach wait is over, or at once for no_detach.
void listen_rd_on() {
    g_st.listen_wiring = true;
    unit_attach(true);
    g_st.listen_wiring = false;
    g_st.crc_on = false;
    g_st.tx_allowed = false;
    write_sw1();
    flush_rx();
}
}  // namespace
namespace detail {
// Another owner took the unit's Rd (a charger-test START, an attach, a hold): the window is over and the wire is theirs.
void listen_lost() {
    if (g_st.listen_wiring || !g_st.listen.running()) return;
    g_st.listen.lost();
    g_st.tx_allowed = false;
    listen_end_log(pd::listen_end_name(g_st.listen.end()));
}
// poll(): the window runs out; the Rd goes off and the idle passive scan takes over (it re-attaches whatever is plugged in).
void listen_tick() {
    // The e-marker spoof, the Ra mode or an inline link came along: Auto-CRC or the Rd would no longer be ours alone.
    const bool foreign = g_st.sop_prime_hook != nullptr || g_st.ra || inline_now();
    if (foreign) g_st.listen.lost();
    // The detach wait: Rd stays off until the source's VBUS is gone (or 1.5 s), then it comes on and the window opens.
    if (!foreign && g_st.listen.dropping()) {
        const std::int32_t vbus = g_st.vbus_mv.get();
        if (g_st.listen.settle(systick::millis(), vbus)) {
            listen_rd_on();
            K2LOG("[LISTEN] Rd on, VBUS %d mV after %u ms (%s), window %u s, Auto-CRC off, SOP/SOP'/SOP'' received, nothing transmitted\n",
                  int(vbus), unsigned(g_st.listen.dropped_ms()), pd::listen_drop_name(g_st.listen.drop()), unsigned(g_st.listen.secs()));
        }
        return;
    }
    if (!foreign && g_st.listen.tick(systick::millis())) return;
    g_st.tx_allowed = false;
    listen_end_log(pd::listen_end_name(g_st.listen.end()));
    g_st.listen_wiring = true;
    unit_detach();
    g_st.listen_wiring = false;
}
}  // namespace detail

pd::ListenRefusal listen_start(std::uint8_t secs, std::uint8_t port, const pd::ListenFacts& remote, bool detach) {
    pd::ListenFacts f = remote;
    f.ports_busy = f.ports_busy || g_st.cmd_detached || g_st.run_owner || busy_why() != pd::BusyWhy::None || g_st.rd_start || g_st.rd_op || g_st.ident_wait ||
                   g_st.ident_owns_rd || g_st.reread_owns_rd || g_st.reread_made_contract || reread_running() || probe_running() ||
                   g_st.prep.active() || g_st.hr_tool_armed || g_st.cable_read
#if K2_HOST_REPORT
                   || g_st.lh != nullptr
#endif
        ;
    f.inline_mode = f.inline_mode || inline_now();
    f.rd_pinned = f.rd_pinned || g_st.pin_rd != 0;
    f.spoof_armed = f.spoof_armed || g_st.sop_prime_hook != nullptr || g_st.ra;
    const pd::ListenRefusal r = g_st.listen.start(systick::millis(), secs, port, f, detach);
    if (r != pd::ListenRefusal::None) {
        K2LOG("[LISTEN] Refused: %s\n", pd::listen_refusal_name(r));
        return r;
    }
    // A real detach first: Rd off (SWITCHES0 pull-downs cleared, both CC lines open) and held off until the source's VBUS has dropped
    // (poll() -> listen_tick()); a source in a contract keeps it and stays silent when Rd only blinks (hardware 2026-11-18). Then
    // Rd comes back with Auto-CRC off: the source finds no GoodCRC for its caps, hard-resets and queries its cable again, which is
    // what the window is for. The unit's legacy mode keeps the TX choke point shut and the engine quiet.
    g_st.listen_wiring = true;
    unit_detach();
    g_st.listen_wiring = false;
    g_st.tx_allowed = false;
    if (!detach) {
        listen_rd_on();
        K2LOG("[LISTEN] Start: %u s, port label %u, no detach: Rd on, VBUS %d mV, Auto-CRC off, SOP/SOP'/SOP'' received, nothing transmitted\n",
              unsigned(g_st.listen.secs()), unsigned(g_st.listen.port()), int(g_st.vbus_mv.get()));
        return r;
    }
    K2LOG("[LISTEN] Start: %u s, port label %u, detach: Rd off, VBUS %d mV, waiting for vSafe0V (max %u ms), nothing transmitted\n",
          unsigned(g_st.listen.secs()), unsigned(g_st.listen.port()), int(g_st.vbus_mv.get()), unsigned(pd::kListenDropMaxMs));
    return r;
}
void listen_stop() {
    if (!g_st.listen.running()) return;
    g_st.listen.stop();
    g_st.tx_allowed = false;
    listen_end_log(pd::listen_end_name(g_st.listen.end()));
    g_st.listen_wiring = true;
    unit_detach();
    g_st.listen_wiring = false;
}
bool listen_active() { return g_st.listen.running(); }
const pd::Listen& listen_status() { return g_st.listen; }
std::uint8_t idle_wake_line() { return g_st.idle_wake.line(); }
std::int32_t open_cc_mv(std::uint8_t line) { return rdseek().open_mv(line); }

std::uint32_t cable_seq() { return g_st.engine.cable_acks; }
std::uint32_t session() { return g_st.session.id(); }
std::uint8_t source_gen() { return g_st.engine.source_gen; }
const pd::CableLimits& physical_cable() {
    static constexpr pd::CableLimits unknown;
    if (g_st.physical_session == g_st.session.id()) return g_st.physical_valid ? g_st.physical_cable : unknown;
    if (g_st.emark_keep.live(systick::millis(), inline_now())) {   // the K2's own gap: the reading it took before it stands
        static pd::CableLimits kept{0, 0, false};
        kept = {g_st.emark_keep.mv(), g_st.emark_keep.ma(), true};
        return kept;
    }
    return g_st.rd_start && g_st.scanned_valid ? g_st.scanned_cable : unknown;
}
const pd::Revision& source_revision() { return g_st.engine.ext.revision; }

std::uint32_t typec_ma() {
    if (g_st.active_cc == 0) return 0;
    return pd::typec_only_ma(systick::millis() - g_st.attach_ms, g_st.session.fresh(), g_st.bc_max, inline_now(), g_st.pd_traffic);
}
bool pd_traffic() { return g_st.active_cc != 0 && g_st.pd_traffic; }
bool pd_seen_attach() { return g_st.active_cc != 0 && g_st.pd_seen_attach; }

pd::TriggerRefusal trigger_refusal() {
    if (g_st.active_cc == 0) return inline_now() ? pd::TriggerRefusal::Inline : pd::TriggerRefusal::None;
    return pd::can_trigger({inline_now(), g_st.detach.sink_was_seen(), far_sink_heard()});
}

pd::OverLoadFacts over_load_facts() {
    const bool far_req = far_sink_heard();
    return {inline_now() || g_st.detach.sink_was_seen() || far_req,
            far_req || g_st.engine.sink_ctl_seen || g_st.engine.sink.valid || g_st.engine.sink_vdm.num_svids != 0};
}

pd::Err sink_request(const pd::Choice& c, bool confirmed, bool over_load) {
    (void)confirmed;
    const pd::Err e = request_inner(c, over_load);
    if (e == pd::Err::Ok) { reread_take_over(); g_st.run_left_contract = false; }   // a user Request: the contract is theirs now
    return e;
}
void sink_release() {
    g_st.prep.abort();
    sink().release(systick::millis());
}
void sink_in_use() { g_st.in_use.touch(systick::millis()); }
void sink_keepalive_silence(pd::KaSilence k) { sink().silence_keepalive(k, systick::millis()); }
bool sink_hard_reset(bool lab_inline) {
    if ((inline_now() && !lab_inline) || g_st.active_cc == 0) {
        K2LOG("[PD] Hard Reset refused (no CC / inline)\n");
        return false;
    }
    g_st.hr_tool_armed = true;
    sink().hard_reset(systick::millis());
    emark_keep_k2_off();   // the source cycles VBUS for our Hard Reset: the same plug and cable
    return true;
}
void sink_set_cap(std::uint32_t mv) { sink().set_cap_mv(mv); }
void sink_set_hv_lock(bool on) {
    if (on == sink().hv_lock()) return;
    if (on) g_st.prep.abort();
    sink().set_hv_lock(on, systick::millis());
    trace_sink();
}
void sink_set_vbus_external(bool on) { sink().set_vbus_external(on, systick::millis()); }
void sink_cap_override(const std::uint32_t* pdos, std::uint8_t n, const std::uint32_t* epr, std::uint8_t ne) {
    sink().set_sink_cap_override(pdos, n);
    sink().set_sink_epr_override(epr, ne);
}

const pd::SinkStatus& sink_status() { return sink().status(); }
const pd::XiaomiTrace& xiaomi_trace() { return sink().xiaomi_trace(); }
pd::Err epr_info_request(bool force) { return sink().request_epr_info(systick::millis(), force); }
const pd::SourceCaps& epr_info_list() { return g_st.engine.epr_info; }
pd::Err apple_read_start() { return sink().arm_apple_read(systick::millis()); }
const pd::AppleInfo& apple_info() { return sink().apple_info(); }
bool apple_armed() { return sink().apple_armed(); }

#if K2_OPPO_PROBE
pd::oppo::Refusal oppo_gate(pd::oppo::Facts f, bool need_5v) {
    // The driver's own owners join the caller's facts: another PD engine, a listen window, the Apple readout, an inline link.
    const pd::SinkStatus& s = sink().status();
    f.engine_busy = f.engine_busy || ident_running() || g_st.ident_wait || probe_running() || reread_running() || g_st.prep.active() ||
                    sink().apple_armed();
    f.ports_busy = f.ports_busy || listen_active();
    f.inline_mode = f.inline_mode || inline_now() || g_st.legacy_only;
    f.trigger_refusal = f.trigger_refusal || trigger_refusal() != pd::TriggerRefusal::None;
    f.answers_sop = f.answers_sop && sink().answers_sop();
    f.contract = s.state == pd::SinkState::Ready;
    f.five_v = !need_5v || (!s.epr_mode && s.mv != 0 && s.mv <= pd::kVsafe5vMv);
    f.running = sink().oppo_running();
    return pd::oppo::refusal(f);
}

pd::oppo::Refusal oppo_start(const pd::oppo::Config& c, const pd::oppo::Facts& f) {
    pd::oppo::Refusal why = oppo_gate(f, true);
    if (why == pd::oppo::Refusal::None) {
        switch (sink().oppo_start(c, systick::millis())) {
            case pd::Err::Ok: break;
            case pd::Err::Inline: why = pd::oppo::Refusal::Inline; break;
            case pd::Err::NoCaps: why = pd::oppo::Refusal::NoContract; break;
            case pd::Err::BadVoltage: why = pd::oppo::Refusal::NotFiveV; break;
            default: why = pd::oppo::Refusal::Busy; break;
        }
    }
    if (why != pd::oppo::Refusal::None) K2LOG("[OPPO] refused why=%s\n", pd::oppo::refusal_name(why));
    return why;
}
void oppo_stop() { sink().oppo_stop(systick::millis()); }
bool oppo_running() { return sink().oppo_running(); }
const pd::oppo::Result& oppo_result() { return sink().oppo_result(); }
#endif   // K2_OPPO_PROBE
bool answers_sop() { return sink().answers_sop(); }
const pd::PpsAnswer& pps_answer() { return sink().pps_answer(); }
std::uint32_t caps_count() { return g_st.caps_count; }
bool caps_after_skedb() { return sink().caps_after_skedb(); }
bool legacy_only_active() { return g_st.legacy_only; }

pd::BusyWhy busy_why() {
    if (g_st.legacy_only) return pd::BusyWhy::Legacy;
    if (ident_running()) return pd::BusyWhy::Identify;
    if (probe_running()) return pd::BusyWhy::Probe;
    if (g_st.prep.active()) return pd::BusyWhy::Prepare;
    switch (sink().status().state) {
        case pd::SinkState::EprEntering: case pd::SinkState::EprWaitCaps: case pd::SinkState::Requesting:
        case pd::SinkState::Transition: case pd::SinkState::Aborting:
            return pd::BusyWhy::Negotiating;
        default: return pd::BusyWhy::None;
    }
}

bool hold_unanswered() { return g_st.hold_tx == (kHoldSrNack | kHoldGscNack) && !g_st.pd_traffic; }
bool chain_settled() { return pd_quiet_ms() >= pd::kChainSettleMs && sink().chain_settled(systick::millis()); }
bool chain_answered() { return sink().chain_answered(systick::millis()); }
bool vdm_chain_active() { return sink().chain_active(systick::millis()); }
void set_vendor_free(bool free, pd::vauth::End never) { sink().set_vendor_free(free, never); }
const pd::vauth::Chain& vendor_login() { return sink().vendor(); }
bool vendor_pending() { return sink().vendor_pending(); }
bool vendor_busy() { return sink().vendor_busy(); }
std::uint8_t vendor_asks() { return sink().vendor_asks(); }
std::uint8_t tool_resets() { return sink().tool_resets(); }
bool idle_wake() { return g_st.idle_wake.enabled(); }
void set_run_owner(bool on) { g_st.run_owner = on; }
bool run_owner() { return g_st.run_owner; }
bool ra_active() { return g_st.ra; }
NetLevels net_levels() { return {g_st.cc1_mv.get(), g_st.cc2_mv.get(), g_st.vbus_mv.get()}; }
std::uint8_t ra_one_wire() { return g_st.ra && g_st.wire != emkra::kCc1Alive ? g_st.wire : std::uint8_t(0); }
// ra-on-the-cable-cc, the other orientation: attached on CC2, CC1 dead under the Ra (a direct plug reads its Rp over the Ra, ~0.32 V
// at 3 A, or the VCONN it then supplies). Fed from sink_cc() with each fresh ADC reading while attached in the mode.
void detail::ra_wire_poll() {
    if (g_st.wire || g_st.force_cc != emkra::kLine || g_st.active_cc != emkra::kLine) return;
    const std::int32_t cc1 = g_st.cc1_mv.get();
    if (cc1 >= emkra::kWireDeadMv) { g_st.wire = emkra::kCc1Alive; return; }   // a pin that ever reads alive under this arming is a plug
    if (!g_st.under_ra.feed(systick::millis(), cc1 >= 0)) return;
    g_st.wire = 2;
    K2LOG("[EMKRA] source on CC2, CC1 reads %d mV under the Ra for %u ms: a one-CC cable, the source cannot see the Ra\n", int(cc1),
          unsigned(emkra::kUnderRaMs));
}
emkra::Refuse ra_refusal() { return g_st.ra_refused; }
void ra_run_own() { if (g_st.ra) g_st.ra_run = true; }
void ra_port_own() { if (g_st.ra) g_st.ra_run = g_st.ra_port = true; }
void ra_port_forget() { g_st.ra_port = false; }
bool ra_port() { return g_st.ra_port; }
bool cable_asked() { return g_st.cable_asked; }
void ra_run_release() { g_st.ra_run = false; }
const pd::RereadStatus& reread_status() { return reread().status(); }
bool reread_own_hold() { return pd::reread_own_hold(sink().status(), g_st.reread_made_contract); }
void reread_take_over() {
    if (!g_st.reread_owns_rd && !g_st.reread_made_contract) return;
    K2LOG("[REREAD] attach taken over: Rd %d, contract %d stay with the new owner\n", int(g_st.reread_owns_rd), int(g_st.reread_made_contract));
    g_st.reread_owns_rd = false;
    g_st.reread_made_contract = false;
}
void set_sink_cap_ext_mode(pd::SinkCapExtMode m) {
    sink().set_sink_cap_ext_mode(m);
    K2LOG("[PD] Get_Sink_Cap_Extended answer mode %u\n", unsigned(m));
}
void set_proactive_discover(bool on) { sink().set_proactive_discover(on); }
void probe_abort() { probe().abort(); }
const pd::ProbeStatus& probe_status() { return probe().status(); }
void identify_abort() { ident().abort(pd::IdWhy::Stopped); }
const pd::IdStatus& identify_status() { return ident().status(); }
bool identify_busy() { return g_st.ident_wait || ident_running(); }
bool identify_alone_active() {
    return g_st.ident_alone || g_st.ident_wait || (ident_running() && g_st.ident_owns_rd) ||
           (g_st.ident_alone_hold && g_st.session.fresh() && g_st.session.id() == g_st.ident_session &&
            !reread_running() && !g_st.reread_made_contract);
}
bool identify_current() {
    if (g_st.ident_session == 0 || !g_st.ident_result_valid) return false;
    return g_st.ident_session == g_st.session.id() || g_st.ident_alone_hold;
}
bool identify_sink() {
    return identify_current() && (g_st.ident_alone || g_st.ident_alone_hold || self_powered() || pd::id_sink_side(ident().status()));
}
const pd::Identity& identify_identity() { return g_st.ident_identity; }
const pd::ExtInfo& identify_ext() { return g_st.ident_ext; }
std::span<const std::uint16_t> identify_svids() { return {g_st.ident_svids.data(), g_st.ident_num_svids}; }
bool interrogate_running() { return iq_running(); }
const pd::IqStatus& interrogate_status() { return iq().status(); }

void feed(std::uint8_t sop, std::uint16_t header, std::span<const std::uint8_t> payload) {
    handle_frame_entry(sop == 1 ? pd::Sop::SopP : sop == 2 ? pd::Sop::SopPP : pd::Sop::Sop, header, payload, false);
}

const pd::SourceCaps& caps() { return g_st.engine.caps; }
const pd::Emarker& emarker() { return g_st.engine.cable; }
emk_variant::Answered cable_answered() { return g_st.engine.cable.valid ? g_st.answered : emk_variant::Answered{}; }
emk_attached::ReadInfo last_cable_read() { return g_st.read_info; }
raclass::PullDown pull_down() { return g_st.pull_down; }
void set_vbus_source(VbusFn vbus_mv) { g_st.vbus_source = vbus_mv; }
const pd::VdmInfo& vdm() { return g_st.engine.vdm; }
const pd::VdmInfo& sink_vdm() { return g_st.engine.sink_vdm; }
usblink::Link usb_link(std::int32_t dp_mv, std::int32_t dm_mv) {
    usblink::Classifier c = g_st.engine.usb;
    c.on_lines(dp_mv, dm_mv);
    return c.link();
}
usblink::Raw usb_raw() { return g_st.engine.usb.raw(); }
const pd::ExtInfo& ext() { return g_st.engine.ext; }
const pd::SourceReadout& source_readout() { return g_st.engine.asked; }
std::uint8_t source_status_rx() { return g_st.engine.status_rx; }
bool cable_thunderbolt() { return g_st.engine.cable_thunderbolt(); }
std::uint32_t rx_count() { return g_st.engine.caps.rx_count; }
pd::fusberr::Counters error_counts() { return g_st.err.n; }
pd::VconnFault vconn_fault() { return g_st.vconn_fault; }
std::uint8_t device_id() { return g_st.device_id; }
const pd::Contract& contract() { return g_st.engine.contract; }
std::uint32_t request_period_ms() { return g_st.req_period_ms; }
const pd::SinkCapsSeen& sink_caps() { return g_st.engine.sink; }

void set_sop_prime_hook(SopPrimeHook hook) {
    g_st.sop_prime_hook = hook;
    if (hook != nullptr) g_st.tx_allowed = true;
    if (g_st.active_cc != 0) write_sw1();
}

namespace detail {

// The chip's VCONN switch tripped (overcurrent) or the die overheated while VCONN was on: open the switch now (the chip opened
// it already on OCP; the register still says closed), note why for the cable read and the VCONN_Swap role, count and log it.
// The one boot check of the fast bus timing, before the first access that matters: reads DEVICE_ID twice (every bit of the
// address and register bytes must go through, or the read is a NAK or another register), then writes 0xAA and 0x55 to MASK
// and reads each back (alternating SDA levels, both edges), and restores MASK (it holds no CC state; the chip latches its
// interrupt bits whatever it says). Any failure drops the bus to the old timing and logs it once. A chip that fails at the
// slow timing too is not a timing fault: the bus stays Fast and init() reports the chip.
namespace {
bool bus_probe() {
    std::uint8_t id = 0, again = 0, mask = 0, back = 0;
    if (!rd(kDeviceId, id) || id == 0 || id == 0xFF || !rd(kDeviceId, again) || again != id || !rd(kMask, mask)) return false;
    bool ok = true;
    for (const std::uint8_t pattern : {std::uint8_t(0xAA), std::uint8_t(0x55)}) ok = wr(kMask, pattern) && rd(kMask, back) && back == pattern && ok;
    return wr(kMask, mask) && ok;
}
}  // namespace

void bus_check() {
    if (i2c::fusb_speed() != i2c::FusbSpeed::Unchecked) return;
    i2c::set_fusb_speed(i2c::FusbSpeed::Fast);
    if (bus_probe()) return;
    i2c::set_fusb_speed(i2c::FusbSpeed::Slow);
    if (!bus_probe()) { i2c::set_fusb_speed(i2c::FusbSpeed::Fast); return; }
    K2LOG("[FUSB302] I2C fast timing failed its check, slow timing in use\n");
}

void bus_nack_recover() {
    bool stepped = false;
    if (i2c::fusb_speed() == i2c::FusbSpeed::Fast) {
        i2c::set_fusb_speed(i2c::FusbSpeed::Slow);
        g_st.bus_guard.stepped_down();
        stepped = true;
    }
    i2c::recover(i2c::Bus::Fusb);
    g_st.err.bus_recover();   // every recovery counts (the heartbeat's rec=): only the first step-down logs
    if (stepped) K2LOG("[FUSB302] I2C NACK burst: recovered bus, stepped down to slow timing\n");
    std::uint8_t pwr = 0;
    if (!rd(kPower, pwr) || pwr == kPwrAll) return;   // no POR: a frame waiting in the RX FIFO is whole and acknowledged, it stays
    K2LOG("[FUSB302] I2C NACK recovery: POWER=0x%02X (POR), restored registers\n", unsigned(pwr));
    for (const RegWrite& w : phy::passive_config(g_st.active_cc)) if (w.reg != kSwitches0) wr(w.reg, w.value);
    apply_rd();
    if (g_st.active_cc != 0) write_sw1();
    clear_irqs();
    flush_rx();
}

void bus_fast_again() {
    i2c::set_fusb_speed(i2c::FusbSpeed::Fast);
    K2LOG("[FUSB302] I2C clean since the NACK burst: fast timing again\n");
}

void vconn_trip(pd::VconnFault f) {
    if (f == pd::VconnFault::None) return;
    wr(kSwitches0, std::uint8_t(g_st.sw0 & ~(kVconnCc1 | kVconnCc2)));
    g_st.vconn_fault = f;
    g_st.vconn_tripped = true;
    g_st.err.trip(f);
    if (f == pd::VconnFault::OverTemp) K2LOG("[PD] VCONN OVRTEMP: PD chip overtemp, VCONN off\n");
    else K2LOG("[PD] VCONN OCP: VCONN overcurrent, VCONN off\n");
}

void rebase_far_sink() {
    g_st.requests_base = g_st.engine.contract.requests;
    g_st.far_ack = false;
    g_st.far_caps = 0;
    g_st.req_seen = g_st.engine.contract.requests;
    g_st.req_last_ms = 0;
    g_st.req_period_ms = 0;
    g_st.down_prev = g_st.is_inline;
}

void apply_rd() {
    if (g_st.active_cc == 0) { wr(kSwitches0, idle_rd()); return; }
    g_st.wake_attach = false;
    const bool down = downstream_now();
    std::uint8_t lines = pd::rd_lines(g_st.pin_rd, g_st.rd_op, down, g_st.active_cc);
    if (g_st.rd_start) lines |= pd::key_rd_lines(emkra::run_rd_lines(g_st.ra, down, g_st.active_cc), g_st.pin_rd, g_st.active_cc);
    if (g_st.lh) lines = 0;
    std::uint8_t vconn = 0;
    if (g_st.vconn_applied && !g_st.vconn_tripped) {   // a trip keeps the switch open until vconn_sync() drops the role
        const std::uint8_t other_bit = g_st.active_cc == 1 ? 2 : 1;
        if (!(lines & other_bit)) vconn = g_st.active_cc == 1 ? kVconnCc2 : kVconnCc1;
    }
    wr(kSwitches0, std::uint8_t(((lines & 1) ? kPdwn1 : 0) | ((lines & 2) ? kPdwn2 : 0)) | phy::sw0_measure(g_st.active_cc) | vconn);
}

void configure_passive() {
    g_st.crc_on = false;
    g_st.tx_allowed = false;
    g_st.hr_tool_armed = false;
    g_st.rd_op = false;
    g_st.crc.reset();
    g_st.rd_gate.reset();
    g_st.contract_linger.reset();
    for (const RegWrite& w : phy::passive_config(g_st.active_cc)) if (w.reg != kSwitches0) wr(w.reg, w.value);
    if (g_st.active_cc == 0) wr(kSwitches0, idle_rd());
    else apply_rd();
    clear_irqs();
}

void apply_cc_choice(const pd::CcChoice& c, bool pinned, std::uint8_t rd_both, bool seek_move) {
    set_cc_mask(pd::self_power_mask(c.mask, pinned));
    cc_switches(false, cc_mask());
    const int i = c.line - 1;
    g_st.active_cc = g_st.run_line = std::uint8_t(c.line);
    const bool by_wake = g_st.idle_wake.line() != 0;
    g_st.idle_wake.on_attach(c.line);
    if (!seek_move) {
        rdseek().reset(g_st.idle_wake.enabled());
        g_st.linefb.reset();
        g_st.rxhunt.reset();
        g_st.seek_passive = !pinned && (rd_both & (kPdwn1 | kPdwn2)) == 0;
        if (g_st.cut.on_attach(systick::millis(), std::uint8_t(c.line)))
            K2LOG("[PD] Rd stays on CC%u: VBUS went off with the Rp still on and no PD, no line trial\n", unsigned(c.line));
    }
    if (pinned || seek_move) apply_rd();
    else {   // a run's single Rd goes with the line picked
        const bool single = g_st.rd_start && (rd_both == kPdwn1 || rd_both == kPdwn2);
        wr(kSwitches0, std::uint8_t((single ? (i == 0 ? kPdwn1 : kPdwn2) : rd_both) | (i == 0 ? kMeasCc1 : kMeasCc2)));
    }
    g_st.wake_attach = by_wake && !pinned && !seek_move;
    delay_ms(5);   // MEAS_CC settle, real ms (2 nominal was ~5.6 real)
    std::uint8_t status0 = 0;
    rd(kStatus0, status0);
    g_st.session.attach();
    emark_keep_attach(seek_move);
    g_st.detach.reset();
    g_st.attach_ms = systick::millis();
    g_st.attach_at_ms = g_st.attach_ms;
    g_st.attach_sniff_done = false;
    if (!seek_move) g_st.cable_this_attach = false;
    if (g_st.rd_start && g_st.pin_rd == 0 && (!reread_running() || reread().status().attaching) && !g_st.sop_prime_hook) {
        g_st.crc.reset();
        g_st.crc_on = false;
    }
    rebase_far_sink();
    g_st.pd_traffic = false;
    g_st.pd_seen_attach = false;
    g_st.src_seen_attach = false;
    g_st.engine.reset_sink();
    g_st.bc_max = std::uint8_t(status0 & 3);
    g_st.vbus_mv.set(-1);
    write_sw1();
    wr(kReset, kPdReset);
    flush_fifos();
    clear_irqs();
    g_st.hr_latched = false;
    K2LOG("[FUSB302] Active CC detected: CC%d (switches 0x%X: PC14 %s, PC15 %s)\n", c.line, c.mask,
                 (c.mask & 1) ? K2_P("closed") : "open", (c.mask & 2) ? K2_P("closed") : "open");
    pdtrace::cc(pdtrace::CcEvent::Attach, std::uint8_t(c.line), status0);
}

// One step of the unattached scan; returns the milliseconds to wait before the next one, 0 when the scan is done. A comparator
// settle with nothing of ours new on the lines is a return, so the idle path (scan_continue) never holds the main loop for it
// (the whole scan took 19 ms of one pass, with nothing attached). The Rd probe stays inside one step: its 5 ms is what a
// source sees. A write of SWITCHES0 or MEASURE by anyone else drops a scan in flight (wr()), and it starts over.
unsigned cc_scan_step() {
    const std::uint8_t rd_both = idle_rd();
    const bool pinned = g_st.pin_rd != 0;
    // A run's single Rd that the scan may move: only the line it is on can be a source (an open Rp reads VCONN level, anything else
    // without our Rd is coupled or floating).
    const bool movable = g_st.rd_start && !pinned && !g_st.ra && !g_st.is_inline && g_st.force_cc == 0 && (rd_both == kPdwn1 || rd_both == kPdwn2);
    std::array<pd::CcSample, 6>& samples = g_st.scan_samples;
    const unsigned at = g_st.scan_step;   // 1 + 2 * sample, + 1 while the MDAC settles at the VCONN level
    unsigned n = 0;
    if (at == 0) {
        wr(kMeasure, kMdac210mV);
        g_st.scan_floating = g_st.scan_high = 0;
    } else {
        n = (at - 1) / 2;
        const std::uint8_t mask = pd::kCcScanMasks[n / 2];
        const int line = int(n % 2) + 1;
        std::uint8_t status0 = g_st.scan_status0;
        bool comp = true;
        if ((at - 1) % 2 == 0) {
            status0 = 0;
            rd(kStatus0, status0);
            comp = (status0 & kComp) != 0;
            if (comp && !pinned) {
                wr(kMeasure, kMdacVconnMv);
                g_st.scan_status0 = status0;
                g_st.scan_step = std::uint8_t(at + 1);
                return 3;   // MDAC settle, real ms (1 nominal was ~2.8 real)
            }
        } else {
            std::uint8_t hi = 0;
            rd(kStatus0, hi);
            if (hi & kComp) { comp = false; g_st.scan_high |= std::uint8_t(1u << (line - 1)); }
            wr(kMeasure, kMdac210mV);
        }
        // A hit with no Rd of ours is only a voltage on a high-impedance net: a floating line reads anything (CC2 ~1.7 V with
        // nothing plugged in, 2026-12-08). Our Rd on that line for 5 ms tells: an Rp still holds it above 210 mV, a floating
        // net drops to 0. Far under tCCDebounce, so no source acts on it; never inline or under another Rd owner, never with
        // VBUS up (a live link). The boot scan runs before the first VBUS feed: ask the power monitor directly, so a live
        // link is never probed.
        // A run's single Rd tries the other line the same way.
        const bool off_line = movable && !(rd_both & (line == 1 ? kPdwn1 : kPdwn2));
        if (comp && ((rd_both == 0 && idle_owner_free()) || off_line) && !inline_now() && !g_st.lh) {   // one Rd line only: never both (the Debug Accessory signature)
            std::int32_t vb = g_st.vbus_mv.get();
            if (vb < 0 && g_st.vbus_source) vb = g_st.vbus_source();
            if (vb < pd::kDarkVbusMv) {
                const std::uint8_t meas = line == 1 ? kMeasCc1 : kMeasCc2;
                wr(kSwitches0, std::uint8_t((line == 1 ? kPdwn1 : kPdwn2) | meas));
                delay_ms(5);   // MEAS_CC settle with the Rd, real ms
                std::uint8_t loaded = 0;
                rd(kStatus0, loaded);
                wr(kSwitches0, off_line ? std::uint8_t(rd_both | meas) : meas);   // the Rd off (a run's: back) before anything else waits
                if (loaded & kComp) status0 = loaded;   // BC_LVL means something only under an Rd
                else { comp = false; g_st.scan_floating |= std::uint8_t(1u << (line - 1)); }
            }
            else if (off_line) comp = false;   // VBUS up, no probe: a level without our Rd is no source
        }
        samples[n++] = {mask, std::uint8_t(line), comp, std::uint8_t(status0 & 3)};
    }
    bool sweep = pinned;
    std::uint8_t pin_line = 0;
    for (; n < samples.size(); n++) {
        const std::uint8_t mask = pd::kCcScanMasks[n / 2];
        const std::uint8_t line = std::uint8_t(n % 2 + 1);
        if (n >= 2 && pinned) {
            pin_line = pd::pinned_live_line(g_st.pin_rd, {samples.data(), 2});
            sweep = pin_line == 0 && pd::sweep_needed({samples.data(), 2});
        }
        if (!sweep && mask != 3) { samples[n] = {mask, line, false, 0}; continue; }
        if (line == 1) cc_switches(false, mask);
        wr(kSwitches0, rd_both | (line == 1 ? kMeasCc1 : kMeasCc2));
        g_st.scan_step = std::uint8_t(1 + 2 * n);
        return 5;   // MEAS_CC settle, real ms (2 nominal was ~5.6 real)
    }
    g_st.scan_step = 0;
    const std::uint8_t floating = g_st.scan_floating;
    const std::uint8_t held = g_st.idle_wake.line();
    // pattern vbus-cut-rp-stays: the re-attach after a VBUS cut with the Rp kept goes back to that line (an Rd on the other line
    // alone is a detach to the source); a line that lost its Rp since gives way to a fresh pick
    const std::uint8_t cut = !pinned && g_st.force_cc == 0 && held == 0 ? g_st.cut.pending(systick::millis()) : std::uint8_t(0);
    pd::CcChoice c = pd::choose_cc_forced(samples, g_st.force_cc != 0 ? g_st.force_cc : pin_line != 0 ? pin_line : held != 0 ? held : cut);
    if (cut != 0 && !c.found) c = pd::choose_cc(samples);
    const bool cut_kept = cut != 0 && c.found && c.line == cut;
    if (!pinned && g_st.force_cc == 0 && held == 0 && !cut_kept) {
        const std::uint8_t rd_line = pd::rd_window_line(g_st.cc1_mv.get(), g_st.cc2_mv.get());
        if (rd_line != 0 && rd_line != c.line) {
            const pd::CcChoice alt = pd::choose_cc_forced(samples, rd_line);
            if (alt.found) {
                K2LOG("[FUSB302] CC override: ADC cc1=%d cc2=%d mV names CC%u, the comparator chose CC%u\n",
                          int(g_st.cc1_mv.get()), int(g_st.cc2_mv.get()), unsigned(rd_line), unsigned(c.line));
                c = alt;
            }
        }
    }
    std::uint32_t sig = c.found ? (1u << 16 | std::uint32_t(c.mask) << 8 | c.line) : 0;
    for (const pd::CcSample& x : samples) sig = sig * 5 + (x.comp ? 1u + x.bc_lvl : 0u);
    if (sig != ~g_st.scan_sig_x) {
        g_st.scan_sig_x = ~sig;
        char lv[6][2] = {};
        for (int i = 0; i < 6; i++) { lv[i][0] = samples[i].comp ? char('0' + samples[i].bc_lvl) : '-'; }
        K2LOG("[PD] CC scan sw=3:%s/%s sw=1:%s/%s sw=2:%s/%s (CC1/CC2 BC_LVL) -> %s\n", lv[0], lv[1], lv[2], lv[3],
                     lv[4], lv[5], c.found ? "live" : "none");
    }
    // pattern ra-on-the-cable-cc: the forced line has no Rp and the source sits on CC1 under our Ra. Named once per arming;
    // the run that armed the mode decides what to do (fusb302::ra_one_wire).
    if (g_st.ra && g_st.force_cc == emkra::kLine && !g_st.wire &&
        g_st.under_ra.feed(systick::millis(), !c.found && emkra::source_under_ra({samples.data(), std::size_t(n)}))) {
        g_st.wire = 1;
        K2LOG("[EMKRA] source on CC1 under the Ra, no Rp on CC2 for %u ms: a one-CC cable (VBUS %d mV)\n", unsigned(emkra::kUnderRaMs),
              int(g_st.vbus_mv.get()));
    }
    // Named after three equal scans: a toggling dual-role port's Rd phase lands under the probe now and then (set_wait_kind names it).
    g_st.float_n = floating != g_st.float_cc ? 1 : std::uint8_t(std::min(g_st.float_n + 1, 4));
    if (floating != 0 && g_st.float_n == 3 && !g_st.drp_seen)
        K2LOG("[FUSB302] Floating CC (lines %u): high with no Rd, nothing under our Rd; not a source, not attached (adc cc1=%d cc2=%d mV)\n",
              unsigned(floating), int(g_st.cc1_mv.get()), int(g_st.cc2_mv.get()));
    g_st.float_cc = floating;
    g_st.scan_sample_n = unsigned(samples.size());
    if (c.found) {
        apply_cc_choice(c, pinned, rd_both);
        return 0;
    }
    g_st.active_cc = 0;
    set_cc_mask(3);
    cc_switches(false, cc_mask());
    // Nothing on the run's line: its Rd goes to the other one when an open Rp shows there (a source, a sleeping port; once per dwell,
    // so two such lines cannot chase it), else after the dwell a sleeping port needs under it (a source with no Rp until it sees an Rd).
    bool follow = false;
    if (movable && cut == 0) {
        const std::uint8_t other = rd_both == kPdwn1 ? 2 : 1;
        follow = (g_st.scan_high & other) != 0 && !g_st.run_line_sig;
        if (follow || systick::millis() - g_st.run_line_ms >= pd::kSlowWakeDwellMs) {
            g_st.run_line = other;
            g_st.run_line_sig = follow;
            g_st.run_line_ms = systick::millis();
        }
    }
    wr(kSwitches0, movable ? idle_rd() : rd_both);
    if (follow) {
        K2LOG("[PD] run Rd to CC%u: an open Rp shows there\n", unsigned(g_st.run_line));
        g_st.scan_pace.kick();
    }
    return 0;
}

// The whole scan at once, from the start: the boot, a START's wait loop, the end of a commanded detach.
void detect_cc_orientation() {
    for (int pass = 0; pass < 2; ++pass) {   // the second: the run's Rd just followed an open Rp to the other line
        g_st.scan_step = 0;
        const std::uint8_t line = g_st.run_line;
        while (const unsigned ms = cc_scan_step()) delay_ms(ms);
        if (g_st.active_cc != 0 || g_st.run_line == line || !g_st.run_line_sig) break;
    }
}

bool ra_rule_ok() { return (g_st.sw0 & (kPdwn1 | kPdwn2 | kVconnCc1 | kVconnCc2)) == 0 && !g_st.ra && !g_st.lh; }

void cc_window_recheck() {
    if (g_st.active_cc == 0 || g_st.pd_traffic || g_st.force_cc != 0 || g_st.pin_rd != 0 || g_st.cut.held() != 0) return;
    if (rdseek().moves() != 0 || g_st.linefb.moves() != 0) return;
    const std::uint32_t now = systick::millis();
    if (now - g_st.cc_recheck_at < kCcRecheckMinMs) return;
    g_st.cc_recheck_at = now;
    const bool ra = ra_rule_ok();
    std::uint8_t rd_line = g_st.rxhunt.moves() == 0 ? pd::rd_window_override(g_st.cc1_mv.get(), g_st.cc2_mv.get(), g_st.active_cc, ra)
                           : ra                  ? pd::ra_rule_line(g_st.cc1_mv.get(), g_st.cc2_mv.get())
                                                 : std::uint8_t(0);
    if (rd_line == g_st.active_cc) rd_line = 0;
    if (rd_line == 0) return;
    pd::CcChoice alt = pd::choose_cc_forced({g_st.scan_samples.data(), g_st.scan_sample_n}, rd_line);
    if (!alt.found) {
        std::uint8_t sw0 = 0;
        rd(kSwitches0, sw0);
        wr(kMeasure, kMdac210mV);
        std::array<pd::CcSample, 2> mini{};
        cc_switches(false, cc_mask());
        for (int line = 1; line <= 2; line++) {
            wr(kSwitches0, std::uint8_t(idle_rd() | (line == 1 ? kMeasCc1 : kMeasCc2)));
            delay_ms(5);   // MEAS_CC settle, real ms (2 nominal was ~5.6 real)
            std::uint8_t status0 = 0;
            rd(kStatus0, status0);
            mini[line - 1] = {cc_mask(), std::uint8_t(line), (status0 & kComp) != 0, std::uint8_t(status0 & 3)};
        }
        alt = pd::choose_cc_forced(mini, rd_line);
        if (!alt.found) { wr(kSwitches0, sw0); return; }
    }
    K2LOG("[FUSB302] CC override: ADC cc1=%d cc2=%d mV names CC%u, the comparator chose CC%u\n",
              int(g_st.cc1_mv.get()), int(g_st.cc2_mv.get()), unsigned(rd_line), unsigned(g_st.active_cc));
    apply_cc_choice(alt, false, idle_rd());
}

bool set_rd_for_run(bool on, bool keep_scan) {
    if (on && g_st.is_inline) return false;
    const bool was_detached = on && g_st.cmd_detached;
    if (was_detached) cmd_detach_end();
    if (!on && !keep_scan) self_power_restore();
    if (on || !keep_scan) cc_open_close(false);   // a gap is over (Ra and switches back before the Rd below)
    if (g_st.rd_start == on) return true;
    if (!on) emark_keep_k2_off();   // the run's Rd off (a unit gap, a pause, the release before a chained tool): the K2's own detach
    if (!on) sink().note_own_cut();
    if (on && !g_st.legacy_only && !g_st.sop_prime_hook && g_st.pin_rd == 0) {
        g_st.attach_at_ms = systick::millis();
        g_st.attach_sniff_done = false;
        g_st.attach_sniff_forced = false;
        g_st.hr_sniff = false;
        if (!keep_scan) g_st.cable_this_attach = false;
        g_st.caps_acked = false;
        g_st.crc.reset();
        g_st.crc_on = false;
    }
    g_st.rd_start = on;
    if (on) { g_st.run_line_ms = systick::millis(); g_st.run_line_sig = false; }
    if (!on && !keep_scan) g_st.scanned_valid = false;
    if (on) g_st.start_requested = false;
    else if (g_st.start_requested) { g_st.start_requested = false; sink().release(systick::millis()); }
    apply_rd();
    if (was_detached) {
        pdtrace::mark(pdtrace::kMarkCmdDetach, 0, std::uint16_t(std::max<std::int32_t>(g_st.vbus_mv.get(), 0)));
        K2LOG("[PD] detach ended at %u ms: Rd back on CC%u\n", unsigned(systick::millis()), unsigned(g_st.active_cc));
    }
    if (on && g_st.active_cc != 0 && !g_st.legacy_only && !g_st.sop_prime_hook && g_st.pin_rd == 0) write_sw1();
    usb::log(on ? K2_P("[PD] Run start: Rd presented\n") : keep_scan ? K2_P("[PD] Run start: Rd paused\n") : K2_P("[PD] Run start over: Rd off\n"));
    return true;
}

void detach_reset(std::uint8_t status0) {
    pdtrace::cc(pdtrace::CcEvent::Detach, g_st.active_cc, status0);
    if (g_st.handed_back && systick::millis() - g_st.handed_at >= pd::kHandbackQuietMs) {   // a real detach, not the reset's gap
        g_st.handed_back = false;
        K2LOG("[PD] hand-back silence over: detach\n");
    }
    g_st.scan_pace.scanned(systick::millis());
    g_st.run_line_ms = systick::millis();   // a run's Rd stays on the line it lost for one dwell (cc_scan_step)
    g_st.run_line_sig = false;
    g_st.cable_asked = false;
    if (g_st.ra && !emkra::survives_detach(g_st.ra_run)) {
        g_st.ra = g_st.ra_port = false;
        K2LOG("[EMKRA] off (detach)\n");
    }
    pc13_write(g_st.ra);
    g_st.vconn_applied = false;
    g_st.vconn.reset(pd::VconnWhy::Abort);
    if (iq_running()) iq().abort(pd::IqWhy::Detached, systick::millis());
    if (g_st.iq_inited) iq().on_hard_reset(systick::millis());
#if K2_PDLIMIT
    if (g_st.lim_on) lim().on_detach();
#endif
    wr(kReset, kPdReset);
    rebase_far_sink();
    if (g_st.detach.reason() == pd::DetachReason::Sink && g_st.lab_pin) {
        g_st.lab_pin = false;
        g_st.rd_inherited = false;
        set_boot_pin(0);
        g_st.pin_rd = 0;
        K2LOG("[PIN] lab pin cleared (the far end detached)\n");
    }
    wr(kSwitches0, downstream_now() ? std::uint8_t(0) : g_st.pin_rd);
    g_st.rd_op = false;
    g_st.run_left_contract = false;
    g_st.wake_attach = false;
    g_st.cc_sink_mv.set(-1);
    g_st.active_cc = 0;
    g_st.bc_max = 0;
    set_cc_mask(3);
    g_st.vbus_mv.set(-1);
    rdseek().reset(g_st.idle_wake.enabled());
    g_st.idle_wake.reset();
    g_st.linefb.reset();
    g_st.rxhunt.reset();
    g_st.cut.clear();   // poll() sets it again after this reset when the detach was a VBUS cut with the Rp kept
    g_st.seek_passive = false;
    g_st.detach.reset();
    sink().detach();
    g_st.prep.abort();
    ident_wait_refuse();
    ident().abort(pd::IdWhy::Detached);
    probe().abort(pd::IdOut::Reset);
    reread().abort();
    g_st.getcap_armed = false;
    g_st.getcap_force = false;
    g_st.msg_id = 0;
    g_st.engine.reset_cable();
    g_st.attach_at_ms = 0;
    g_st.attach_sniff_done = false;
    g_st.attach_sniff_forced = false;
    g_st.hr_sniff = false;
    g_st.cable_this_attach = false;
    g_st.crc_wanted = false;
    g_st.answered = {};
    g_st.cable_full = {};
    g_st.read_info = {};
    g_st.pull_down = raclass::PullDown::NotProbed;
    g_st.engine.reset_sink();
    g_st.engine.reset_source();
    g_st.new_source = true;
    g_st.caps_acked = false;
    g_st.drp_seen = false;   // the partner left: a later one proves its own toggle (Rd can outlive the unplug)
    emark_keep_detach();
    g_st.session.detach();
    g_st.engine.sink = {};
#if K2_HOST_REPORT
    if (LoopHost* const l = g_st.lh) {
        g_st.lh = nullptr;
        g_st.lh_dfp = false;
        l->on_detach(systick::millis());
    }
#endif
    configure_passive();
    flush_fifos();
    g_st.rd_hold.cancel();
}

// The detach gap's CC path (header: fusb302_internal.hpp). Hardware 2026-11-29, OnePlus 120W: the Rd off with the Ra's PC13 still high and
// both switches closed never dropped the source's VBUS (the Ra is a 1 kohm on CC1, the source still reads an attached sink); every pin low did.
bool cc_open_begin(std::uint32_t ms) {
    if (inline_now() || g_st.pin_rd != 0 || g_st.lh || downstream_now()) {
        K2LOG("[CC] detach gap: path kept (inline %d, pinned Rd %u), Rd off only\n", int(inline_now()), unsigned(g_st.pin_rd));
        return false;
    }
    if (g_st.cc_open) { g_st.cc_open_until = systick::millis() + ms; return true; }
    if (g_st.vconn_applied || g_st.vconn.state() != pd::VconnState::Off) vconn_force_off(pd::VconnWhy::Abort);   // PC13 is VCONN's supply too
    g_st.cc_open = true;
    g_st.cc_open_until = systick::millis() + ms;
    pins::cc_vconn_gnd.clear();
    pins::cc1_switch.clear();
    pins::cc2_switch.clear();
    K2LOG("[CC] path open: PC13 PC14 PC15 low (Ra mode %d, safety %u ms, VBUS %d mV)\n", int(g_st.ra), unsigned(ms), int(g_st.vbus_mv.get()));
    return true;
}

void cc_open_close(bool expired) {
    if (!g_st.cc_open || g_st.cmd_detached) return;   // `pd detach` holds the path until cmd_detach_end()
    g_st.cc_open = false;
    pc13_write(emkra::pc13_high(g_st.vconn_applied, g_st.ra) || g_st.ra_early);   // the Ra first: a source samples it at the Rd's edge
    cc_switches(g_st.vconn_applied, cc_mask());                             // then the chip's switches (and so the Rd the caller writes next)
    if (expired) K2LOG("[CC] path closed by the safety expiry: Ra %d, switches %u, VBUS %d mV\n", int(g_st.ra), unsigned(cc_mask() & 3), int(g_st.vbus_mv.get()));
    else K2LOG("[CC] path closed: Ra %d, switches %u, VBUS %d mV\n", int(g_st.ra), unsigned(cc_mask() & 3), int(g_st.vbus_mv.get()));
}

bool cmd_detach_refuses() {
    if (g_st.cmd_detached) K2LOG("[PD] refused: detached by command, `pd attach` ends it\n");
    return g_st.cmd_detached;
}

// A far sink's traffic passes the K2 on the connector: the path only joins the chip's two inputs to it. Closing it on a live contract is what
// every boot of an inline K2 does (docs/hardware/PORTS.md): SWITCHES0 first, so no Rd and no VCONN is behind the switches, PC13 (the Ra) low.
// The scan then finds the line by measuring alone, and Auto-CRC stays off: `pd detach` left nothing that asks for it.
void cmd_detach_listen() {
    const bool far = downstream_now();
    if (far != g_st.cc_open || g_st.ra || g_st.ra_early || g_st.lh) return;
    if (far) {
        wr(kSwitches0, 0);
        g_st.cc_open = false;
        cc_switches(false, 3);
        g_st.scan_pace.kick();
        K2LOG("[CC] detached, a sink downstream: path closed to listen\n");
    } else {
        if (g_st.active_cc != 0) detach_reset(0);
        cc_open_begin(0);
    }
}

void cmd_detach_end() {
    g_st.cmd_detached = false;
    g_st.rd_hold.cancel();
    cc_open_close(false);
    // The source's Rp names the line BEFORE our Rd goes on (a run's Rd waits on one line, never both). A source that shows no Rp
    // keeps the line it was on.
    detect_cc_orientation();
    // With the Ra on, CC1 is taken: the Rd goes on CC2 alone, whichever line the last attach had.
    if (g_st.active_cc == 0 && g_st.cmd_line != 0 && !g_st.ra) apply_cc_choice({true, 3, g_st.cmd_line}, false, 0);
}

}  // namespace detail

void rd_glitch_begin() {
    wr(kSwitches0, 0);
    K2LOG("[PD] rd glitch: Rd off (ra=%d)\n", int(g_st.ra));
}

void rd_glitch_end() {
    sink().detach();
    g_st.engine.reset_source();
    g_st.new_source = true;
    apply_rd();
    K2LOG("[PD] rd glitch: Rd back\n");
}

// A real detach of an attached source (PD Spec's detach check): the Rd off and the CC path open. Refused (false) for a pinned or inline K2, which
// keeps the plain Rd-off glitch. rd_gap_end gives the path back, then the Rd.
bool rd_gap_begin(std::uint32_t max_ms) {
    rd_glitch_begin();
    return cc_open_begin(max_ms + kCcOpenSlackMs);
}
void rd_gap_end() {
    cc_open_close(false);
    rd_glitch_end();
}

void vconn_off() { vconn_force_off(pd::VconnWhy::Abort); }

#if K2_HOST_REPORT
void loop_host_begin(LoopHost* l) {
    if (l == g_st.lh) return;
    g_st.lh = l;
    g_st.lh_dfp = false;
    g_st.lh_idle = false;
    if (g_st.active_cc != 0) write_sw1();
    apply_rd();
    K2LOG("[LPHR] line %s (inline=%d cc=%u)\n", l ? K2_P("owned: sole sink, no Rd, no Hard Reset") : K2_P("released"), g_st.is_inline ? 1 : 0,
          unsigned(g_st.active_cc));
}
bool loop_host_send(const pd::TxMsg& m) {
    if (!g_st.lh || m.hard_reset || m.sop != pd::Sop::Sop || g_st.active_cc == 0) return false;
    return transmit_msg(m);
}
void loop_host_set_dfp(bool dfp) {
    if (!g_st.lh || dfp == g_st.lh_dfp) return;
    g_st.lh_dfp = dfp;
    write_sw1();
}
bool loop_host_soft_reset() {
    if (!g_st.lh || g_st.active_cc == 0 || sink().status().state != pd::SinkState::Ready) return false;
    sink().soft_reset(systick::millis());
    trace_sink();
    return true;
}
bool loop_host_idle() { return g_st.lh_idle; }
std::uint8_t loop_host_rp() { return g_st.active_cc != 0 ? g_st.bc_max : std::uint8_t(0); }
#endif

}  // namespace k2::fusb302
