// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Fast-charge trigger driver, see k2/fastcharge/fctrig.hpp.
#include "k2/core/log.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/core/port_cable.hpp"
#include "k2/core/scratch.hpp"
#include "k2/fastcharge/fctrig.hpp"

#include <algorithm>
#include <array>

#include "k2/drivers/adc.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/core/survey.hpp"
#include "k2/fastcharge/pd_exit.hpp"
#include "k2/pd/power_source.hpp"
#include "k2/pd/link.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/uart2.hpp"
#include "k2/fastcharge/svooc_trig.hpp"
#include "k2/fastcharge/ufcs.hpp"
#include "k2/fastcharge/ufcs_diag.hpp"
#include "k2/fastcharge/ufcs_hs.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/fastcharge/wire.hpp"
#include "k2/core/strpack.hpp"

namespace k2::fctrig {

namespace {

// One ACCP exchange: master ping, slave ping, 200 us, the whole TX frame (header once, EOF master ping inside),
// 50 us, slave ping, then the RX loop starts at once on the falling edge that ends the slave ping; afterwards
// 100 us, slave ping (result ignored), 250 us, master ping, 50 us, slave ping (ignored). Blocking for ~10 to
// 30 ms; D+ is held at 0.6 V by every step. Parity of the received bytes is not checked.
bool master_ping() {
    fc::StepList<4> l;
    wire::master_ping(l);
    dpdm::play(l.span());
    return true;
}

bool slave_ping() {
    dpdm::set_dm(fc::Drive::RxPulldown);
    if (dpdm::wait_dm(true, wire::kSlavePingWaitUs) < 0) return false;
    const int w = dpdm::wait_dm(false, wire::kSlavePingMaxUs);
    return w >= 0 && wire::slave_ping_ok(static_cast<std::uint32_t>(w));
}

// One command frame on the wire (bits + the trailing master ping). Out of line: the step list (~520 B) is gone before
// exchange_once() captures the reply and logs, both of which can sit under the LCD idle hook (tools/stack_depth.py).
// Frames over 4 bytes (the SCP multi-byte set, the lab's raw frames): 13 steps a byte at most, plus sync and pings. Its own
// frame, so the common 3- and 4-byte exchanges keep the small list.
[[gnu::noinline]] void play_long_frame(std::span<const std::uint8_t> tx) {
    fc::StepList<4 + 13 * kLabMaxFrame + 8> l;
    wire::frame_steps(l, tx);
    wire::master_ping(l);
    dpdm::play(l.span());
}

[[gnu::noinline]] void play_frame(std::span<const std::uint8_t> tx) {
    if (tx.size() > 4) return play_long_frame(tx);
    fc::StepList<64> l;
    wire::frame_steps(l, tx);
    wire::master_ping(l);
    dpdm::play(l.span());
}

constexpr std::size_t kMaxRxBytes = 3;
constexpr std::size_t kRxSamplesPerByte = 175;

bool exchange_once(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) {
    if (rx.size() > kMaxRxBytes) return false;
    dpdm::set_dp(fc::Drive::V0p6);
    master_ping();
    if (!slave_ping()) return false;
    dpdm::delay_us(200);
    play_frame(tx);
    dpdm::delay_us(50);
    if (!slave_ping()) return false;
    if (!rx.empty()) {
        // The D- capture window is transient (capture_dm overwrites every byte before decode_frame reads
        // them), so it comes from the scratch arena instead of a 585 B static in .bss. Main loop only, and
        // nothing on this path leases the arena (the leases are bootscreen, share pack/paint,
        // emlib, transcap.save, the journal replay - none of them run the wire exchange).
        const scratch::Lease lease(K2_R("fctrig.exchange"));
        auto& s = scratch::as<std::array<std::uint8_t, kMaxRxBytes * kRxSamplesPerByte + 60>>();
        const std::span<std::uint8_t> cap{s.data(), rx.size() * kRxSamplesPerByte + 60};
        dpdm::capture_dm(cap, wire::kRxPeriodUs);
        if (wire::decode_frame(cap, rx) != rx.size()) return false;
    }
    dpdm::delay_us(100);
    slave_ping();
    dpdm::delay_us(250);
    master_ping();
    dpdm::delay_us(50);
    slave_ping();
    dpdm::set_dm(fc::Drive::V0);
    return true;
}

// Wire log helpers. Every line carries t = millis; hex has no separators (the log encoder escapes
// spaces). The `[UART2]` lines are the raw bytes on PA2/PA3, the `[UFCS]` lines are what the engine
// made of them.
unsigned u(std::uint32_t v) { return static_cast<unsigned>(v); }   // uint32_t is long on ARM, the log format wants int-sized

void log_tx(std::span<const std::uint8_t> b) {
    const unsigned t = u(systick::millis());
    for (std::size_t o = 0; o < b.size(); o += ufcs::kHexChunk) {
        char h[2 * ufcs::kHexChunk + 1];
        ufcs::hex(b.subspan(o, std::min(ufcs::kHexChunk, b.size() - o)), h);
        K2LOG("[UART2] tx t=%u n=%d o=%d %s\n", t, static_cast<int>(b.size()), static_cast<int>(o), h);
    }
}

void log_rx(std::span<const std::uint8_t> b) {
    const unsigned t = u(systick::millis());
    for (std::size_t o = 0; o < b.size(); o += ufcs::kHexChunk) {
        char h[2 * ufcs::kHexChunk + 1];
        ufcs::hex(b.subspan(o, std::min(ufcs::kHexChunk, b.size() - o)), h);
        K2LOG("[UART2] rx t=%u n=%d o=%d %s\n", t, static_cast<int>(b.size()), static_cast<int>(o), h);
    }
}

// Receiver error flags, logged when the totals change (at most every 100 ms so a noisy line cannot flood the log).
uart2::Errors g_err_logged;
std::uint32_t g_err_log_ms;

void log_errors(bool force) {
    const uart2::Errors e = uart2::errors();
    if (e == g_err_logged) return;
    const std::uint32_t t = systick::millis();
    if (!force && t - g_err_log_ms < 100) return;
    g_err_logged = e;
    g_err_log_ms = t;
    K2LOG("[UART2] err t=%u framing=%u noise=%u overrun=%u parity=%u\n", u(t), u(e.framing), u(e.noise), u(e.overrun),
          u(e.parity));
}

// One line per information question of a UFCS session: the decoded fields, the Refuse's reason, or that nothing came.
void log_ufcs_answer(int a, const ufcs::Answers& q) {
    const auto i = static_cast<std::size_t>(a);
    const char* const name = ufcs::ask_name(a);
    if (q.state[i] == ufcs::Answer::Silent) return K2LOG("[UFCS] %s: no answer\n", name);
    if (q.state[i] == ufcs::Answer::Cut) return K2LOG("[UFCS] %s: cut, the session ended first\n", name);
    if (q.state[i] == ufcs::Answer::Accepted) return K2LOG("[UFCS] %s: accepted\n", name);
    if (q.state[i] == ufcs::Answer::Refused) return K2LOG("[UFCS] %s: refused, %s (%d)\n", name, ufcs::refuse_name(q.reason[i]), int(q.reason[i]));
    if (a == ufcs::kAskVerify) return K2LOG("[UFCS] %s: answered, not checked\n", name);
    const auto p = q.payload(a);
    if (ufcs::SourceInfo v; a == ufcs::kAskSource && ufcs::decode_source_info(p, v))
        K2LOG("[UFCS] Source_Information: %d mV %d mA, internal %d C, port %d C (-50 = not given), sink info period %d ms\n",
              v.mv, v.ma, v.temp_c, v.port_c, v.sink_info_ms);
    else if (ufcs::DeviceInfo d; a == ufcs::kAskDevice && ufcs::decode_device_info(p, d))
        K2LOG("[UFCS] Device_Information: vendor %04x id %04x hw %04x sw %04x\n", d.vid, d.id, d.hw, d.sw);
    else if (ufcs::CableInfo c; a == ufcs::kAskCable && ufcs::decode_cable_info(p, c))
        K2LOG("[UFCS] Cable_Information: vendor %04x id %04x, %d mohm, %d mV %d mA\n", c.vid, c.id, c.mohm, c.mv, c.ma);
    else if (std::uint32_t bits; a == ufcs::kAskError && ufcs::decode_error_info(p, bits))
        K2LOG("[UFCS] Error_Information: fault bits %08x\n", unsigned(bits));
    else {
        char h[2 * ufcs::kHexChunk + 1];
        ufcs::hex(p.first(std::min(ufcs::kHexChunk, p.size())), h);
        K2LOG("[UFCS] %s: %d bytes, no layout for that length: %s\n", name, static_cast<int>(p.size()), h);
    }
}
void log_ufcs_lost(int a, std::uint32_t ms) { K2LOG("[UFCS] link reset or lost %u ms after %s\n", u(ms), ufcs::ask_name(a)); }

// UFCS physical handshake (k2/fastcharge/ufcs_hs.hpp): the steps run on these pins, one per main-loop pass.
#ifdef __arm__
#define K2_HS_OV
#else
#define K2_HS_OV override
#endif
struct HsHw final : ufcs::HsPins {
    void set_dp(fc::Drive d) K2_HS_OV { dpdm::set_dp(d); }
    void set_dm(fc::Drive d) K2_HS_OV { dpdm::set_dm(d); }
    bool dp() K2_HS_OV { return dpdm::read().pa7; }
    int wait_dp(bool level, std::uint32_t timeout_us) K2_HS_OV { return dpdm::wait_dp(level, timeout_us); }
    void delay_us(std::uint32_t us) K2_HS_OV { dpdm::delay_us(us); }
    std::uint32_t now_us() K2_HS_OV { return systick::micros(); }
};
#ifdef __arm__
void hs_set_dp(fc::Drive d) { HsHw{}.set_dp(d); }
void hs_set_dm(fc::Drive d) { HsHw{}.set_dm(d); }
bool hs_dp() { return HsHw{}.dp(); }
int hs_wait_dp(bool level, std::uint32_t timeout_us) { return HsHw{}.wait_dp(level, timeout_us); }
void hs_delay_us(std::uint32_t us) { HsHw{}.delay_us(us); }
std::uint32_t hs_now_us() { return HsHw{}.now_us(); }
}  // namespace
}  // namespace k2::fctrig
namespace k2::ufcs {
void HsPins::set_dp(dpdm::Drive d) { fctrig::hs_set_dp(d); }
void HsPins::set_dm(dpdm::Drive d) { fctrig::hs_set_dm(d); }
bool HsPins::dp() { return fctrig::hs_dp(); }
int HsPins::wait_dp(bool level, std::uint32_t timeout_us) { return fctrig::hs_wait_dp(level, timeout_us); }
void HsPins::delay_us(std::uint32_t us) { fctrig::hs_delay_us(us); }
std::uint32_t HsPins::now_us() { return fctrig::hs_now_us(); }
}  // namespace k2::ufcs
namespace k2::fctrig {
namespace {
#endif
constinit HsHw g_hs_pins;
constinit ufcs::HsRun g_hs{g_hs_pins};

void log_hs(const ufcs::HsAttempt& a) {
    const ufcs::Handshake& t = a.t;
    K2LOG("[UFCS] hs t=%u pre=%d rise=%d,%d fall=%d,%d fin=%d us rel=%d class=%s ok=%d\n", u(systick::millis()), a.pre ? 1 : 0,
          t.rise_us[0], t.rise_us[1], t.fall_us[0], t.fall_us[1], t.final_us, a.release_late_us, ufcs::name(ufcs::classify(t)),
          a.ok ? 1 : 0);
}

std::uint32_t g_vooc_miss;   // consecutive vooc_rx calls without a frame

// The runtime UFCS tuner (RAM only, defaults = the built-in behaviour, reset at boot). The engine and
// the probe read it; ufcs_set() refuses changes while a probe runs, so a probe sees one fixed tuner.
ufcs::Tuner g_tuner;

// Hand D+/D- to USART2 with the tuner's line settings once the handshake is up. Shared by the engine's UFCS open and the probe.
bool ufcs_claim() {
    dpdm::set_dp(fc::Drive::HiZ);   // hand D+/D- to PA3/PA2 (USART2)
    dpdm::set_dm(fc::Drive::HiZ);
    if (!uart2::claim({g_tuner.baud, g_tuner.stop_bits})) return false;
    g_err_logged = {};
    // Tuner experiments on the lines in the UART phase (the dividers are separate pins from PA2/PA3).
    if (g_tuner.dm == 1) dpdm::set_dm(fc::Drive::V0);
    else if (g_tuner.dm == 2) dpdm::set_dm(fc::Drive::V3p3);
    if (g_tuner.dp == 1) dpdm::set_dp(fc::Drive::V0p6);
    dpdm::delay_us(static_cast<std::uint32_t>(g_tuner.delay_ms) * 1000);   // default 10 ms before the first frame
    K2LOG("[UFCS] open t=%u uart up, %u 8N%u, TX=D- RX=D+, dm=%u dp=%u, first frame next\n", u(systick::millis()),
          u(g_tuner.baud), u(g_tuner.stop_bits), u(g_tuner.dm), u(g_tuner.dp));
    return true;
}

// One handshake step (begin: a new handshake), its attempt logged when one ended; Up only once the UART is claimed.
ufcs::HsStep ufcs_open_step(bool begin) {
    if (begin) g_hs.begin();
    const ufcs::HsStep s = g_hs.step();
    if (g_hs.take_attempt()) log_hs(g_hs.last());
    if (s == ufcs::HsStep::Failed) K2LOG("[FC] ufcs handshake: no answer\n");
    if (s != ufcs::HsStep::Up) return s;
    return ufcs_claim() ? ufcs::HsStep::Up : ufcs::HsStep::Failed;
}

// The probe's open (a lab tool, run from the shell): the same steps back to back. `hs` receives the last attempt's timings.
bool ufcs_session_open(ufcs::Handshake& hs) {
    ufcs::HsStep s = ufcs_open_step(true);
    while (s == ufcs::HsStep::Pending) s = ufcs_open_step(false);
    hs = g_hs.last().t;
    return s == ufcs::HsStep::Up;
}

// The module's state (the engine, the scanner and the prober are placement-free objects of their own below). The PD exit
// (k2/fastcharge/pd_exit.hpp) holds the request until the handshake may go. `owned` = the exit took the line from the K2's own PD
// session (from its detach until exit_release()); `silent` = its PD-silent Rd is on the line.
struct Glue {
    fc::PdExit exit;
    Fail refused = Fail::None;   // why the last start / scan was refused (shown by status() while Idle)
    State last_state = State::Idle;
    bool owned = false, silent = false, probe_was_running = false;
    bool exit_scan = false, exit_confirmed = false;
    Proto exit_proto = Proto::Qc2;
    int exit_mv = 0, exit_scp_ma = 0, exit_ufcs_ma = 0;
    std::size_t logged_results = 0;
};
constinit Glue g_st;

#ifdef __arm__
}  // namespace

const ufcs::Tuner& HwEnv::ufcs_tuner() { return g_tuner; }
std::uint32_t HwEnv::now_ms() { return systick::millis(); }
int HwEnv::vbus_mv() {
    const auto v = power::vbus_fast_mv();   // the engine judges landed / band / source lost / overvoltage: no 2.5 s average
    return v ? *v : -1;
}
int HwEnv::dp_mv() {
    const auto r = adc::read();
    return r ? r->dp_mv : -1;
}
int HwEnv::dm_mv() {
    const auto r = adc::read();
    return r ? r->dm_mv : -1;
}
int HwEnv::ceiling_mv() { return power::max_request_mv(); }
link::Reason HwEnv::inline_reason() { return guard_reason(); }
bool HwEnv::silent_caps_only() { return link::silent_caps_only_now(); }
bool HwEnv::hv_locked() { return loopguard::locked(); }   // the HID-cable loop 5 V lock: no legacy raise, a raised session aborts
void HwEnv::set_dp(fc::Drive d) { dpdm::set_dp(d); }
void HwEnv::set_dm(fc::Drive d) { dpdm::set_dm(d); }
void HwEnv::play(std::span<const fc::Step> s) { dpdm::play(s); }
bool HwEnv::xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) {
    for (int attempt = 0; attempt < 3; attempt++) {
        if (exchange_once(tx, rx)) return true;
        dpdm::set_dm(fc::Drive::V0);
    }
    return false;
}
// AFC: one attempt; on a miss D- goes low and the engine waits before its one retry.
bool HwEnv::xfer_once(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) {
    if (exchange_once(tx, rx)) return true;
    dpdm::set_dm(fc::Drive::V0);
    return false;
}
void HwEnv::log_afc(int n, std::uint8_t tx, int rx, int vbus_mv) {
    K2LOG("[AFC] n=%d tx=0x%02X rx=%d vbus=%d\n", n, static_cast<unsigned>(tx), rx, vbus_mv);
}
void HwEnv::log_afc_settle(int short_mv, int dm_mv, int waited_ms) {
    K2LOG("[AFC] settle short=%dmV dm=%dmV waited=%dms\n", short_mv, dm_mv, waited_ms);
}
void HwEnv::log_reg(std::uint8_t reg, std::uint8_t value) {
    K2LOG("[FC] reg 0x%02X = 0x%02X\n", reg, value);
}
void HwEnv::log_qc3(int vbus_mv, int pending_mv, int step_mv, int n) {
    K2LOG("[QC3] vbus=%d pending=%d step=%d n=%d\n", vbus_mv, pending_mv, step_mv, n);
    // The Black Box shows each batch beside the VBUS samples: VBUS before it and the signed pulse count; the next
    // batch's mark carries the result, so a gap between pulses and voltage reads straight off the timeline.
    pdtrace::mark(pdtrace::kMarkQc3Batch, std::uint16_t(vbus_mv < 0 ? 0 : vbus_mv > 0xFFFF ? 0xFFFF : vbus_mv), std::uint16_t(std::int16_t(n)));
}
void HwEnv::log_qc3_floor(int floor_mv, int target_mv) {
    K2LOG("[QC3] floor %d mV: down pulses no longer move VBUS (asked %d mV)\n", floor_mv, target_mv);
}
void HwEnv::log_qc3_rest(int level_mv, int target_mv) {
    K2LOG("[QC3] holds %d mV: pulses move nothing (asked %d mV)\n", level_mv, target_mv);
}
void HwEnv::log_qc3_coarse(int step_mv) {
    K2LOG("[QC3] coarse step ~%d mV/pulse on QC3+: charger steps like QC3\n", step_mv);
}
void HwEnv::log_plus_coarse(int step_mv) { K2LOG("[QC3+] steps %d mV, not 20 mV\n", step_mv); }
#if K2_LAB
void HwEnv::log_qc35(int tier_w, int step_mv, bool ok) { K2LOG("[QC3+] tier query: %s (named %d W, two steps %d mV)\n", ok ? K2_P("20 mV steps") : K2_P("no QC3.5"), tier_w, step_mv); }
#endif
void HwEnv::log_scp_floor(int floor_mv, int target_mv) {
    K2LOG("[FC] SCP floor %d mV: VBUS held above the %d mV set\n", floor_mv, target_mv);
}
void HwEnv::log_scp_join(bool fell_back, int vbus_mv) {
    if (fell_back) K2LOG("[FC] scp join: no SCP answer in the FCP session, fresh start vbus=%dmV\n", vbus_mv);
    else K2LOG("[FC] scp join: FCP session vbus=%dmV\n", vbus_mv);
}
void HwEnv::log_write(std::uint8_t reg, std::uint8_t value, bool acked) {
    K2LOG("[FC] write 0x%02X = 0x%02X %s\n", reg, value, acked ? "ack" : K2_P("REFUSED"));
}
int HwEnv::vooc_rx(std::uint32_t timeout_us) {
    const int f = dpdm::rx_command(timeout_us);
    if (f >= 0) {
        K2LOG("[VOOC] cmd 0x%02X frame 0x%03X\n", static_cast<unsigned>(f >> 1), static_cast<unsigned>(f));
        g_vooc_miss = 0;
    } else if (++g_vooc_miss % 150 == 1) {   // no frame: say which D+ pin moves, about every second
        const dpdm::EdgeCount c = dpdm::count_dp_edges(3000);
        K2LOG("[VOOC] no frame x%u, D+ falls in 3 ms: PA7=%u PB0=%u\n", static_cast<unsigned>(g_vooc_miss),
                     static_cast<unsigned>(c.pa7), static_cast<unsigned>(c.pb0));
    }
    return f;
}
ufcs::HsStep HwEnv::ufcs_open_step(bool begin) { return fctrig::ufcs_open_step(begin); }
void HwEnv::ufcs_open_cancel() { g_hs.cancel(); }
// VIVO: release PB1/PB2, set PA7/PB0 to analog input and
// init USART2; no D+/D- handshake. The hand-over of ufcs_claim() without the tuner.
bool HwEnv::vivo_open() {
    dpdm::set_dp(fc::Drive::HiZ);
    dpdm::set_dm(fc::Drive::HiZ);
    return uart2::claim();
}
bool HwEnv::ufcs_send(std::span<const std::uint8_t> tx) {
    const unsigned t = u(systick::millis());
    const bool ok = uart2::tx(tx);
    log_tx(tx);
    if (!ok) K2LOG("[UART2] tx failed t=%u n=%d\n", t, static_cast<int>(tx.size()));
    return ok;
}
std::size_t HwEnv::ufcs_recv(std::span<std::uint8_t> out) {
    const std::size_t n = uart2::rx(out);
    if (n > 0) log_rx(out.first(n));
    log_errors(false);
    return n;
}
void HwEnv::ufcs_close() {
    log_errors(true);
    uart2::release();
}
void HwEnv::log_ufcs_drop(std::span<const std::uint8_t> held, std::size_t used, ufcs::Why why) {
    char h[2 * ufcs::kHexChunk + 1];
    ufcs::hex(held.first(std::min(ufcs::kHexChunk, held.size())), h);
    K2LOG("[UFCS] drop t=%u why=%s used=%d have=%d %s\n", u(systick::millis()), ufcs::why_name(why), static_cast<int>(used),
          static_cast<int>(held.size()), h);
}
void HwEnv::log_ufcs_frame(const ufcs::Frame& f) {
    K2LOG("[UFCS] frame t=%u %s cmd=%d id=%d len=%d to=%d\n", u(systick::millis()), f.data ? "data" : "ctl", f.cmd, f.id,
          static_cast<int>(f.payload.size()), static_cast<int>(f.addr));
    if (f.data && f.cmd == ufcs::kDataOutputCap) {   // the [UART2] hex line is cut short; one decoded line per mode
        std::array<ufcs::Cap, ufcs::kMaxCaps> caps{};
        const std::size_t n = ufcs::decode_caps(f.payload, caps);
        for (std::size_t i = 0; i < n; i++)
            K2LOG("[UFCS] cap %d: %d-%dmV %d-%dmA\n", static_cast<int>(caps[i].pos), caps[i].min_mv, caps[i].max_mv,
                  caps[i].min_ma, caps[i].max_ma);
    }
    if (ufcs::Refusal r; f.data && f.cmd == ufcs::kDataRefuse && ufcs::decode_refuse(f.payload, r))
        K2LOG("[UFCS] refused %s cmd=%d id=%d: %s (%d)\n", r.type == 1 ? "data" : r.type == 0 ? "ctl" : K2_P("vendor"), r.cmd, r.id,
              ufcs::refuse_name(r.reason), r.reason);
}
void HwEnv::log_ufcs_busy_retry(std::uint32_t ms) { K2LOG("[UFCS] busy: Request again in %u ms\n", u(ms)); }
void HwEnv::log_ufcs_info(int ask, const ufcs::Answers& q) { log_ufcs_answer(ask, q); }
void HwEnv::log_ufcs_after(int ask, std::uint32_t ms) { log_ufcs_lost(ask, ms); }
std::uint32_t HwEnv::entropy() { return dpdm::cycles(); }
void HwEnv::log_ufcs_exit(bool acked, std::uint32_t ms, int vbus_mv) {
    K2LOG("[UFCS] exit %s after %u ms vbus=%d\n", acked ? K2_P("acked") : K2_P("unanswered"), u(ms), vbus_mv);
}
void HwEnv::log_ufcs_echo() { K2LOG("[UFCS] echo: own frames only, D+/D- shorted (no UFCS)\n"); }
void HwEnv::log_ufcs_retry(const char* what, int try_no, std::span<const std::uint8_t> pending) {
    char h[2 * ufcs::kHexChunk + 1];
    ufcs::hex(pending.first(std::min(ufcs::kHexChunk, pending.size())), h);
    K2LOG("[UFCS] retry t=%u %s try=%d pending=%d %s\n", u(systick::millis()), what, try_no, static_cast<int>(pending.size()), h);
}
void HwEnv::log_qc3_rejoin(int vbus_mv) { K2LOG("[FC] QC3 join: not taken at %d mV, full handshake\n", vbus_mv); }
void HwEnv::reset_bus() { dpdm::start_reset(); }
bool HwEnv::reset_busy() { return dpdm::reset_busy(); }
void HwEnv::idle_bus() { dpdm::idle(); }
void HwEnv::log_accp_exit(bool timeout, int vbus_mv, std::uint32_t ms) {
    K2LOG("[FC] ACCP exit: %s, VBUS %d mV after %u ms\n", timeout ? K2_P("timeout") : K2_P("reset"), vbus_mv, u(ms));
}

