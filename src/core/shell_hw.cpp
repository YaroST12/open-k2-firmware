// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Debug shell glue, see k2/core/shell_hw.hpp.
#include "k2/core/shell_hw.hpp"
#include "shell_hw_detail.hpp"

#include <algorithm>
#include <array>
#include <cstdarg>
#include <optional>
#include <string_view>

#include "k2/fastcharge/accp.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/dpdm.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/core/fmt.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/lcd_timing.hpp"
#include "k2/core/gap_meter.hpp"
#include "k2/core/paint_meter.hpp"
#include "k2/core/round.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/fastcharge/qc.hpp"
#include "k2/fastcharge/ufcs.hpp"
#include "k2/drivers/uart2.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pdspec/plan.hpp"
#include "k2/fastcharge/vooc.hpp"
#include "k2/core/lab.hpp"
#include "k2/core/main_loop.hpp"
#include "k2/core/idle_hw.hpp"
#if K2_SELFTEST
#include "k2/core/math_selftest.hpp"
#endif
#include "k2/core/memstat.hpp"
#include "k2/core/shell.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/core/dbg_stream_hw.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/pd/diag_live.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/core/remote.hpp"
#include "k2/core/remote_proto.hpp"
#include "k2/core/storage.hpp"
#if K2_TWIN
#include "k2/twin/present.hpp"
#include "k2/twin/twin_hw.hpp"
#endif
#include "tusb.h"
#include "k2/ui/ui.hpp"

namespace k2::shell_hw {

namespace detail {
constinit State g_st;
}  // namespace detail

namespace {

constexpr std::uint32_t kWriteTimeoutMs = 50;   // a stalled host must not stall the main loop

using detail::g_st;
using detail::kLabAbortMv;


// Whole text to the host, waiting briefly for FIFO room (the help text is longer than the FIFO). The wait keeps the 1 ms PD
// service going through the main loop's idle hook, as a long LCD draw does: a slow or stalled host must not starve PD.
void put_raw(std::string_view s) {
    if (!g_st.session || usb::cdc_hold()) return;
    const std::uint32_t t0 = systick::millis();
    g_st.putting = true;
    while (!s.empty()) {
        const std::uint32_t n = tud_cdc_write(s.data(), static_cast<std::uint32_t>(s.size()));
        s.remove_prefix(n);
        if (s.empty()) break;
        tud_cdc_write_flush();
        tud_task();
        mainloop::idle_hook();
        if (systick::millis() - t0 > kWriteTimeoutMs) break;
    }
    g_st.putting = false;
}

void put_impl(std::string_view s) {
    shell::write_text(s, [](void*, std::string_view v) { put_raw(v); }, nullptr);
}

inline void put(std::string_view s) { detail::put(s); }

[[gnu::noinline]] void tput(const char* f, ...) {
    char b[192];
    va_list ap;
    va_start(ap, f);
    const std::size_t n = fmt::vformat(std::span<char>(b, sizeof b), f, ap);
    va_end(ap);
    put({b, n});
}

// usb::log tap: one chip log line to the terminal; dropped when the FIFO has no room.
void tap(std::string_view line) {
    if (!g_st.log_on || !g_st.session || usb::cdc_hold() || g_st.putting) return;   // a screenshot owns the pipe; or a put() is mid-text
    while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.remove_suffix(1);
    if (tud_cdc_write_available() < line.size() + 2) return;
    tud_cdc_write(line.data(), static_cast<std::uint32_t>(line.size()));
    tud_cdc_write("\r\n", 2);
}

#if K2_SHELL_CMDS
const char* fc_reason(remote::Status s) {
    if (s == remote::Status::Ok) return nullptr;
    if (s == remote::Status::Busy) return "busy";
    const fc::Fail f = fctrig::status().fail;
    return f == fc::Fail::None ? K2_P("refused") : fc::name(f);
}

void raw_to_hiz_impl() {
    if (!g_st.raw_dp && !g_st.raw_dm) return;
    dpdm::set_dp(dpdm::Drive::HiZ);
    dpdm::set_dm(dpdm::Drive::HiZ);
    g_st.raw_dp = g_st.raw_dm = false;
    dpdm::start_reset();   // 0 V for 500 ms, then passive idle: the charger is back at 5 V
}

void fc_stop() {
    g_st.remote->fc_cmd(remote::kFcReset, 0, 0, 0);
    g_st.fc_started = false;
}

void silent_end_impl() {
    if (!g_st.silent_until) return;
    g_st.silent_until = 0;
    fusb302::legacy_only(false);
}

using detail::raw_to_hiz;
using detail::silent_end;

#if K2_LAB
void sniff_stop() {
    dpsniff::cancel();
    const dpsniff::StreamStats st = dpsniff::stream_stats();
    tput(K2_P("sniff stats edges=%u overruns=%u bytes=%u\r\n"), static_cast<unsigned>(st.edges),
         static_cast<unsigned>(st.overruns), static_cast<unsigned>(st.bytes));
}
#endif
#endif  // K2_SHELL_CMDS

// End the debug stream and print its counters: the `trace stats` line is what tools/pd_trace.py checks, the `stream stats`
// line (sent/lost per kind) is what tools/k2_stream.py checks.
void stream_stop() {
    const std::uint8_t mask = dbg_hw::stream_mask();
    const dbg::Stats s = dbg_hw::stop();
    if (mask & dbg::kTrace) {
        tput(K2_P("trace stats records=%u lost=%u\r\n"), static_cast<unsigned>(s.trace_records),
             static_cast<unsigned>(s.trace_lost));
    }
    tput(K2_P("stream stats frames=%u trace=%u/%u log=%u/%u run=%u/%u power=%u folded=%u same=%u stalls=%u\r\n"),
         static_cast<unsigned>(s.frames), static_cast<unsigned>(s.trace_records), static_cast<unsigned>(s.trace_lost),
         static_cast<unsigned>(s.log_entries), static_cast<unsigned>(s.log_lost), static_cast<unsigned>(s.run_events),
         static_cast<unsigned>(s.run_lost), static_cast<unsigned>(s.power_frames), static_cast<unsigned>(s.power_folded),
         static_cast<unsigned>(s.power_same), static_cast<unsigned>(s.stalls));
}

// The debug stream on or off (mask 0), shared by Cmd::CdcStream and the shell's stream / trace words. Read-only on the rings
// and the CDC port: no arming rules, nothing it could disturb. nullptr = done, else the refusal.
const char* stream_set(unsigned mask, unsigned hz, bool history) {
    if (mask == 0) {
        if (!dbg_hw::running()) return K2_P("no stream running");
        stream_stop();
        return nullptr;
    }
    if (dbg_hw::running()) return K2_P("already streaming (stream off first)");
    dbg_hw::start(static_cast<std::uint8_t>(mask), static_cast<std::uint16_t>(hz), history);
    return nullptr;
}

#if K2_SHELL_CMDS   // the CDC command parser and its backend: K2_LAB=1 only (k2sh runs the shipping words over HID)

// ---- protocol lab (k2/core/lab.hpp): the table is parsed and confirm-checked by the shell; this runs it ----

#if K2_LAB
constexpr int kLabDefaultRetries = 3;
constexpr unsigned kMaxPulses = 200;
#endif

void service() {   // let the CDC FIFO drain during a long command
    tud_cdc_write_flush();
    tud_task();
}

// One result line: `cmd k=v ...` (human) or `{"cmd":"..","k":v,..}` (--json, for tools/proto_lab.py).
struct Line {
    char b[200];
    std::size_t n = 0;
    bool json = false;
    Line() = default;   // plain text, no command name
    [[gnu::noinline]] explicit Line(const lab::Cmd& c, const char* name) { reset(c, name); }
    [[gnu::noinline]] explicit Line(const lab::Cmd& c) { reset(c, lab::name(c.id)); }
    [[gnu::noinline]] void reset(const lab::Cmd& c, std::string_view name) {
        n = 0;
        json = c.o.json;
        if (json) {
            append(K2_P("{\"cmd\":\""));
            append(name);
            append("\"");
        } else {
            append(name);
        }
    }
    [[gnu::noinline]] void append(std::string_view sv) {
        if (strpack::is_packed(sv)) {
            strpack::Reader r(sv.data());
            for (int ch; n + 1 < sizeof b && (ch = r.next()) >= 0;) b[n++] = static_cast<char>(ch);
            return;
        }
        const std::size_t avail = n < sizeof b ? sizeof b - 1 - n : 0;   // the same cut as fmt::format: 199 characters at most
        const std::size_t take = sv.size() < avail ? sv.size() : avail;
        for (std::size_t i = 0; i < take; i++) b[n++] = sv[i];
    }
    // The literals and keys: one strlen here, not one per call site.
    [[gnu::noinline]] void append(const char* s) { append(std::string_view(s)); }
    [[gnu::noinline]] void reset(const lab::Cmd& c, const char* name) { reset(c, std::string_view(name)); }
    [[gnu::noinline]] void key(const char* k) {
        append(json ? ",\"" : " ");
        append(k);
        append(json ? "\":" : "=");
    }
    [[gnu::noinline]] void add(const char* f, ...) {
        if (n >= sizeof b) return;
        va_list ap;
        va_start(ap, f);
        n += fmt::vformat(std::span<char>(b + n, sizeof b - n), f, ap);
        va_end(ap);
    }
    [[gnu::noinline]] void u(const char* k, std::uint32_t v) { key(k); add("%u", static_cast<unsigned>(v)); }
    [[gnu::noinline]] void i(const char* k, int v) { key(k); add("%d", v); }
    [[gnu::noinline]] void x(const char* k, unsigned v) { key(k); add(json ? "%u" : K2_P("0x%02X"), v); }
    [[gnu::noinline]] void t(const char* k, bool v) {
        key(k);
        append(json ? (v ? "true" : K2_P("false")) : (v ? "1" : "0"));
    }
    [[gnu::noinline]] void s(const char* k, const char* v) {
        key(k);
        if (json) append("\"");
        append(v ? v : K2_P("(null)"));
        if (json) append("\"");
    }
    [[gnu::noinline]] void hex(const char* k, std::span<const std::uint8_t> d) {
        key(k);
        if (json) append("\"");
        for (std::uint8_t v : d) {
            const char h[2] = {"0123456789ABCDEF"[v >> 4], "0123456789ABCDEF"[v & 15]};  // k2-plain: indexed per digit
            append({h, 2});
        }
        if (json) append("\"");
    }
    [[gnu::noinline]] void send() {
        if (json) append("}");
        append("\r\n");
        put({b, n});
        service();
    }
};

#if K2_LAB   // the lab families and the raw dp/dm, cc open, pd silent/rescan, sniff words
// Which numeric options / flags a command honours. The grammar accepts all of them; an option a command
// does not use is refused instead of being silently ignored.
enum : std::uint8_t { kRetries = 1, kTimeout = 2, kPulse = 4, kHold = 8, kWatch = 16, kKeep = 64 };

constexpr std::uint8_t allowed_opts(lab::Id id) {
    using I = lab::Id;
    switch (id) {
    case I::AccpPing: case I::AccpRead: case I::AccpWrite: case I::AccpDump: case I::AccpRaw: return kRetries | kKeep;
    case I::Qc3Up: case I::Qc3Down: case I::Qc3pUp: case I::Qc3pDown: return kPulse | kKeep;
    case I::Dpdm: return kHold | kKeep;
    case I::Vbus: return kWatch;
    case I::UfcsPing: case I::UfcsCaps: case I::UfcsRaw: return kTimeout;
    case I::VoocListen: case I::VoocAnswer: return kTimeout | kKeep;
    default: return 0;   // engine-driven requests and PD verbs: defaults only (hs / frame-gap options are reserved)
    }
}

constexpr auto kAllowedOpts = []() {
    std::array<std::uint8_t, static_cast<std::size_t>(lab::Id::Count)> a{};
    for (std::size_t i = 0; i < a.size(); i++) a[i] = allowed_opts(static_cast<lab::Id>(i));
    return a;
}();

[[gnu::noinline]] const char* check_opts(const lab::Cmd& c) {
    const unsigned ok = kAllowedOpts[static_cast<std::size_t>(c.id)];
    const lab::Opts& o = c.o;
    using F = std::uint32_t lab::Opts::*;
    struct Rule { F a, b; unsigned bit; const char* msg; };   // set when o.*a or o.*b is non-zero
    static constexpr Rule kRules[] = {
        {&lab::Opts::retries, &lab::Opts::retries, kRetries, K2_P("--retries is not used by this command")},
        {&lab::Opts::timeout_ms, &lab::Opts::timeout_ms, kTimeout, K2_P("--timeout-ms is not used by this command")},
        {&lab::Opts::pulse_us, &lab::Opts::gap_us, kPulse, K2_P("--pulse-us/--gap-us are not used by this command")},
        {&lab::Opts::hold_ms, &lab::Opts::hold_ms, kHold, K2_P("--hold-ms is not used by this command")},
        {&lab::Opts::watch_ms, &lab::Opts::watch_ms, kWatch, K2_P("--watch is not used by this command")},
        {&lab::Opts::sop, &lab::Opts::sop, 0, K2_P("--sop: PD message injection is not implemented in this firmware")},
        {&lab::Opts::hs_ms, &lab::Opts::frame_gap_us, 0, K2_P("--hs-ms/--frame-gap-us are reserved (engine timing hooks not added)")},
    };
    for (const Rule& r : kRules) if ((o.*r.a | o.*r.b) != 0 && !(ok & r.bit)) return r.msg;
    if ((o.hold || o.release) && !(ok & kKeep)) return K2_P("--hold/--release are not used by this command");
    if ((o.mask || o.cycles || o.pace || o.max_s || o.max_trans) && c.id != lab::Id::PdStressStart)
        return K2_P("--mask/--cycles/--pace/--max-s/--max-trans are used by pdstress start only");
    return nullptr;
}

// Nothing else may own the pins; `drives` adds the rules of the raw `dp`/`dm` commands.
const char* lab_guard(bool drives) {
    if (g_st.ui->ports_busy()) return K2_P("busy (protocol scan or release running)");
    if (dpsniff::armed() || dpsniff::streaming()) return K2_P("busy (sniff active)");
    if (fctrig::scan_running()) return K2_P("busy (scan running)");
    if (fctrig::ufcs_probe_running()) return K2_P("busy (ufcs probe running)");
    if (drives) {
        if (g_st.ui->link().inline_mode()) return K2_P("a sink is attached");
        if (power::max_vbus_mv() == 0) return K2_P("no power monitor");
        if (loopguard::locked()) return loopguard::kLockText;   // raw D+/D- levels are legacy raises
    }
    return nullptr;
}

bool over_abort_mv() {
    const auto pm = power::read();
    return pm && pm->vbus_mv > kLabAbortMv;
}

const char* abort_lines() {
    raw_to_hiz();
    return K2_P("abort: VBUS above 12 V, lines released");
}

void lab_vbus_line(const lab::Cmd& c) {
    Line l(c);
    l.u("ms", systick::millis());
    const auto pm = power::read();
    const auto r = adc::read();
    l.i("mv", pm ? int(pm->vbus_mv) : -1);
    l.i("ma", pm ? int(pm->current_ma) : -1);
    l.i("dp", r ? int(r->dp_mv) : -1);
    l.i("dm", r ? int(r->dm_mv) : -1);
    l.send();
}

void accp_line(const lab::Cmd& c, int reg, bool is_write, std::span<const std::uint8_t> rx,
               const fctrig::LabXfer& r) {
    Line l(c);
    l.x("reg", static_cast<unsigned>(reg));
    l.t("link", r.ok);
    bool ack;
    if (is_write) {
        ack = r.ok && accp::parse_write_ack(rx);
    } else {
        const auto v = r.ok ? accp::parse_read(rx) : std::nullopt;
        ack = v.has_value();
        if (ack) l.x("val", *v);
    }
    l.t("ack", ack);
    l.hex("rx", rx);
    l.u(K2_P("tries"), r.tries);
    l.u("us", r.us);
    l.send();
}

const char* lab_accp(const lab::Cmd& c) {
    using I = lab::Id;
    if (const char* why = lab_guard(true)) return why;
    const int retries = c.o.retries ? static_cast<int>(c.o.retries) : kLabDefaultRetries;
    g_st.raw_dp = g_st.raw_dm = true;   // the exchange drives both lines: the session end must release them
    if (c.id == I::AccpPing) {
        const fctrig::LabXfer r = fctrig::lab_ping(retries);
        Line l(c);
        l.t("ack", r.ok);
        l.u(K2_P("tries"), r.tries);
        l.u("us", r.us);
        l.send();
    } else if (c.id == I::AccpRaw) {
        if (c.nbytes < 2 || c.nbytes > fctrig::kLabMaxFrame - 1) return K2_P("frame is 2..5 bytes before the CRC");
        std::array<std::uint8_t, fctrig::kLabMaxFrame> tx{};
        std::copy_n(c.bytes.begin(), c.nbytes, tx.begin());
        tx[c.nbytes] = accp::crc8(std::span<const std::uint8_t>(tx.data(), c.nbytes));
        std::array<std::uint8_t, 3> rx{};
        const fctrig::LabXfer r = fctrig::lab_xfer(std::span<const std::uint8_t>(tx.data(), c.nbytes + 1),
                                                   std::span<std::uint8_t>(rx.data(), 2), retries);
        accp_line(c, c.bytes[1], true, std::span<const std::uint8_t>(rx.data(), 2), r);
    } else {
        unsigned from = c.a[0], to = from;
        if (c.id == I::AccpRead && c.na > 1) {
            if (c.a[1] == 0 || c.a[1] > 64) return K2_P("n is 1..64");
            to = from + c.a[1] - 1;
        } else if (c.id == I::AccpDump) {
            to = c.a[1];
        }
        if (to > 255) return K2_P("register range passes 0xFF");
        for (unsigned reg = from; reg <= to; reg++) {
            std::array<std::uint8_t, 3> rx{};
            fctrig::LabXfer r;
            if (c.id == I::AccpWrite) {
                const auto tx = accp::write_frame(static_cast<std::uint8_t>(reg), static_cast<std::uint8_t>(c.a[1]));
                r = fctrig::lab_xfer(tx, std::span<std::uint8_t>(rx.data(), 2), retries);
                accp_line(c, static_cast<int>(reg), true, std::span<const std::uint8_t>(rx.data(), 2), r);
            } else {
                const auto tx = accp::read_frame(static_cast<std::uint8_t>(reg));
                r = fctrig::lab_xfer(tx, rx, retries);
                accp_line(c, static_cast<int>(reg), false, rx, r);
            }
            if (over_abort_mv() && !g_st.fc_started) return abort_lines();
        }
    }
    if (c.o.release) raw_to_hiz();
    return nullptr;
}

// qc3 / qc3+ up|down: pulse trains on the continuous-mode baseline (D+ 0.6 V, D- 3.3 V, set with dpdm).
const char* lab_qc_pulse(const lab::Cmd& c) {
    using I = lab::Id;
    if (const char* why = lab_guard(true)) return why;
    if (!g_st.raw_dp || !g_st.raw_dm) return K2_P("set the baseline first: dpdm 0.6 3.3 confirm");
    const bool plus = c.id == I::Qc3pUp || c.id == I::Qc3pDown;
    const bool up = c.id == I::Qc3Up || c.id == I::Qc3pUp;
    const unsigned n = c.na ? c.a[0] : 1;
    if (n == 0 || n > kMaxPulses) return K2_P("pulse count is 1..200");
    const std::uint32_t plus_hold = up ? qc::kQc3PlusPulseUs : qc::kQc3PlusDownPulseUs;
    const std::uint32_t hold = c.o.pulse_us ? c.o.pulse_us : (plus ? plus_hold : qc::kQc3PulseUs);
    const std::uint32_t gap = c.o.gap_us ? c.o.gap_us : (plus ? qc::kQc3PlusGapUs : qc::kQc3GapUs);
    const unsigned per_chunk = std::clamp<unsigned>(18000u / (hold + gap), 1u, 15u);   // one play() masks IRQs <= ~20 ms
    const auto before = power::read();
    const std::uint32_t t0 = dpdm::cycles();
    for (unsigned done = 0; done < n;) {
        fc::StepList<32> l;
        const unsigned m = std::min(per_chunk, n - done);
        for (unsigned k = 0; k < m; k++) {
            if (up) l.push(dpdm::Drive::V3p3, dpdm::Drive::V3p3, hold);
            else l.push(dpdm::Drive::V0p6, dpdm::Drive::V0p6, hold);
            l.push(dpdm::Drive::V0p6, dpdm::Drive::V3p3, gap);
        }
        dpdm::play(l.span());
        done += m;
        if (over_abort_mv()) return abort_lines();
    }
    const std::uint32_t us = (dpdm::cycles() - t0) / 240;
    systick::delay_ms(150);   // let VBUS settle before the read-back (real ms; 50 nominal was ~135-265 real)
    const auto after = power::read();
    Line l(c);
    l.u("n", n);
    l.u(K2_P("pulse_us"), hold);
    l.u(K2_P("gap_us"), gap);
    l.u("us", us);
    l.i(K2_P("mv_before"), before ? int(before->vbus_mv) : -1);
    l.i(K2_P("mv_after"), after ? int(after->vbus_mv) : -1);
    l.send();
    if (c.o.release) raw_to_hiz();
    return nullptr;
}

// Engine-driven requests (qc2 / qc3 set / afc / fcp / scp / vooc wake / ufcs / vivo): the engine owns the
// handshake, timing and safety rules, so only the target (and the SCP current) is a parameter.
const char* lab_engine(const lab::Cmd& c) {
    using I = lab::Id;
    fc::Proto p;
    int mv = static_cast<int>(c.a[0]);
    switch (c.id) {
    case I::Qc2: p = fc::Proto::Qc2; break;
    case I::Qc3Set: p = fc::Proto::Qc3; break;
    case I::Qc3pSet: p = fc::Proto::Qc3Plus; break;
    case I::Afc: p = fc::Proto::Afc; break;
    case I::Fcp: p = fc::Proto::Fcp; break;
    case I::Scp: p = fc::Proto::Scp; break;
    case I::VoocWake: p = fc::Proto::Vooc; mv = 5000; break;
    case I::UfcsRequest: p = fc::Proto::Ufcs; break;
    default: p = fc::Proto::Vivo; break;   // VivoRequest
    }
    if (shell::mv_over_limit(mv, power::max_request_mv())) return K2_P("mV over this K2's limit");
    if (const char* why = lab_guard(false)) return why;
    remote::Status s;
    if (c.id == I::Scp) {
        // fc_cmd carries no current: same checks as Remote::fc_cmd, then the engine call with the SCP current.
        const fctrig::Fail f = fctrig::start(p, mv, c.o.confirm, false, static_cast<int>(c.a[1]));
        s = f == fctrig::Fail::None ? remote::Status::Ok : f == fctrig::Fail::Busy ? remote::Status::Busy : remote::Status::BadArg;
    } else {
        s = g_st.remote->fc_cmd(remote::kFcTrigger, static_cast<std::uint8_t>(p), static_cast<std::uint16_t>(mv),
                             c.o.confirm ? remote::kFcConfirm : 0);
    }
    if (s == remote::Status::Ok) g_st.fc_started = true;
    if (const char* why = fc_reason(s)) return why;
    Line l(c);
    l.u(K2_P("target_mv"), static_cast<unsigned>(mv));
    if (c.id == I::Scp) l.u("ma", c.a[1]);
    else if (c.na > 1) l.u(K2_P("ma_applied"), 0);   // the engine has a fixed current for this protocol
    l.send();
    return nullptr;
}

const char* lab_vooc_frames(const lab::Cmd& c) {
    if (const char* why = lab_guard(true)) return why;
    if (fctrig::status().state != fc::State::Idle) return "busy";
    g_st.raw_dp = g_st.raw_dm = true;
    dpdm::set_dp(dpdm::Drive::Listen);
    dpdm::set_dm(dpdm::Drive::RxPulldown);
    const std::uint32_t to_ms = c.o.timeout_ms ? c.o.timeout_ms : 1000;
    const std::uint32_t t0 = dpdm::cycles();
    const int f = dpdm::rx_command(to_ms * 1000u);
    Line l(c);
    l.t(K2_P("frame"), f >= 0);
    if (f >= 0) {
        l.x(K2_P("frame_raw"), static_cast<unsigned>(f));
        l.x("cmd", vooc::frame_cmd(static_cast<std::uint16_t>(f)));
        if (c.id == lab::Id::VoocAnswer) {
            const bool match = vooc::frame_cmd(static_cast<std::uint16_t>(f)) == c.a[0];
            l.t(K2_P("match"), match);
            if (match) l.t("sent", dpdm::tx_reply(static_cast<std::uint16_t>(c.a[1])));
        }
    }
    l.u("us", (dpdm::cycles() - t0) / 240);
    l.send();
    if (c.o.release) raw_to_hiz();
    return nullptr;
}

const char* lab_dpdm(const lab::Cmd& c) {
    const auto d0 = static_cast<dpdm::Drive>(c.a[0]), d1 = static_cast<dpdm::Drive>(c.a[1]);
    const bool raise = d0 != dpdm::Drive::HiZ || d1 != dpdm::Drive::HiZ;
    if (const char* why = lab_guard(raise)) return why;
    if (raise && (fctrig::status().state != fc::State::Idle)) return "busy";
    dpdm::set_dp(d0);
    dpdm::set_dm(d1);
    g_st.raw_dp = d0 != dpdm::Drive::HiZ;
    g_st.raw_dm = d1 != dpdm::Drive::HiZ;
    if (c.o.hold_ms) {
        const std::uint32_t t0 = systick::millis();
        while (systick::millis() - t0 < c.o.hold_ms) {
            if (over_abort_mv()) return abort_lines();
            service();
        }
        raw_to_hiz();   // held for the asked time, then released: HiZ and a line reset
    } else if (c.o.release) {
        raw_to_hiz();
    }
    return nullptr;
}

const char* lab_vbus(const lab::Cmd& c) {
    lab_vbus_line(c);
    if (!c.o.watch_ms) return nullptr;
    const std::uint32_t t0 = systick::millis();
    std::uint32_t next = t0 + 100;
    while (systick::millis() - t0 < c.o.watch_ms) {
        service();
        if (static_cast<std::int32_t>(systick::millis() - next) >= 0) {
            next += 100;
            lab_vbus_line(c);
        }
    }
    return nullptr;
}

[[gnu::noinline]] const char* lab_pd_caps(const lab::Cmd& c) {
    const pd::SourceCaps& caps = fusb302::caps();
    Line l(c);
    l.t(K2_P("valid"), caps.valid);
    l.u("pdos", caps.valid ? caps.num_pdos : 0);
    // GET_PDOS's tail: PDP W, its source (0 none, 1 extended caps, 2 derived), EPR PDP W, the raw header.
    const pd::SourceCapsExt& x = fusb302::ext().caps_ext;
    const std::uint8_t sce = x.valid ? x.pdp_w : 0;
    const std::uint32_t pdp = caps.valid ? round::mw_to_w(pdspec::max_pdp_mw(caps, sce)) : 0;
    l.u(K2_P("pdp_w"), pdp);
    l.u(K2_P("pdp_src"), sce ? 1u : pdp ? 2u : 0u);
    l.u(K2_P("epr_pdp_w"), x.valid ? x.epr_pdp_w : 0);
    l.u(K2_P("hdr"), caps.raw_header);
    l.send();
    for (unsigned i = 0; caps.valid && i < caps.num_pdos && i < pd::kMaxPdos; i++) {
        l.reset(c, K2_P("pd.pdo"));
        l.u("pos", i + 1);
        l.u("raw", caps.pdos[i].raw);
        l.u(K2_P("min_mv"), caps.pdos[i].min_mv);
        l.u(K2_P("max_mv"), caps.pdos[i].max_mv);
        l.u(K2_P("max_ma"), caps.pdos[i].max_ma);
        l.send();
    }
    return nullptr;
}

[[gnu::noinline]] void lab_ufcs_caps(const lab::Cmd& c, Line& l, std::span<const std::uint8_t> payload) {
    std::array<ufcs::Cap, ufcs::kMaxCaps> caps{};
    const std::size_t k = ufcs::decode_caps(payload, caps);
    for (std::size_t i = 0; i < k; i++) {
        l.reset(c, K2_P("ufcs.cap"));
        l.u("pos", static_cast<std::uint32_t>(caps[i].pos));
        l.u(K2_P("min_mv"), static_cast<std::uint32_t>(caps[i].min_mv));
        l.u(K2_P("max_mv"), static_cast<std::uint32_t>(caps[i].max_mv));
        l.u(K2_P("max_ma"), static_cast<std::uint32_t>(caps[i].max_ma));
        l.send();
    }
}

// UFCS bus access (USART2, 115200 8N1): claims the port for the command and always releases it.
// No D+/D- handshake here; a source that needs it is driven by `ufcs request`.
[[gnu::noinline]] const char* lab_ufcs(const lab::Cmd& c) {
    using I = lab::Id;
    if (const char* why = lab_guard(true)) return why;
    if (fctrig::status().state != fc::State::Idle) return "busy";
    if (!uart2::claim()) return K2_P("USART2 busy");
    std::array<std::uint8_t, 40> tx{};
    std::size_t n = 0;
    if (c.id == I::UfcsRaw) {
        for (std::size_t i = 0; i < c.nbytes; i++) tx[i] = c.bytes[i];
        n = c.nbytes;
    } else if (c.id == I::UfcsCaps) {
        n = ufcs::encode_control(tx, ufcs::kCtlGetOutputCap, 0);
    } else {
        n = ufcs::encode_control(tx, ufcs::kCtlPing, 0);
    }
    std::array<std::uint8_t, 96> rx{};
    std::size_t got = 0;
    const std::uint32_t to = c.o.timeout_ms ? c.o.timeout_ms : 300;
    const std::uint32_t t0 = systick::millis();
    const bool sent = uart2::tx(std::span<const std::uint8_t>(tx.data(), n));
    while (sent && systick::millis() - t0 < to && got < rx.size()) {
        got += uart2::rx(std::span<std::uint8_t>(rx.data() + got, rx.size() - got));
        service();
    }
    uart2::release();
    Line l(c);
    l.t("sent", sent);
    l.hex("tx", std::span<const std::uint8_t>(tx.data(), n));
    l.u(K2_P("rx_len"), static_cast<std::uint32_t>(got));
    l.hex("rx", std::span<const std::uint8_t>(rx.data(), std::min<std::size_t>(got, lab::kMaxBytes)));
    ufcs::Frame f;
    std::size_t used = 0;
    const bool frame = ufcs::decode(std::span<const std::uint8_t>(rx.data(), got), f, used) == ufcs::Parse::Ok;
    l.t(K2_P("frame"), frame);
    if (frame) {
        l.u("cmd", f.cmd);
        l.t("data", f.data);
    }
    l.send();
    if (frame && f.data && c.id == I::UfcsCaps) lab_ufcs_caps(c, l, f.payload);
    return nullptr;
}

// UFCS tuner (RAM only) and the 5 V probe. `set` / `reset` / `probe` need an idle bus (no test, scan, sniff or
// trigger); `show` and `result` only read. The probe is asynchronous: `ufcs probe` starts it, `ufcs result`
// (or the [UFCS] probe done log line) tells when it ended. It never leaves 5 V and never sends a Request.
[[gnu::noinline]] void ufcs_tune_line(const lab::Cmd& c, ufcs::Field f) {
    const ufcs::FieldDef& d = ufcs::kFields[static_cast<std::size_t>(f)];
    Line l(c, K2_P("ufcs.tune"));
    l.s(K2_P("field"), d.name);
    l.u("val", ufcs::get(fctrig::ufcs_tuner(), f));
    l.u("def", d.def);
    l.u("lo", d.lo);
    l.u("hi", d.hi);
    l.send();
}

[[gnu::noinline]] void ufcs_result_lines(const lab::Cmd& c) {
    const ufcs::ProbeResult& r = fctrig::ufcs_probe_result();
    Line l(c, K2_P("ufcs.result"));
    l.s(K2_P("state"), fctrig::ufcs_probe_running() ? K2_P("running") : fctrig::ufcs_probe_done() ? "done" : "idle");
    l.s(K2_P("verdict"), ufcs::name(r.verdict));
    l.s(K2_P("class"), ufcs::name(r.hs_class));
    struct UField { const char* k; std::uint32_t v; };
    const UField res_u[] = {
        {"tx", static_cast<std::uint32_t>(r.tx_frames)},
        {"rx", static_cast<std::uint32_t>(r.rx_frames)},
        {K2_P("bytes"), static_cast<std::uint32_t>(r.rx_bytes)},
        {K2_P("framing"), r.err.framing}, {K2_P("noise"), r.err.noise}, {K2_P("overrun"), r.err.overrun},
        {K2_P("parity"), r.err.parity}, {"ms", static_cast<std::uint32_t>(r.total_ms)},
    };
    for (const UField& f : res_u) l.u(f.k, f.v);
    l.t(K2_P("truncated"), r.truncated);
    l.send();
    l.reset(c, K2_P("ufcs.hs"));
    struct IField { const char* k; int v; };
    const IField hs_i[] = {
        {K2_P("rise1_us"), r.hs.rise_us[0]}, {K2_P("fall1_us"), r.hs.fall_us[0]},
        {K2_P("rise2_us"), r.hs.rise_us[1]}, {K2_P("fall2_us"), r.hs.fall_us[1]},
        {K2_P("final_us"), r.hs.final_us}, {K2_P("vbus_start"), r.vbus_start},
        {K2_P("vbus_min"), r.vbus_min}, {K2_P("vbus_max"), r.vbus_max},
    };
    for (const IField& f : hs_i) l.i(f.k, f.v);
    l.send();
    // The timeline: events { u16 ms, u8 kind, u8 n, n bytes }; a long event goes out in 32-byte lines.
    const std::span<const std::uint8_t> b = fctrig::ufcs_probe_blob();
    std::size_t off = ufcs::kProbeHeader;
    while (off + 4 <= b.size()) {
        const unsigned ms = b[off] | (b[off + 1] << 8);
        const bool tx = b[off + 2] == ufcs::kEventTx;
        const std::size_t len = b[off + 3];
        if (off + 4 + len > b.size()) break;
        for (std::size_t k = 0; k < len || (len == 0 && k == 0); k += lab::kMaxBytes) {
            l.reset(c, K2_P("ufcs.ev"));
            l.u("ms", ms);
            l.s("dir", tx ? "tx" : "rx");
            l.hex("hex", b.subspan(off + 4 + k, std::min<std::size_t>(len - k, lab::kMaxBytes)));
            l.send();
            if (len == 0) break;
        }
        off += 4 + len;
    }
}

const char* lab_ufcs_tune(const lab::Cmd& c) {
    using I = lab::Id;
    if (c.id == I::UfcsShow) {
        for (std::size_t i = 0; i < ufcs::kFieldCount; i++) ufcs_tune_line(c, static_cast<ufcs::Field>(i));
        return nullptr;
    }
    if (c.id == I::UfcsResult) {
        ufcs_result_lines(c);
        return nullptr;
    }
    if (const char* why = lab_guard(false)) return why;
    if (fctrig::status().state != fc::State::Idle) return K2_P("busy (trigger running)");
    if (c.id == I::UfcsSet) {
        const auto f = static_cast<ufcs::Field>(c.a[1]);
        const fctrig::TuneSet s = fctrig::ufcs_set(f, c.a[0]);
        if (s == fctrig::TuneSet::Busy) return K2_P("busy (probe running)");
        if (s == fctrig::TuneSet::Range) return K2_P("value out of range for this field");
        ufcs_tune_line(c, f);
    } else if (c.id == I::UfcsReset) {
        if (!fctrig::ufcs_tuner_reset()) return K2_P("busy (probe running)");
        Line l(c, K2_P("ufcs.reset"));
        l.t("ok", true);
        l.send();
    } else {   // UfcsProbe
        const ufcs::ProbeStart s = fctrig::ufcs_probe_start();
        Line l(c, K2_P("ufcs.probe"));
        l.t(K2_P("started"), s == ufcs::ProbeStart::Ok);
        l.s("err", ufcs::name(s));
        l.send();
        return s == ufcs::ProbeStart::Ok ? nullptr : K2_P("probe refused (busy, inline, not 5 V, no monitor or bus resetting)");
    }
    return nullptr;
}

// PD verbs on the existing sink engine: it owns messages, GoodCRC, retries and timeouts. The result is
// the engine's refusal (if any); the outcome arrives asynchronously (`state`, `pd caps`).
const char* lab_pd(const lab::Cmd& c) {
    using I = lab::Id;
    if (const char* why = lab_guard(false)) return why;
    pd::Choice ch;
    if (c.id == I::PdRequest) {
        ch.pos = static_cast<std::uint8_t>(c.a[0]);
        if (c.na > 1) ch.mv = static_cast<std::uint16_t>(c.a[1]);
        if (c.na > 2) ch.ma = static_cast<std::uint16_t>(c.a[2]);
    } else if (c.id == I::PdPps || c.id == I::PdAvs) {
        const pd::PdoType want = c.id == I::PdPps ? pd::PdoType::Pps : pd::PdoType::Avs;
        const pd::SourceCaps& caps = fusb302::caps();
        for (unsigned i = 0; caps.valid && i < caps.num_pdos && !ch.pos; i++)
            if (caps.pdos[i].type == want) ch.pos = static_cast<std::uint8_t>(i + 1);
        if (!ch.pos) return K2_P("the source offers no such PDO");
        ch.mv = static_cast<std::uint16_t>(c.a[0]);
        ch.ma = static_cast<std::uint16_t>(c.a[1]);
    }
    pd::Err e = pd::Err::Ok;
    bool ok = true;
    if (c.id == I::PdGet) {
        if (c.word != "source-cap") return K2_P("pd get: only source-cap");  // k2-plain: compared to the typed word
        ok = fusb302::get_source_caps(c.o.confirm);
    } else if (c.id == I::PdReread) {
        ok = fusb302::reread_start(c.na ? static_cast<std::uint8_t>(c.a[0]) : pd::kRereadDefault);   // PD mode only; the result is a [REREAD] line and a Black Box mark
    } else if (c.id == I::PdVdm) {
        ok = fusb302::identify_start(c.o.confirm);   // runs Discover Identity, SVIDs and Modes in turn
    } else {
        e = fusb302::sink_request(ch, c.o.confirm);   // pd epr: pos 0 = enter EPR and read the list
    }
    Line l(c);
    l.t(K2_P("started"), ok && e == pd::Err::Ok);
    l.s("err", pd::err_name(e));
    l.send();
    return ok ? nullptr : K2_P("refused (no CC, or inline: an inline K2 never transmits)");
}

// LCD SPI clock lab switch: `lcd show` reads the divider and the paint totals, `lcd spi <2|4|8>` sets it (RAM only, /4 at
// every boot; /2 = 60 MHz is near the ST7789 write-clock limit, judged by the user's visual check only) and repaints the
// whole screen. It never touches VBUS or the lines, so it needs no lab_guard: it also works
// during a charger test, where a lighter wire time is what is being measured.
const char* lab_lcd(const lab::Cmd& c) {
    if (c.id == lab::Id::LcdSpi) {
        if (!lcd::set_spi_div(c.a[0])) return K2_P("divider not changed (2, 4 or 8 only, and not while a screenshot or stream is open)");
        g_st.ui->repaint(systick::millis());
    }
    const unsigned div = lcd::spi_div();
    const lcd::DmaInfo d = lcd::dma_info();
    const paint::Reading t = paint::meter.total();
    Line l(c);
    l.u("div", div);
    l.u("mhz", lcd::kApb1Hz / 1'000'000u / div);
    l.u(K2_P("service_us"), lcd::kServiceUs);
    l.s("dma", !d.enabled ? K2_P("disabled") : d.ok ? "ok" : K2_P("stalled"));
    l.u(K2_P("transfers"), d.transfers);
    l.u(K2_P("stalls"), d.stalls);
    l.u(K2_P("paint_px"), t.px);
    l.u(K2_P("paint_ms"), t.paint_ms);
    l.u(K2_P("fs_ms"), t.fs_ms);
    l.u(K2_P("blocked_ms"), gap::blocked.run_peak(systick::millis()));   // the run's longest blocked-paint window
    l.send();
    return nullptr;
}

#if K2_PDSTRESS
// PD Stress over the CDC shell: the same ops as the remote command 0x55 (one glue, Remote::pdstress_*). `stop` is never refused for a busy
// link; `start` refuses by itself when another tool owns the ports (the status line then says why).
const char* lab_pdstress(const lab::Cmd& c) {
    using I = lab::Id;
    if (c.id == I::PdStressStart) {
        remote::PdStressStart s;
        s.mask = static_cast<std::uint16_t>(c.o.mask);
        s.cycles_pct = static_cast<std::uint16_t>(c.o.cycles);
        s.pace = static_cast<std::uint8_t>(c.o.pace);
        s.max_s = static_cast<std::uint16_t>(c.o.max_s);
        s.max_trans = static_cast<std::uint16_t>(c.o.max_trans);
        if (g_st.remote->pdstress_start(s) != remote::Status::Ok) return K2_P("busy (another tool owns the ports)");
    } else if (c.id == I::PdStressStop) {
        g_st.remote->pdstress_stop();
    } else if (c.id == I::PdStressResult) {
        std::uint8_t buf[32];
        const std::uint32_t off = c.na ? c.a[0] : 0;
        const remote::PdStressInfo i = g_st.remote->pdstress_info();
        const std::size_t n = off < i.blob_len ? g_st.remote->pdstress_read(static_cast<std::uint16_t>(off), std::span<std::uint8_t>(buf)) : 0;
        Line l(c, K2_P("pdstress.result"));
        l.u("off", off);
        l.u(K2_P("total"), i.blob_len);
        l.u("n", static_cast<std::uint32_t>(n));
        l.hex("data", std::span<const std::uint8_t>(buf, n));
        l.send();
        return nullptr;
    }
    static constexpr auto kStates = strpack::texts<"idle", "resuming", "running", "finished">;
    const remote::PdStressInfo i = g_st.remote->pdstress_info();
    Line l(c);
    l.s(K2_P("state"), i.state < 4 ? kStates[i.state] : "?");
    l.u("stop", i.stop);
    l.u(K2_P("start"), i.start);
    l.u("seq", i.seq_idx);
    l.u("of", i.seq_total);
    l.u("id", i.seq_cur);
    l.u(K2_P("reboots"), i.reboots);
    l.u(K2_P("transitions"), i.transitions);
    l.u(K2_P("elapsed_ms"), i.elapsed_ms);
    l.u(K2_P("score_cp"), i.score_cp);
    l.u("blob", i.blob_len);
    l.send();
    return nullptr;
}
#endif

// The QC3.5 tier query on the session `qc3 set 6000` left; the answer is a log line, ~3 s later.
const char* lab_qc35(const lab::Cmd& c) {
    if (const char* why = lab_guard(false)) return why;
    if (!g_st.fc_started) return K2_P("run `qc3 set 6000 confirm` first");
    if (const fctrig::Fail f = fctrig::probe_qc35(); f != fctrig::Fail::None)
        return f == fctrig::Fail::Inline ? K2_P("a sink is attached") : K2_P("needs a settled qc3 session at 5.5-6.4 V");
    Line(c).send();
    return nullptr;
}

const char* lab_run(const lab::Cmd& c) {
    using I = lab::Id;
    if (const char* why = check_opts(c)) return why;
    switch (c.id) {
#if K2_PDSTRESS
    case I::PdStressStart: case I::PdStressStatus: case I::PdStressResult: case I::PdStressStop: return lab_pdstress(c);
#else
    case I::PdStressStart: case I::PdStressStatus: case I::PdStressResult: case I::PdStressStop:
        return K2_P("PD Stress is not built in (make K2_PDSTRESS=1)");
#endif
    case I::LcdShow: case I::LcdSpi: return lab_lcd(c);
    case I::AccpPing: case I::AccpRead: case I::AccpWrite: case I::AccpDump: case I::AccpRaw: return lab_accp(c);
    case I::Qc3Up: case I::Qc3Down: case I::Qc3pUp: case I::Qc3pDown: return lab_qc_pulse(c);
    case I::Qc3pTier: return lab_qc35(c);
    case I::Qc2: case I::Qc3Set: case I::Qc3pSet: case I::Afc: case I::Fcp: case I::Scp: case I::VoocWake:
    case I::UfcsRequest: case I::VivoRequest: return lab_engine(c);
    case I::VoocListen: case I::VoocAnswer: return lab_vooc_frames(c);
    case I::Dpdm: return lab_dpdm(c);
    case I::Vbus: return lab_vbus(c);
    case I::PdCaps: return lab_pd_caps(c);
    case I::UfcsPing: case I::UfcsCaps: case I::UfcsRaw: return lab_ufcs(c);
    case I::UfcsSet: case I::UfcsShow: case I::UfcsReset: case I::UfcsProbe: case I::UfcsResult: return lab_ufcs_tune(c);
    case I::PdRequest: case I::PdPps: case I::PdAvs: case I::PdEpr: case I::PdGet: case I::PdReread: case I::PdVdm: return lab_pd(c);
    case I::PdHardReset:
        return g_st.remote->pd_hard_reset().status == remote::Status::Ok ? nullptr : K2_P("refused (sink attached or busy)");
    default: return K2_P("not implemented in this firmware (see docs/dev/PROTOCOL_LAB.md)");
    }
}
#endif  // K2_LAB

#if K2_TWIN
// ---- device twins (k2/twin): the same library, prediction and live proof as the remote's Twin command, as text lines ----
static_assert(shell::kTwinMax == twin::kCapacity && shell::kTwinNameMax == twin::kNameMax);

bool g_twin_started = false;   // this shell started a live proof: closing the port ends it (5 V back), like an FC trigger

// The numbers in the library, ascending.
unsigned twin_numbers(std::array<std::uint8_t, twin::kCapacity>& seqs) { return storage::twin_list(seqs); }

// An identity that is none prints as k2_remote prints it, never as zeros.
[[gnu::noinline]] void twin_vid_pid(std::uint16_t vid, std::uint16_t pid) {
    if (pd::real_vid(vid)) tput(K2_P("vid=%04X pid=%04X"), unsigned(vid), unsigned(pid));
    else tput(K2_P("vid=none pid=none"));
}

// `#2 Pixel 9  27W PPS  full  pos 6 9000mV 3000mA`, or the plain identity when `predict_it` is off.
[[gnu::noinline]] void twin_print(std::uint8_t seq, const twin::Twin& t, bool predict_it) {
    if (!predict_it) {
        tput(K2_P("#%u %s  "), unsigned(seq), t.name.data());
        twin_vid_pid(t.vid, t.pid);
        tput(K2_P(" pdos=%u\r\n"), unsigned(t.num_pdos));
        return;
    }
    twin::Outcome o;
    if (!twin_hw::predict(t, o)) {
        tput(K2_P("#%u %s  no charger list\r\n"), unsigned(seq), t.name.data());
        return;
    }
    twin_hw::log_predict(seq, o);
    char s[24];
    twin::present::summary(o, s);
    if (o.kind == twin::Kind::None) {
        tput(K2_P("#%u %s  %s\r\n"), unsigned(seq), t.name.data(), s);
        return;
    }
    tput(K2_P("#%u %s  %s  %s  pos %u %umV %umA%s\r\n"), unsigned(seq), t.name.data(), s, twin::present::note(o.limiter), unsigned(o.pos),
         unsigned(o.mv), unsigned(o.ma), o.mismatch ? K2_P(" mismatch") : "");
}

[[gnu::noinline]] const char* twin_status() {
    const twin::live::Runner& r = twin_hw::live();
    tput(K2_P("twin %s %u/%u current=%u reason=%s%s%s\r\n"), twin_hw::live_running() ? K2_P("running") : "idle", unsigned(r.done_count()),
         unsigned(r.count()), unsigned(r.current()), twin::live::name(r.reason()), r.restoring() ? K2_P(" restoring") : "",
         r.waking() ? K2_P(" waking") : "");
    for (std::uint8_t seq = 1; seq <= twin::kCapacity; seq++) {
        const twin::live::Slot& s = r.slot(seq);
        twin::Twin t;
        if (s.verdict == twin::live::Verdict::None || !storage::twin_get(seq, t)) continue;
        twin::Outcome o;
        if (!twin_hw::predict(t, o)) o = twin::Outcome{};
        twin::live::to_asked(s, o);
        char p[24];
        twin::present::proof(s.verdict, s.measured_mv, o, p);
        tput(K2_P("#%u %s  %s%s%s\r\n"), unsigned(seq), t.name.data(), p, s.skip != twin::live::Skip::None ? "  " : "",
             twin::live::name(s.skip));
    }
    // The inline interrogation, once one ran: its phase, what it asked and what came back (bit n = pd::IqStep n), and the learn.
    const pd::IqStatus& q = twin_hw::inline_status();
    if (q.phase != pd::IqPhase::Idle) {
        const twin_hw::InlineLearn& l = twin_hw::inline_learn();
        tput(K2_P("inline %s why=%s %s vid=%04X pdos=%u asked=%02x ok=%02x ref=%02x sil=%02x late=%02x sent=%u rst=%u/%u\r\n"),
             pd::iq_phase_name(q.phase), pd::iq_why_name(q.why), pd::iq_match_name(q.match), unsigned(q.id.valid ? q.id.vid : 0),
             unsigned(q.num_sink_pdos), unsigned(q.asked_mask), unsigned(q.ok_mask), unsigned(q.refused_mask),
             unsigned(q.silent_mask), unsigned(q.late_mask), unsigned(q.sent), unsigned(q.resets_sent), unsigned(q.resets_seen));
        for (unsigned i = 0; i < q.num_epr_pdos; i++) tput(K2_P("inline epr pdo%u %08X\r\n"), i + 1, unsigned(q.epr_pdos[i]));
        if (q.spoof)
            tput(K2_P("inline spoof q=%u r=%u%s\r\n"), unsigned(q.sopp_queries), unsigned(q.sopp_replies),
                 q.sopp_real ? K2_P(" real-emk") : "");
        if (q.first.ready || q.second.ready)
            tput(K2_P("inline contract %u:%08X -> %u:%08X %s\r\n"), unsigned(q.first.pos), unsigned(q.first.rdo),
                 unsigned(q.second.pos), unsigned(q.second.rdo), pd::same_contract(q.first, q.second) ? "same" : K2_P("changed"));
        if (l.done)
            tput(K2_P("inline learn %s #%u%s%s\r\n"), twin_hw::name(l.result.how), unsigned(l.result.store.seq),
                 l.result.store.existed ? K2_P(" updated") : "", l.save ? "" : K2_P(" (dry)"));
    }
    return nullptr;
}

[[gnu::noinline]] const char* twin_list_predict(const shell::TwinCmd& c) {
    std::array<std::uint8_t, twin::kCapacity> seqs{};
    const bool pr = c.op == shell::TwinOp::Predict;
    const unsigned n = twin_numbers(seqs);
    if (n == 0) { put(K2_P("no twins saved\r\n")); return nullptr; }
    bool shown = false;
    twin::Twin t;
    for (unsigned i = 0; i < n; i++) {
        if (pr && !c.all && seqs[i] != c.seq) continue;
        if (storage::twin_get(seqs[i], t)) { twin_print(seqs[i], t, pr); shown = true; }
    }
    return shown ? nullptr : twin::err_name(twin::Err::NotFound);
}

[[gnu::noinline]] const char* twin_learn_cmd(const shell::TwinCmd& c) {
    if (!c.dry && g_st.ui->ports_busy()) return "busy";
    const twin_hw::Learned l = c.op == shell::TwinOp::Learn ? twin_hw::learn_from_identify(c.name, !c.dry)
                                                            : twin_hw::learn_from_sniff(c.name, !c.dry);
    if (l.how == twin_hw::Learn::Store) return twin::err_name(l.store.err);
    if (l.how != twin_hw::Learn::Ok) return twin_hw::name(l.how);
    tput(K2_P("twin %s #%u %s "), c.dry ? K2_P("learned (dry, not saved)") : K2_P("saved"), unsigned(l.store.seq), l.twin.name.data());
    twin_vid_pid(l.twin.vid, l.twin.pid);
    tput(K2_P(" pdos=%u%s%s\r\n"), unsigned(l.twin.num_pdos), l.store.existed ? K2_P(" updated") : "", l.store.unchanged ? K2_P(" unchanged") : "");
    return nullptr;
}

[[gnu::noinline]] const char* twin_command(const shell::TwinCmd& c) {
    using shell::TwinOp;
    switch (c.op) {
    case TwinOp::List:
    case TwinOp::Predict: return twin_list_predict(c);
    case TwinOp::Status: return twin_status();
    case TwinOp::Cancel: {
        const bool was = twin_hw::live_running() || twin_hw::inline_running();
        g_st.ui->cancel_twin();
        tput(K2_P("twin cancelled was_running=%u\r\n"), was ? 1u : 0u);
        return nullptr;
    }
    case TwinOp::Run: {
        std::array<std::uint8_t, twin::kCapacity> seqs{};
        unsigned n = 0;
        if (c.all) n = twin_numbers(seqs);
        else {
            twin::Twin t;
            if (!storage::twin_get(c.seq, t)) return twin::err_name(twin::Err::NotFound);
            seqs[n++] = c.seq;
        }
        const twin::live::Refusal r =
            twin_hw::live_start(std::span<const std::uint8_t>(seqs.data(), n), c.confirm, g_st.ui->twin_ctx(systick::millis()));
        if (r != twin::live::Refusal::None) return twin::live::name(r);
        g_twin_started = true;
        tput(K2_P("twin run started n=%u (twin status for the verdicts)\r\n"), n);
        return nullptr;
    }
    case TwinOp::Learn:
    case TwinOp::LearnSniff: return twin_learn_cmd(c);
    case TwinOp::LearnInline: {
        const twin_hw::LiveCtx ctx = g_st.ui->twin_ctx(systick::millis());
        const pd::IqRefusal r = c.spoof ? twin_hw::inline_start_cable(c.name, !c.dry, c.confirm, ctx, c.spoof_kind == 1, c.spoof_id)
                                        : twin_hw::inline_start(c.name, !c.dry, c.confirm, ctx);
        if (r != pd::IqRefusal::None) return pd::iq_refusal_name(r);
        tput(K2_P("twin inline started%s%s (twin status follows it, twin cancel stops it)\r\n"), c.dry ? " dry" : "",
             c.spoof ? K2_P(" with a cable spoof") : "");
        return nullptr;
    }
    case TwinOp::Rename:
    case TwinOp::Delete: {
        if (g_st.ui->ports_busy()) return "busy";
        const twin::Err e = c.op == TwinOp::Rename ? storage::twin_rename(c.seq, c.name) : storage::twin_remove(c.seq);
        return e == twin::Err::Ok ? nullptr : twin::err_name(e);
    }
    }
    return "?";
}
#else
const char* twin_command(const shell::TwinCmd&) { return K2_P("unsupported"); }
#endif

// `diag`: the report the K2 shows (k2/pd/diag_live.hpp), one terminal line per report line; titles carry their
// severity, notes are indented under them.
const char* diag_print() {
    namespace dg = pd::diag;
    if (dg::live::state() == dg::live::State::None) { put(K2_P("no PD session yet\r\n")); return nullptr; }
    const dg::Report& r = dg::live::report();
    tput(K2_P("session %s, %u.%u s, %u finished\r\n"), dg::live::state() == dg::live::State::Open ? "open" : "last",
         unsigned(r.dur_ms / 1000), unsigned(r.dur_ms % 1000 / 100), unsigned(dg::live::sessions()));
    const unsigned n = dg::line_count(r);
    for (unsigned i = 0; i < n; i++) {
        dg::Line l;
        if (!dg::line(r, i, l)) continue;
        const char* tag = l.kind != dg::LineKind::Title ? "" : l.sev == dg::Sev::Fail ? K2_P("FAIL ") : l.sev == dg::Sev::Warn ? K2_P("WARN ") : K2_P("     ");
        tput(K2_P("%s%s%s\r\n"), l.kind == dg::LineKind::Note ? K2_P("      ") : "  ", tag, l.text.data());
    }
    return nullptr;
}

struct Hw final : shell::Backend {
    void write(std::string_view s) override { put(s); }
    const char* twin(const shell::TwinCmd& c) override { return twin_command(c); }
    const char* diag() override { return diag_print(); }
    const char* memory() override {
        const memstat::Snapshot s = memstat::snapshot();   // the cached figures: nothing is scanned here
        for (int i = 0; i < memstat::kRows; i++) {
            const auto row = static_cast<memstat::Row>(i);
            char v[memstat::kValueMax + 1];
            const std::size_t n = memstat::row_text(row, s, std::span<char>(v, memstat::kValueMax));
            put(memstat::row_label(row)); put(" "); put(std::string_view(v, n)); put("\r\n");
        }
        return nullptr;
    }
#if K2_SELFTEST
    const char* selftest() override {
        // One line per check: each check runs with IRQs masked (the longest about 3.5 ms; fusb_read and lcd_paint run with IRQs on), PD gets its service in between
        // instead of once after the whole run (the checks plus the output; lcd_paint alone holds about 31 ms of SPI wire).
        return selftest::run_math([](std::string_view s, void*) { put(s); mainloop::idle_hook(); }, nullptr) ? nullptr
                                                                                                           : K2_P("math selftest failed");
    }
#endif
    // The guarded SuperVOOC trigger (HID remote only) drives D-: the parser keeps every D+/D- and sniffer command out.
    const char* lines_locked() override { return fctrig::svooc_running() ? K2_P("busy (SuperVOOC trigger running)") : nullptr; }