namespace {
#else
struct HwEnv final : fc::Env {
    const ufcs::Tuner& ufcs_tuner() override { return g_tuner; }
    std::uint32_t now_ms() override { return systick::millis(); }
    int vbus_mv() override {
        const auto v = power::vbus_fast_mv();   // the engine judges landed / band / source lost / overvoltage: no 2.5 s average
        return v ? *v : -1;
    }
    int dp_mv() override {
        const auto r = adc::read();
        return r ? r->dp_mv : -1;
    }
    int dm_mv() override {
        const auto r = adc::read();
        return r ? r->dm_mv : -1;
    }
    int ceiling_mv() override { return power::max_request_mv(); }
    link::Reason inline_reason() override { return guard_reason(); }
    bool silent_caps_only() override { return link::silent_caps_only_now(); }
    bool hv_locked() override { return loopguard::locked(); }   // the HID-cable loop 5 V lock: no legacy raise, a raised session aborts
    void set_dp(fc::Drive d) override { dpdm::set_dp(d); }
    void set_dm(fc::Drive d) override { dpdm::set_dm(d); }
    void play(std::span<const fc::Step> s) override { dpdm::play(s); }
    bool xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) override {
        for (int attempt = 0; attempt < 3; attempt++) {
            if (exchange_once(tx, rx)) return true;
            dpdm::set_dm(fc::Drive::V0);
        }
        return false;
    }
    // AFC: one attempt; on a miss D- goes low and the engine waits before its one retry.
    bool xfer_once(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx) override {
        if (exchange_once(tx, rx)) return true;
        dpdm::set_dm(fc::Drive::V0);
        return false;
    }
    void log_afc(int n, std::uint8_t tx, int rx, int vbus_mv) override {
        K2LOG("[AFC] n=%d tx=0x%02X rx=%d vbus=%d\n", n, static_cast<unsigned>(tx), rx, vbus_mv);
    }
    void log_afc_settle(int short_mv, int dm_mv, int waited_ms) override {
        K2LOG("[AFC] settle short=%dmV dm=%dmV waited=%dms\n", short_mv, dm_mv, waited_ms);
    }
    void log_reg(std::uint8_t reg, std::uint8_t value) override {
        K2LOG("[FC] reg 0x%02X = 0x%02X\n", reg, value);
    }
    void log_qc3(int vbus_mv, int pending_mv, int step_mv, int n) override {
        K2LOG("[QC3] vbus=%d pending=%d step=%d n=%d\n", vbus_mv, pending_mv, step_mv, n);
        // The Black Box shows each batch beside the VBUS samples: VBUS before it and the signed pulse count; the next
        // batch's mark carries the result, so a gap between pulses and voltage reads straight off the timeline.
        pdtrace::mark(pdtrace::kMarkQc3Batch, std::uint16_t(vbus_mv < 0 ? 0 : vbus_mv > 0xFFFF ? 0xFFFF : vbus_mv), std::uint16_t(std::int16_t(n)));
    }
    void log_qc3_floor(int floor_mv, int target_mv) override {
        K2LOG("[QC3] floor %d mV: down pulses no longer move VBUS (asked %d mV)\n", floor_mv, target_mv);
    }
    void log_qc3_rest(int level_mv, int target_mv) override {
        K2LOG("[QC3] holds %d mV: pulses move nothing (asked %d mV)\n", level_mv, target_mv);
    }
    void log_qc3_coarse(int step_mv) override {
        K2LOG("[QC3] coarse step ~%d mV/pulse on QC3+: charger steps like QC3\n", step_mv);
    }
    void log_plus_coarse(int step_mv) override { K2LOG("[QC3+] steps %d mV, not 20 mV\n", step_mv); }
#if K2_LAB
    void log_qc35(int tier_w, int step_mv, bool ok) override { K2LOG("[QC3+] tier query: %s (named %d W, two steps %d mV)\n", ok ? K2_P("20 mV steps") : K2_P("no QC3.5"), tier_w, step_mv); }
#endif
    void log_scp_floor(int floor_mv, int target_mv) override {
        K2LOG("[FC] SCP floor %d mV: VBUS held above the %d mV set\n", floor_mv, target_mv);
    }
    void log_scp_join(bool fell_back, int vbus_mv) override {
        if (fell_back) K2LOG("[FC] scp join: no SCP answer in the FCP session, fresh start vbus=%dmV\n", vbus_mv);
        else K2LOG("[FC] scp join: FCP session vbus=%dmV\n", vbus_mv);
    }
    void log_qc3_rejoin(int vbus_mv) override { K2LOG("[FC] QC3 join: not taken at %d mV, full handshake\n", vbus_mv); }
    void log_write(std::uint8_t reg, std::uint8_t value, bool acked) override {
        K2LOG("[FC] write 0x%02X = 0x%02X %s\n", reg, value, acked ? "ack" : K2_P("REFUSED"));
    }
    int vooc_rx(std::uint32_t timeout_us) override {
        const int f = dpdm::rx_command(timeout_us);
        if (f >= 0) {
            K2LOG("[VOOC] cmd 0x%02X frame 0x%03X\n", static_cast<unsigned>(f >> 1), static_cast<unsigned>(f));
            g_vooc_miss = 0;
        } else if (++g_vooc_miss % 150 == 1) {   // no frame: say which D+ pin moves, about every second
            const dpdm::EdgeCount c = dpdm::count_dp_edges(3000);
            K2LOG("[VOOC] no frame x%u, D+ falls in 3 ms: PA7=%u PB0=%u\n", static_cast<unsigned>(g_vooc_miss),
                         static_cast<unsigned>(c.pa7), static_cast<unsigned>(c.pb0));
        }
        return f;
    }
    ufcs::HsStep ufcs_open_step(bool begin) override { return fctrig::ufcs_open_step(begin); }
    void ufcs_open_cancel() override { g_hs.cancel(); }
    // VIVO: release PB1/PB2, set PA7/PB0 to analog input and
    // init USART2; no D+/D- handshake. The hand-over of ufcs_claim() without the tuner.
    bool vivo_open() override {
        dpdm::set_dp(fc::Drive::HiZ);
        dpdm::set_dm(fc::Drive::HiZ);
        return uart2::claim();
    }
    bool ufcs_send(std::span<const std::uint8_t> tx) override {
        const unsigned t = u(systick::millis());
        const bool ok = uart2::tx(tx);
        log_tx(tx);
        if (!ok) K2LOG("[UART2] tx failed t=%u n=%d\n", t, static_cast<int>(tx.size()));
        return ok;
    }
    std::size_t ufcs_recv(std::span<std::uint8_t> out) override {
        const std::size_t n = uart2::rx(out);
        if (n > 0) log_rx(out.first(n));
        log_errors(false);
        return n;
    }
    void ufcs_close() override {
        log_errors(true);
        uart2::release();
    }
    void log_ufcs_drop(std::span<const std::uint8_t> held, std::size_t used, ufcs::Why why) override {
        char h[2 * ufcs::kHexChunk + 1];
        ufcs::hex(held.first(std::min(ufcs::kHexChunk, held.size())), h);
        K2LOG("[UFCS] drop t=%u why=%s used=%d have=%d %s\n", u(systick::millis()), ufcs::why_name(why), static_cast<int>(used),
              static_cast<int>(held.size()), h);
    }
    void log_ufcs_frame(const ufcs::Frame& f) override {
        K2LOG("[UFCS] frame t=%u %s cmd=%d id=%d len=%d to=%d\n", u(systick::millis()), f.data ? "data" : "ctl", f.cmd, f.id,
              static_cast<int>(f.payload.size()), static_cast<int>(f.addr));
        if (f.data && f.cmd == ufcs::kDataOutputCap) {   // the [UART2] hex line is cut short; one decoded line per mode
            std::array<ufcs::Cap, ufcs::kMaxCaps> caps{};
            const std::size_t n = ufcs::decode_caps(f.payload, caps);
            for (std::size_t i = 0; i < n; i++)
                K2LOG("[UFCS] cap %d: %d-%dmV %d-%dmA\n", static_cast<int>(caps[i].pos), caps[i].min_mv, caps[i].max_mv,
                      caps[i].min_ma, caps[i].max_ma);
        }
        if (ufcs::Refusal r; f.data && f.cmd == ufcs::kDataRefuse && ufcs::decode_refuse(f.payload, r))
            K2LOG("[UFCS] refused %s cmd=%d id=%d: %s (%d)\n", r.type == 1 ? "data" : r.type == 0 ? "ctl" : K2_P("vendor"), r.cmd, r.id,
                  ufcs::refuse_name(r.reason), r.reason);
    }
    void log_ufcs_busy_retry(std::uint32_t ms) override { K2LOG("[UFCS] busy: Request again in %u ms\n", u(ms)); }
    void log_ufcs_info(int ask, const ufcs::Answers& q) override { log_ufcs_answer(ask, q); }
    void log_ufcs_after(int ask, std::uint32_t ms) override { log_ufcs_lost(ask, ms); }
    void log_ufcs_exit(bool acked, std::uint32_t ms, int vbus_mv) override {
        K2LOG("[UFCS] exit %s after %u ms vbus=%d\n", acked ? K2_P("acked") : K2_P("unanswered"), u(ms), vbus_mv);
    }
    void log_ufcs_echo() override { K2LOG("[UFCS] echo: own frames only, D+/D- shorted (no UFCS)\n"); }
    void log_ufcs_retry(const char* what, int try_no, std::span<const std::uint8_t> pending) override {
        char h[2 * ufcs::kHexChunk + 1];
        ufcs::hex(pending.first(std::min(ufcs::kHexChunk, pending.size())), h);
        K2LOG("[UFCS] retry t=%u %s try=%d pending=%d %s\n", u(systick::millis()), what, try_no, static_cast<int>(pending.size()), h);
    }
    void reset_bus() override { dpdm::start_reset(); }
    bool reset_busy() override { return dpdm::reset_busy(); }
    void idle_bus() override { dpdm::idle(); }
    void log_accp_exit(bool timeout, int vbus_mv, std::uint32_t ms) override {
        K2LOG("[FC] ACCP exit: %s, VBUS %d mV after %u ms\n", timeout ? K2_P("timeout") : K2_P("reset"), vbus_mv, u(ms));
    }
};
#endif