    void state() override {
        Line l;
        const auto add = [&l](const char* f, auto... a) { l.add(f, a...); };
        if (const auto pm = power::read()) add(K2_P("V=%dmV I=%dmA"), int(pm->vbus_mv), int(pm->current_ma));
        else add(K2_P("V=n/a I=n/a"));
        if (const auto r = adc::read()) {
            add(K2_P(" dp=%d dm=%d cc1=%d cc2=%d"), int(r->dp_mv), int(r->dm_mv), int(r->cc1_mv), int(r->cc2_mv));
        } else {
            add(K2_P(" dp=n/a dm=n/a cc1=n/a cc2=n/a"));
        }
        add(K2_P(" fc=%s"), fastcharge::name(fastcharge::label()));   // SVOOC while a proven session is live, like Home
        const fctrig::Status t = fctrig::status();
        add(K2_P(" trig=%s"), fc::name(t.state));
        const pd::SourceCaps& c = fusb302::caps();
        const pd::Contract& k = fusb302::contract();
        add(K2_P(" pd=%dpdo"), c.valid ? int(c.num_pdos) : 0);
        if (k.valid) add(K2_P(" %dmV/%dmA"), int(k.mv), int(k.op_ma));
        add("\r\n");
        put({l.b, l.n});
    }

    void log_stream(bool on) override { g_st.log_on = on; }

#if K2_LAB
    const char* drive(bool dp, dpdm::Drive d) override {
        if (d != dpdm::Drive::HiZ) {
            if (fctrig::status().state != fc::State::Idle || g_st.ui->ports_busy()) return "busy";
            if (g_st.ui->link().inline_mode()) return K2_P("a sink is attached");
            if (power::max_vbus_mv() == 0) return K2_P("no power monitor");
            if (loopguard::locked()) return loopguard::kLockText;
        }
        if (dp) {
            dpdm::set_dp(d);
            g_st.raw_dp = d != dpdm::Drive::HiZ;
        } else {
            dpdm::set_dm(d);
            g_st.raw_dm = d != dpdm::Drive::HiZ;
        }
        return nullptr;
    }