HwEnv g_env;
fc::Engine g_engine{g_env};
fc::Scanner g_scanner{g_engine, g_env};

// Hardware glue of the UFCS probe: the same open / send / receive / close as the engine's UFCS session
// (so the wire log lines are the same), but driven by the Prober, which never sends a Request.
#ifdef __arm__
}  // namespace

std::uint32_t ProbeHw::now_ms() { return systick::millis(); }
int ProbeHw::vbus_mv() { return g_env.vbus_mv(); }
bool ProbeHw::inline_now() { return link::inline_now() != link::Reason::None; }
bool ProbeHw::open(ufcs::Handshake& hs) { return ufcs_session_open(hs); }
bool ProbeHw::send(std::span<const std::uint8_t> b) { return g_env.ufcs_send(b); }
std::size_t ProbeHw::recv(std::span<std::uint8_t> out) { return g_env.ufcs_recv(out); }
ufcs::UartErrors ProbeHw::errors() { return uart2::errors(); }
void ProbeHw::close() { g_env.ufcs_close(); }
void ProbeHw::reset_bus() { dpdm::start_reset(); }

namespace {
#else
struct ProbeHw final : ufcs::ProbeEnv {
    std::uint32_t now_ms() override { return systick::millis(); }
    int vbus_mv() override { return g_env.vbus_mv(); }
    bool inline_now() override { return link::inline_now() != link::Reason::None; }
    bool open(ufcs::Handshake& hs) override { return ufcs_session_open(hs); }
    bool send(std::span<const std::uint8_t> b) override { return g_env.ufcs_send(b); }
    std::size_t recv(std::span<std::uint8_t> out) override { return g_env.ufcs_recv(out); }
    ufcs::UartErrors errors() override { return uart2::errors(); }
    void close() override { g_env.ufcs_close(); }
    void reset_bus() override { dpdm::start_reset(); }
};
#endif

ProbeHw g_probe_env;
ufcs::Prober g_prober{g_probe_env};

// How a trigger or a scan starts (fc::way): from the K2's own PD session or a dark charger through the PD exit, else straight. When the
// guard refuses for a PD contract and the exit is not taken, or a dark charger is not the K2's to wake, one line names the failing inputs.
[[gnu::noinline]] fc::Way request_way(bool allow_inline) {
    if (g_st.owned) return fc::Way::Straight;   // the exit's own second start
    fc::OwnSession o;
    o.probe = link::probe_now();
    o.vbus_mv = g_env.vbus_mv();
    o.own_rd = fusb302::own_rd();
    // A PD-silent attach (the charger test's Legacy steps, a listen, `pd silent`) holds no contract to leave: its caller owns that line.
    o.own_contract = fusb302::sink_status().state == pd::SinkState::Ready && !fusb302::legacy_only_active();
    // The charger test's own rule (self_supplied): a pinned Rd, a K2 fed by this VBUS, or a supply not decided yet.
    o.pinned = fusb302::self_powered() || power_source::bus_powered() || !power_source::decided();
    o.ra = fusb302::ra_active() || port_cable::holds();
    o.run = fusb302::run_owner();
    o.reread = fusb302::reread_status().state == pd::RereadState::Running;
    o.auto_read = survey::auto_wire_running();
    o.other = fusb302::sink_downstream() || fusb302::source_is_drp() || fusb302::wait_kind() == raguard::WaitKind::DualRolePort;
    o.listening = fusb302::listen_active() || fusb302::interrogate_running();
    const std::uint16_t why = fc::line_refusal(o);
    const fc::Way w = fc::way(o, allow_inline, why);
    if (w == fc::Way::NoVbus || (w == fc::Way::Straight && !allow_inline && link::inline_reason(o.probe) == link::Reason::PdContract)) {
        char names[96];
        fc::why_text(why, names);
        K2LOG("[FC] PD exit not taken: %s (VBUS %d mV, why=0x%x)\n", names, int(o.vbus_mv), unsigned(why));
    }
    return w;
}

// The PD exit begins: the request is held, the K2's Rd goes (the charger test's unit detach: Rd off, the CC path open, the sink
// forgotten), and poll() runs the rest (exit_poll). wake: a dark charger, there is no session to leave.
void exit_begin(bool wake, bool scan, Proto p, int mv, bool confirmed, int scp_ma, int ufcs_ma) {
    g_st.exit_scan = scan; g_st.exit_proto = p; g_st.exit_mv = mv; g_st.exit_confirmed = confirmed;
    g_st.exit_scp_ma = scp_ma; g_st.exit_ufcs_ma = ufcs_ma;
    g_st.refused = Fail::None;
    g_st.owned = true;
    fusb302::unit_detach();
    g_st.exit.begin(systick::millis(), wake);
    const int vbus = g_env.vbus_mv();
    if (wake) K2LOG("[FC] PD exit: the charger is dark (VBUS %d mV), waking it\n", vbus);
    else K2LOG("[FC] PD exit: the K2's own PD session, Rd off until VBUS is dark (VBUS %d mV)\n", vbus);
}

// Every end of a session the exit started (stop or reset inside the exit, a refusal, the trigger or scan over): the line goes
// passive, as the charger test ends it. Rd off and the charger dark; the next tool wakes it.
void exit_release() {
    if (!g_st.owned) return;
    g_st.owned = g_st.silent = false;
    fusb302::legacy_only(false);
    fusb302::rd_for_run(false);
    K2LOG("[FC] PD exit over: Rd off, line passive\n");
}

void exit_poll() {
    const link::Probe pr = link::probe_now();
    const int vbus = g_env.vbus_mv();
    switch (g_st.exit.poll(systick::millis(), vbus, pr.sticky_inline || link::far_sink_draws(pr))) {
    case fc::PdExit::Step::Wait: return;
    case fc::PdExit::Step::Attach:
        fusb302::unit_attach(true);   // PD-silent: the source's caps go unanswered, its D+/D- are the handshake's
        g_st.silent = true;
        if (g_st.exit.waking()) fusb302::try_other_line_once();   // nothing was seen on its line yet, as with `pd attach`
        K2LOG("[FC] PD exit: VBUS dark, PD-silent Rd attach\n");
        return;
    case fc::PdExit::Step::Start: {
        K2LOG("[FC] PD exit: vSafe5V (%d mV), the handshake goes\n", vbus);
        const Fail f = g_st.exit_scan ? scan_start(g_st.exit_confirmed, false)
                                      : start(g_st.exit_proto, g_st.exit_mv, g_st.exit_confirmed, false, g_st.exit_scp_ma,
                                              g_st.exit_ufcs_ma);
        if (f != Fail::None) {   // a tool took the lines meanwhile (the early Busy logs nothing): say so; poll() releases the Rd
            K2LOG("[FC] PD exit: the held request refused -> %s\n", fc::name(f));
            g_st.refused = f;
        }
        return;
    }
    case fc::PdExit::Step::NotDark:
        K2LOG("[FC] PD exit refused: VBUS stayed up after the K2's detach (%d mV): another source or sink feeds it\n", vbus);
        g_st.refused = Fail::Inline;
        exit_release();
        return;
    case fc::PdExit::Step::NoVbus:
        K2LOG("[FC] PD exit: no vSafe5V after the PD-silent attach (%d mV)\n", vbus);
        g_st.refused = Fail::NoVbus;
        exit_release();
        return;
    case fc::PdExit::Step::Load:
        K2LOG("[FC] PD exit refused: a load or sink behind the K2\n");
        g_st.refused = Fail::Inline;
        exit_release();
        return;
    }
}

}  // namespace