    const char* cc_open(std::uint32_t ms) override {
        return fusb302::cc_open(ms) ? nullptr : K2_P("a sink is attached");
    }

    const char* pd_silent(std::uint32_t seconds) override {
        if (g_st.ui->ports_busy()) return "busy";
        fusb302::legacy_only(true);   // blocks 300 ms
        g_st.silent_until = systick::millis() + seconds * 1000u;
        if (!g_st.silent_until) g_st.silent_until = 1;
        return nullptr;
    }

    const char* pd_reset() override {
        return g_st.remote->pd_hard_reset().status == remote::Status::Ok ? nullptr : K2_P("refused (sink attached or busy)");
    }

    const char* pd_rescan() override {
        fusb302::rescan();
        return nullptr;
    }
#else
    const char* drive(bool, dpdm::Drive) override { return K2_P("needs a K2_LAB=1 build"); }
    const char* cc_open(std::uint32_t) override { return K2_P("needs a K2_LAB=1 build"); }
    const char* pd_silent(std::uint32_t) override { return K2_P("needs a K2_LAB=1 build"); }
    const char* pd_rescan() override { return K2_P("needs a K2_LAB=1 build"); }
    const char* pd_reset() override {
        return g_st.remote->pd_hard_reset().status == remote::Status::Ok ? nullptr : K2_P("refused (sink attached or busy)");
    }
#endif

    const char* fc_trigger(fc::Proto p, int mv, bool confirm) override {
        if (shell::mv_over_limit(mv, power::max_request_mv())) return K2_P("mV over this K2's limit");
        const remote::Status s = g_st.remote->fc_cmd(remote::kFcTrigger, static_cast<std::uint8_t>(p),
                                                  static_cast<std::uint16_t>(mv), confirm ? remote::kFcConfirm : 0);
        if (s == remote::Status::Ok) g_st.fc_started = true;
        return fc_reason(s);
    }

#if K2_LAB
    const char* lab(const lab::Cmd& c) override { return lab_run(c); }
#endif

    const char* fc_reset() override {
        if (remote::fc_refused(remote::kFcReset, g_st.ui->charger_test_busy(), g_st.ui->ports_busy()))
            return K2_P("busy (protocol scan running: stop it first)");
        fc_stop();
        return nullptr;
    }

    // The same one-call path as the HID `stop` command (Remote::stop); on top of it the raw D+/D- levels this shell drove go
    // back to Hi-Z, since they are shell state the remote does not know about.
    const char* stop() override {
        const remote::StopInfo s = g_st.remote->stop();
        g_st.fc_started = false;
        const bool raw = g_st.raw_dp || g_st.raw_dm;
        if (raw) raw_to_hiz();
        tput(K2_P("stop active=%u vbus=%d fc_release_busy=%u raw=%u\r\n"), static_cast<unsigned>(s.active),
             static_cast<int>(s.vbus_mv), s.fc_release_busy ? 1u : 0u, raw ? 1u : 0u);
        return nullptr;
    }