namespace {
std::uint32_t cycles_to_us(std::uint32_t c) { return c / 240; }   // DWT cycle counter runs at the 240 MHz core clock
}

LabXfer lab_ping(int retries) {
    const std::uint32_t t0 = dpdm::cycles();
    LabXfer r{false, 0, 0};
    while (r.tries < retries && !r.ok) {
        r.tries++;
        dpdm::set_dp(fc::Drive::V0p6);
        master_ping();
        r.ok = slave_ping();
        if (!r.ok) dpdm::set_dm(fc::Drive::V0);
    }
    r.us = cycles_to_us(dpdm::cycles() - t0);
    return r;
}

LabXfer lab_xfer(std::span<const std::uint8_t> tx, std::span<std::uint8_t> rx, int retries) {
    const std::uint32_t t0 = dpdm::cycles();
    LabXfer r{false, 0, 0};
    while (r.tries < retries && !r.ok) {
        r.tries++;
        r.ok = exchange_once(tx, rx);
        if (!r.ok) dpdm::set_dm(fc::Drive::V0);
    }
    r.us = cycles_to_us(dpdm::cycles() - t0);
    return r;
}

link::Reason guard_reason() {
    const link::Reason r = link::inline_now();
    // Our own PD-silent attach: the source's unanswered announcements are no contract (the charger test's Legacy override,
    // link::silent_caps_only); a load, a latched sink or a decoded Request still refuse.
    return r == link::Reason::PdContract && g_st.silent && link::silent_caps_only_now() ? link::Reason::None : r;
}
bool pd_exit_active() { return g_st.exit.active(); }