    const char* stream(unsigned mask, unsigned hz, bool history) override { return stream_set(mask, hz, history); }

    // `trace stream` / `trace stop` stay as the black-box-only alias of `stream on trace` / `stream off`.
    const char* trace(int mode) override {
        if (mode == 0) return stream(0, 0, false);
        return stream(dbg::kTrace, 0, mode == 2);
    }

#if K2_LAB
    // Same arming rules as `lab sniff arm`: nothing may own the ports, and no raw level is driven.
    const char* sniff(int mode, std::uint32_t rate) override {
        if (mode == 0) {
            if (!dpsniff::streaming()) return K2_P("no stream running");
            sniff_stop();
            return nullptr;
        }
        if (dpsniff::armed()) return K2_P("a capture is already armed");
        if (mode == 1 && (g_st.ui->ports_busy() || fctrig::status().state != fc::State::Idle || fctrig::scan_running() ||
                          g_st.raw_dp || g_st.raw_dm || g_st.fc_started)) return "busy";
        const dpsniff::ArmResult r = mode == 1 ? dpsniff::arm_stream() : dpsniff::arm_synth(rate);
        return r == dpsniff::ArmResult::Ok ? nullptr : r == dpsniff::ArmResult::NoRam ? K2_P("no RAM (net mode or capture)") : "busy";
    }
#else
    const char* sniff(int, std::uint32_t) override { return K2_P("needs a K2_LAB=1 build"); }
#endif

    // Inline VOOC monitor: the same RAM switch and summary as remote FC op 4. Raw reply words in hex, no units.
    const char* vooc_monitor(int mode) override {
        if (mode == 0 || mode == 1) dpsniff::monitor_enable(mode == 1);
        const dpsniff::MonitorInfo m = dpsniff::monitor_info();
        const vooc::Summary& s = m.s;
        tput(K2_P("vooc %s %s sessions=%u active=%u wakes=%u partials=%u edges=%u frames=%u\r\n"),
             m.enabled ? "on" : "off", m.running ? K2_P("running") : "idle", unsigned(s.sessions),
             unsigned(s.active), unsigned(s.wakes), unsigned(s.partials), unsigned(s.edges),
             unsigned(s.frames));
        tput(K2_P("vooc hs=%u/%u ident=0x%02X/0x%03X pairs=%u r82=0x%03X min=0x%03X max=0x%03X n=%u p82_us=%u/%u n=%u\r\n"),
             unsigned(s.handshake), unsigned(s.hs_pairs), unsigned(s.ident), unsigned(s.ident_reply),
             unsigned(s.pairs), unsigned(s.r82_last), unsigned(s.r82_min), unsigned(s.r82_max),
             unsigned(s.r82_n), unsigned(s.p82_last_us), unsigned(s.p82_mean_us()), unsigned(s.p82_n));
        // The edge-storm guard: paused = data traffic on D+/D-, the lines stay floating until the probe.
        tput(K2_P("vooc guard %s storms=%u last=%u/%ums retry_ms=%u\r\n"),
             m.guard.paused ? K2_P("paused") : "ok", unsigned(m.guard.storms), unsigned(m.guard.edges),
             unsigned(m.guard.ms), unsigned(m.guard.retry_ms));
        for (std::size_t i = 0; i < s.ncmds && i < s.cmds.size(); i++) {
            tput(K2_P("vooc cmd 0x%02X n=%u last=0x%03X\r\n"), unsigned(s.cmds[i].cmd),
                 unsigned(s.cmds[i].count), unsigned(s.cmds[i].last));
        }
        if (s.other) tput(K2_P("vooc other=%u (table full)\r\n"), unsigned(s.other));
        if (s.stalled()) tput(K2_P("vooc stalled on 0x%02X, %u silent replies\r\n"), unsigned(s.stall_cmd), unsigned(s.stall_n));
        return nullptr;
    }
};

Hw g_hw;
shell::Shell g_shell{g_hw};
#endif  // K2_SHELL_CMDS

// The session ended: back to 5 V and passive idle.
void session_end_impl() {
    g_st.session = false;
    g_st.log_on = false;
    dbg_hw::stop();
#if K2_SHELL_CMDS
    if (dpsniff::streaming()) dpsniff::cancel();
#if K2_TWIN
    if (g_twin_started) {
        g_twin_started = false;
        g_st.ui->cancel_twin();
    }
#endif
    if (g_st.fc_started) fc_stop();
    silent_end();
    raw_to_hiz();
#endif
}

}  // namespace

namespace detail {
void put(std::string_view s) { put_impl(s); }
#if K2_SHELL_CMDS
shell::Shell* const g_shell_ptr = &g_shell;
void raw_to_hiz() { raw_to_hiz_impl(); }
void silent_end() { silent_end_impl(); }
#endif
void session_end() { session_end_impl(); }

#if K2_SELFTEST && !K2_SHELL_CMDS
// The perf gate's image (K2_SELFTEST=1, no K2_LAB): one typed word, `selftest`, as the shell's (shell.cpp) prints it. The
// parser and its words stay out, so the image is the shipping code plus the selftest (tools/perf_gate.py sends only this).
namespace {
struct SelftestLine {
    char b[16];
    std::uint8_t n;
    bool over;   // the line outgrew b: refused at its end
};
constinit SelftestLine g_stl{};
}  // namespace

void selftest_feed(const char* p, std::uint32_t n) {
    idle_hw::request(true, systick::millis());   // typed input is a command: wake the screen
    for (std::uint32_t i = 0; i < n; i++) {
        const char c = p[i];
        if (c != '\r' && c != '\n') {
            if (g_stl.n < sizeof g_stl.b) g_stl.b[g_stl.n++] = c;
            else g_stl.over = true;
            continue;
        }
        const std::string_view line(g_stl.b, g_stl.n);
        const bool any = g_stl.n || g_stl.over;
        const bool run = !g_stl.over && line == "selftest";   // k2-plain: typed command word
        g_stl.n = 0;
        g_stl.over = false;
        if (run) {
            if (!selftest::run_math([](std::string_view s, void*) { put(s); mainloop::idle_hook(); }, nullptr))
                put(K2_P("err: math selftest failed\r\n"));
        } else if (any) {
            put(K2_P("err: this image answers `selftest` only (the shell needs K2_LAB=1)\r\n"));
        }
    }
}
#endif
}  // namespace detail

}  // namespace k2::shell_hw