Fail start(Proto p, int target_mv, bool confirmed, bool allow_inline, int scp_ma, int ufcs_ma) {
    if (g_scanner.running() || g_st.exit.active() || dpsniff::armed() || g_prober.running() || svooc_trig::running())
        return Fail::Busy;   // the edge sniffer is passive and keeps the lines; the SuperVOOC trigger drives D-
    if (const fc::Way w = request_way(allow_inline); w != fc::Way::Straight) {   // the K2's own PD session or a dark charger first, then the handshake
        Fail pre = g_engine.precheck(p, target_mv, confirmed);
        if (pre == Fail::None && w == fc::Way::NoVbus) pre = Fail::NoVbus;
        if (pre == Fail::None) { exit_begin(w == fc::Way::Wake, false, p, target_mv, confirmed, scp_ma, ufcs_ma); return Fail::None; }
        K2LOG("[FC] start %s %dmV confirmed=%d -> %s (line kept)\n", fc::name(p), target_mv, confirmed ? 1 : 0, fc::name(pre));
        g_st.refused = pre;
        return pre;
    }
    const Fail f = g_engine.start(p, target_mv, confirmed, allow_inline, scp_ma, ufcs_ma);
    // The session drives the lines now: cancel a reset still holding them (also the one start() ran itself to end an
    // Exit_UFCS_Mode wait).
    if (f == Fail::None && dpdm::reset_busy()) dpdm::cancel_reset();
    K2LOG("[FC] start %s %dmV confirmed=%d inline_ok=%d -> %s (link: %s)\n", fc::name(p), target_mv,
                 confirmed ? 1 : 0, allow_inline ? 1 : 0, fc::name(f), link::name(guard_reason()));
    g_st.refused = f;
    return f;
}