// Cmd::CdcStream: the stream and the log tap need the CDC session (the host holds the port open); a stop prints the same
// stats lines as the shell's `stream off`, which tools/k2_stream.py and tools/pd_trace.py read from the port.
size_t k2::Remote::cdc_stream(std::span<const uint8_t> p, std::span<uint8_t> out) {
    using namespace k2::shell_hw;
    std::uint8_t err = remote::kCdcErrNone;
    const bool up = g_st.session;
    if (p[0] == remote::kCdcStart || p[0] == remote::kCdcStop) {
        if (p[0] == remote::kCdcStart && !up) err = remote::kCdcErrNoPort;
        else if (stream_set(p[0] == remote::kCdcStop ? 0u : p[1], p[0] == remote::kCdcStop ? 0u : static_cast<unsigned>(p[2] | p[3] << 8), p[0] == remote::kCdcStart && p[4]))
            err = p[0] == remote::kCdcStop ? remote::kCdcErrNotRunning : remote::kCdcErrRunning;
    } else if (p[0] == remote::kCdcLog) {
        if (p[1] && !up) err = remote::kCdcErrNoPort;
        else g_st.log_on = p[1] != 0;
    }
    out[0] = err;
    out[1] = dbg_hw::running() ? dbg_hw::stream_mask() : 0;
    out[2] = g_st.log_on;
    out[3] = up;
    return remote::kCdcRspBytes;
}

namespace k2::shell_hw {

void init(Remote& remote, Ui& ui) {
    if (!usbcfg::current.shell) return;
    g_st.remote = &remote;
    g_st.ui = &ui;
    dbg_hw::init(remote, ui);
    usb::set_log_tap(tap);
}

}  // namespace k2::shell_hw