void keep(bool on) { g_engine.keep(on); }

bool early_bias(bool begin) {
    if (begin && (g_scanner.running() || g_st.exit.active() || dpsniff::armed() || g_prober.running() || svooc_trig::running())) return false;
    const bool on = g_engine.early_bias(begin);
    if (begin) {
        if (on && dpdm::reset_busy()) dpdm::cancel_reset();
        K2LOG("[FC] early D+ bias -> %d\n", on ? 1 : 0);
    }
    return on;
}
bool biased() { return g_engine.biased(); }
void vooc_vendor(bool on) { g_engine.vooc_vendor(on); }

Fail join_scp(int target_mv, int scp_ma) {
    const Fail f = g_engine.join_scp(target_mv, scp_ma);
    K2LOG("[FC] join SCP %dmV ma=%d -> %s\n", target_mv, scp_ma, fc::name(f));
    return f;
}

Fail join_qc3(Proto p, int target_mv) {
    const Fail f = g_engine.join_qc3(p, target_mv);
    K2LOG("[FC] join %s %dmV -> %s\n", fc::name(p), target_mv, fc::name(f));
    return f;
}

#if K2_LAB
Fail probe_qc35() { return g_engine.probe_qc35(); }
#endif

Fail set_target(int target_mv, bool confirmed, int ufcs_ma, int scp_ma) {
    const Fail f = g_engine.set_target(target_mv, confirmed, ufcs_ma, scp_ma);
    K2LOG("[FC] target %dmV confirmed=%d -> %s\n", target_mv, confirmed ? 1 : 0, fc::name(f));
    return f;
}

Fail scan_start(bool confirmed, bool allow_inline) {
    if (g_st.exit.active() || dpsniff::armed() || g_prober.running() || svooc_trig::running()) return Fail::Busy;
    if (const fc::Way w = request_way(allow_inline); w != fc::Way::Straight) {   // the K2's own PD session or a dark charger first, then the scan
        Fail pre = g_scanner.precheck(confirmed);
        if (pre == Fail::None && (g_engine.state() == State::Negotiating || g_engine.state() == State::Active)) pre = Fail::Busy;
        if (pre == Fail::None && w == fc::Way::NoVbus) pre = Fail::NoVbus;
        if (pre == Fail::None) {
            g_scanner.forget();   // a scan the exit refuses never starts: the last one's results are not its own
            exit_begin(w == fc::Way::Wake, true, Proto::Qc2, 0, confirmed, 0, 0);
            return Fail::None;
        }
        K2LOG("[FC] scan start confirmed=%d -> %s (line kept)\n", confirmed ? 1 : 0, fc::name(pre));
        g_st.refused = pre;
        return pre;
    }
    const Fail f = g_scanner.start(confirmed, allow_inline);
    g_st.logged_results = 0;
    K2LOG("[FC] scan start confirmed=%d inline_ok=%d -> %s (link: %s)\n", confirmed ? 1 : 0,
                 allow_inline ? 1 : 0, fc::name(f), link::name(guard_reason()));
    g_st.refused = f;
    return f;
}
bool scan_running() { return g_scanner.running() || (g_st.exit.active() && g_st.exit_scan); }
// While the PD exit holds a scan the last scan's results are not this one's.
bool scan_done() { return !g_st.exit.active() && g_scanner.done(); }
std::size_t scan_step() { return g_st.exit.active() ? 0 : g_scanner.step(); }
Fail scan_fail() { return g_st.exit.active() ? Fail::None : g_scanner.fail(); }
std::span<const fc::ScanResult> scan_results() { return g_st.exit.active() ? std::span<const fc::ScanResult>{} : g_scanner.results(); }

const ufcs::Tuner& ufcs_tuner() { return g_tuner; }

TuneSet ufcs_set(ufcs::Field f, std::uint32_t v) {
    if (g_prober.running()) return TuneSet::Busy;   // a probe runs with one fixed tuner
    if (!ufcs::set(g_tuner, f, v)) return TuneSet::Range;
    K2LOG("[UFCS] tune %s=%u\n", ufcs::kFields[static_cast<std::size_t>(f)].name, u(v));
    return TuneSet::Ok;
}

bool ufcs_tuner_reset() {
    if (g_prober.running()) return false;
    g_tuner = ufcs::kDefaultTuner;
    K2LOG("[UFCS] tune reset to defaults\n");
    return true;
}

ufcs::ProbeStart ufcs_probe_start() {
    if (g_scanner.running() || dpsniff::armed() || g_engine.state() != State::Idle || svooc_trig::running())
        return ufcs::ProbeStart::Busy;
    if (dpdm::reset_busy() || g_engine.exiting()) return ufcs::ProbeStart::Resetting;   // let the source see the lines released first
    g_prober.set_tuner(g_tuner);
    const ufcs::ProbeStart s = g_prober.start();
    g_st.probe_was_running = s == ufcs::ProbeStart::Ok;
    K2LOG("[UFCS] probe start -> %s vbus=%d (link: %s)\n", ufcs::name(s), g_prober.result().vbus_start,
          link::name(link::inline_now()));
    return s;
}
bool ufcs_probe_running() { return g_prober.running(); }
bool ufcs_probe_done() { return g_prober.done(); }
void ufcs_probe_stop() { g_prober.stop(); }
std::span<const std::uint8_t> ufcs_probe_blob() { return g_prober.blob(); }
const ufcs::ProbeResult& ufcs_probe_result() { return g_prober.result(); }

bool svooc_running() { return svooc_trig::running(); }
bool ufcs_exiting() { return g_engine.exiting(); }

bool ufcs_questions(int n) { return g_engine.ufcs_questions(n); }

void stop(int ufcs_ask) {
    svooc_trig::stop();   // first: stop answering and let D- go
    g_st.refused = Fail::None;
    if (g_st.exit.active()) {   // stopped inside the PD exit: nothing was triggered, the line goes passive now
        g_st.exit.end();
        K2LOG("[FC] PD exit stopped\n");
        exit_release();
    }
    g_prober.stop();
    g_scanner.abort();
    g_engine.stop(ufcs_ask);
    K2LOG("[FC] stop: reset to 5V\n");
}

bool ufcs_opening() { return g_hs.running(); }

void poll() {
    dpdm::poll();
    svooc_trig::poll();
    g_prober.poll();
    if (g_st.probe_was_running && !g_prober.running()) {   // the probe just ended: one summary line
        g_st.probe_was_running = false;
        const ufcs::ProbeResult& r = g_prober.result();
        K2LOG("[UFCS] probe done t=%u %s hs=%s tx=%d rx=%d bytes=%d err=%u,%u,%u,%u vbus=%d..%d ms=%d\n", u(systick::millis()),
              ufcs::name(r.verdict), ufcs::name(r.hs_class), r.tx_frames, r.rx_frames, r.rx_bytes, u(r.err.framing),
              u(r.err.noise), u(r.err.overrun), u(r.err.parity), r.vbus_min, r.vbus_max, r.total_ms);
    }
    if (g_st.exit.active()) exit_poll();
    g_engine.poll();
    g_scanner.poll();
    const auto res = g_scanner.results();
    for (; g_st.logged_results < res.size(); g_st.logged_results++) {
        const fc::ScanResult &r = res[g_st.logged_results];
        K2LOG("[FC] scan %s %s %dmV\n", fc::name(r.proto),
                     r.reason == fc::Fail::Detected ? fc::log_name(State::Failed, r.reason) : fc::name(r.outcome), r.mv);
    }
    // The session the PD exit started is over (the scan done, the trigger stopped or failed, the lines released): its Rd goes.
    if (g_st.owned && !g_st.exit.active() && !g_scanner.running() && g_engine.state() != State::Negotiating &&
        g_engine.state() != State::Active && !g_engine.held() && !g_engine.exiting() && !dpdm::reset_busy())
        exit_release();
    if (g_engine.state() != g_st.last_state) {
        g_st.last_state = g_engine.state();
        const bool failure = fc::log_is_failure(g_st.last_state, g_engine.fail());
        K2LOG("[FC] %s %s vbus=%dmV target=%dmV tries=%d%s%s\n", fc::name(g_engine.proto()),
                     fc::log_name(g_st.last_state, g_engine.fail()), g_engine.reached_mv(), g_engine.target_mv(),
                     g_engine.vooc_tries(), failure ? K2_P(" reason=") : "", failure ? fc::name(g_engine.fail()) : "");
    }
}

void service_ufcs() {
    svooc_trig::service();   // the SuperVOOC wire's tick: D- let go on time after the last bit
    g_engine.service_ufcs();
}
void service_hs() { g_engine.service_hs(); }
bool paint_critical() { return g_engine.paint_critical(); }

Status status() {
    if (g_st.exit.active() && !g_st.exit_scan) {   // the PD exit holds the trigger: it reads as negotiating
        const auto m = power::read();
        return {State::Negotiating, g_st.exit_proto, Fail::None, g_st.exit_mv, 0, m ? m->vbus_mv : 0};
    }
    const bool refused = !g_engine.held() && fc::refusal_newer(g_engine.state(), g_st.refused);
    const Fail f = refused ? g_st.refused : g_engine.fail();
    // Always the live INA reading: the engine only tracks VBUS while it runs, so an idle status would
    // otherwise show 0 mV next to a charging phone.
    const auto m = power::read();
    return {refused ? State::Idle : g_engine.state(), g_engine.proto(), f, g_engine.target_mv(), g_engine.vooc_tries(), m ? m->vbus_mv : g_engine.reached_mv(), g_engine.adapter_mv(),
            int(g_engine.vooc_ident()), g_engine.held(), g_engine.qc3_still(), g_engine.qc3_floor_mv(), g_engine.plus_coarse_mv(), g_engine.qc3_pending_mv(), g_engine.ufcs_heard()};
}

const fc::Caps& caps() { return g_engine.caps(); }

}  // namespace k2::fctrig
