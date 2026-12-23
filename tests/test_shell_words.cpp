// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Golden outputs of the CDC shell words, for the host translators (tools/k2sh_words.py, tools/web/k2term.js): the real line
// parser (k2/core/shell.hpp) over a line corpus, and the base firmware printers of src/core/shell_hw.cpp (format strings copied
// verbatim) over value sets whose remote replies come from the real encoders (k2/core/remote_proto.hpp, k2/twin/wire.hpp,
// k2/pd/diag_wire.hpp). Writes tests/fixtures/shell_words.json with --write; without it, checks the committed file is current.
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "k2/core/fmt.hpp"
#include "k2/core/lab.hpp"
#include "k2/core/memstat.hpp"
#include "k2/core/remote_proto.hpp"
#include "k2/core/shell.hpp"
#include "k2/core/strpack.hpp"
#include "k2/fastcharge/fastcharge_classify.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/pd/diag.hpp"
#include "k2/pd/diag_wire.hpp"
#include "k2/pd/pd_interrogate.hpp"
#include "k2/twin/live.hpp"
#include "k2/twin/present.hpp"
#include "k2/twin/twin_hw.hpp"
#include "k2/twin/wire.hpp"
#include "test_util.h"

using namespace k2;

namespace {

// ---- text out, as shell_hw.cpp writes it -----------------------------------------------------------------------------------
std::string g_out;
void put(std::string_view s) {
    shell::write_text(s, [](void*, std::string_view v) { g_out.append(v.data(), v.size()); }, nullptr);
}
void tput(const char* f, ...) {
    char b[192];
    va_list ap;
    va_start(ap, f);
    const std::size_t n = fmt::vformat(std::span<char>(b, sizeof b), f, ap);
    va_end(ap);
    put({b, n});
}
std::string text(const char* s) {   // a packed (K2_P) or plain string, unpacked
    std::string o;
    shell::write_text(s, [](void* c, std::string_view v) { static_cast<std::string*>(c)->append(v.data(), v.size()); }, &o);
    return o;
}
void done(const char* why) {   // shell.cpp done(): ok, or err: <why>
    if (why) { put("err: "); put(why); put("\r\n"); }
    else put("ok\r\n");
}

// ---- JSON ----------------------------------------------------------------------------------------------------------------------
std::string js(std::string_view s) {
    std::string o = "\"";
    for (const char c : s) {
        if (c == '"' || c == '\\') { o += '\\'; o += c; }
        else if (c == '\r') o += "\\r";
        else if (c == '\n') o += "\\n";
        else if (c == '\t') o += "\\t";
        else if (static_cast<unsigned char>(c) < 0x20) { char b[8]; std::snprintf(b, sizeof b, "\\u%04x", c); o += b; }
        else o += c;
    }
    return o + "\"";
}
std::string hex(const std::uint8_t* p, std::size_t n) {
    std::string o;
    char b[4];
    for (std::size_t i = 0; i < n; i++) { std::snprintf(b, sizeof b, "%02x", p[i]); o += b; }
    return o;
}

// ---- part 1: the parser ----------------------------------------------------------------------------------------------------------
// What the line asks the backend for, in tests/test_shell.cpp's notation; lab families, the raw-line words, sniff and selftest
// are "LAB": they stay in the CDC shell (K2_LAB builds), the host sends them there unparsed.
struct Rec : shell::Backend {
    std::string out, calls;
    void write(std::string_view s) override { out += s; }
    void state() override { calls += "state;"; }
    void log_stream(bool on) override { calls += on ? "log1;" : "log0;"; }
    const char* drive(bool, dpdm::Drive) override { calls += "LAB;"; return nullptr; }
    const char* cc_open(std::uint32_t) override { calls += "LAB;"; return nullptr; }
    const char* pd_silent(std::uint32_t) override { calls += "LAB;"; return nullptr; }
    const char* pd_reset() override { calls += "pdreset;"; return nullptr; }
    const char* pd_rescan() override { calls += "LAB;"; return nullptr; }
    const char* fc_trigger(fc::Proto p, int mv, bool confirm) override {
        calls += "fc" + std::to_string(int(p)) + "," + std::to_string(mv) + (confirm ? "c" : "") + ";";
        return nullptr;
    }
    const char* fc_reset() override { calls += "fcreset;"; return nullptr; }
    const char* stop() override { calls += "stop;"; return nullptr; }
    const char* lab(const lab::Cmd&) override { calls += "LAB;"; return nullptr; }
    const char* sniff(int, std::uint32_t) override { calls += "LAB;"; return nullptr; }
    const char* trace(int mode) override { calls += "trace" + std::to_string(mode) + ";"; return nullptr; }
    const char* vooc_monitor(int mode) override { calls += "vooc" + std::to_string(mode) + ";"; return nullptr; }
    const char* stream(unsigned mask, unsigned hz, bool history) override {
        calls += "stream" + std::to_string(mask) + "," + std::to_string(hz) + (history ? ",old" : "") + ";";
        return nullptr;
    }
    const char* twin(const shell::TwinCmd& c) override {
        calls += "twin" + std::to_string(int(c.op)) + "," + std::to_string(c.seq) + (c.all ? ",all" : "") + (c.confirm ? ",c" : "") +
                 (c.dry ? ",dry" : "") + (c.spoof ? ",spoof" + std::to_string(int(c.spoof_kind)) + ":" + std::to_string(c.spoof_id) : "") +
                 ",'" + std::string(c.name) + "';";
        return nullptr;
    }
    const char* diag() override { calls += "diag;"; return nullptr; }
    const char* memory() override { calls += "mem;"; return nullptr; }
    const char* selftest() override { calls += "LAB;"; return nullptr; }
};

// The host's routing rule (tools/k2sh_words.py lab_routed): the line goes to the CDC shell of a K2_LAB build whole, unparsed.
bool lab_routed(std::string_view line) {
    std::vector<std::string> t;
    std::string cur;
    for (const char ch : line) {
        if (static_cast<unsigned char>(ch) < 0x20) continue;   // Shell::feed drops control bytes
        if (ch == ' ') { if (!cur.empty()) t.push_back(cur); cur.clear(); }
        else cur += ch;
    }
    if (!cur.empty()) t.push_back(cur);
    if (t.empty() || t.size() > 12) return false;
    const auto low = [](std::string s) { for (char& ch : s) if (ch >= 'A' && ch <= 'Z') ch = char(ch + 32); return s; };
    const std::string c = low(t[0]), a = t.size() > 1 ? low(t[1]) : "";
    if (c == "dp" || c == "dm" || c == "sniff" || c == "selftest") return true;
    if (lab::is_family(t[0]) && !(t[0] == "pd" && a == "reset")) return true;
    return t.size() > 1 && ((c == "cc" && a == "open") || (c == "pd" && (a == "silent" || a == "rescan")));
}

// The test_shell.cpp corpus (every run(f, "...") line) and the edges the translators must also get right.
const char* const kLines[] = {
    "help",
    "state",
    "  state  ",
    "log on",
    "log off",
    "log maybe",
    "dp hiz",
    "dm 0",
    "dp 0.6",
    "dp 0.6 confirm",
    "dm 3.3 confirm",
    "dm 3.3",
    "dm 2.0 confirm",
    "dp 0 confirm",
    "dp 0.6 confirm extra",
    "cc open 300",
    "cc open 0",
    "cc open 1001",
    "cc open abc",
    "cc open",
    "pd silent 30",
    "pd silent 0",
    "pd silent 601",
    "pd reset",
    "pd rescan",
    "fc trigger qc2 5000",
    "fc trigger qc3 9000",
    "fc trigger qc3 9000 confirm",
    "fc trigger QC3+ 12000 confirm",
    "fc trigger vivo 9000 confirm",
    "fc trigger svooc65 5000",
    "fc trigger qc3 36000 confirm",
    "fc trigger qc3 36001 confirm",   // a 48 V unit's range
    "fc trigger qc3 48000 confirm",
    "fc trigger qc3 48001 confirm",
    "fc trigger qc3 0 confirm",
    "fc trigger nope 5000",
    "fc trigger qc3",
    "sniff stream",
    "sniff stop",
    "sniff synth 3000",
    "sniff synth 0",
    "sniff",
    "fc reset",
    "fc reset --json",
    "fc reset now",
    "stop",
    "STOP",
    "stop now",
    "fc vooc",
    "FC VOOC on",
    "fc vooc off",
    "fc vooc maybe",
    "fc vooc on now",
    "trace stream",
    "TRACE Stream all",
    "trace stop",
    "trace stream everything",
    "trace",
    "trace stop now",
    "stream on",
    "stream on all",
    "STREAM ON Log Trace",
    "stream on power",
    "stream on power=50 run",
    "stream on run old",
    "stream on all old",
    "stream on old",
    "stream on power=100",
    "stream off",
    "stream on power=0",
    "stream on power=101",
    "stream on power=x",
    "stream on bogus",
    "stream on log log",
    "stream off now",
    "stream",
    "accp read 0x80",
    "accp write 0xB0 0x13 confirm",
    "accp write 0xB0 0x13",
    "qc3 up 3 --pulse-us 2250 --confirm",
    "qc3 up 3",
    "vbus --json",
    "accp read zz",
    "cc rp 50",
    "ufcs set baud 57600",
    "ufcs probe",
    "ufcs show",
    "ufcs set baud 5",
    "ufcs set nope 1",
    "twin list",
    "twin status",
    "twin cancel",
    "twin predict 3",
    "twin predict",
    "twin predict all",
    "twin predict 0",
    "twin predict 13",
    "twin run 2",
    "twin run 2 confirm",
    "twin run all confirm",
    "twin run confirm",
    "twin run 2 3 confirm",
    "twin learn identify Pixel 9",
    "twin learn sniff dry Camera",
    "twin learn identify",
    "twin learn inline",
    "twin learn inline confirm",
    "twin learn inline confirm dry Canon R5",
    "twin learn inline dry confirm",
    "twin learn inline confirm spoof lib 3",
    "twin learn inline confirm spoof builtin 2 dry Canon R5",
    "twin learn inline spoof lib 3 confirm",
    "twin learn inline confirm spoof",
    "twin learn inline confirm spoof lib",
    "twin learn inline confirm spoof lib 0",
    "twin learn inline confirm spoof nope 1",
    "twin learn identify spoof lib 3",
    "twin learn frob",
    "twin learn identify 0123456789012345678901234",
    "twin rename 4 My phone",
    "twin rename 4",
    "twin delete 4",
    "twin delete 4 confirm",
    "twin",
    "twin frob",
    "frobnicate",
    "",
    "mem",
    "mem 1",
    "diag",
    "DIAG",
    "diag now",
    "help me", "STATE now", "\tstate", "fc", "fc trigger", "fc trigger qc3 5000 confirm", "fc trigger qc3 5000 nope",
    "fc trigger qc3 9000 confirm extra", "fc vooc ON", "pd", "pd reset now", "pd reset", "PD RESET", "pd caps", "pd silent",
    "pd rescan now", "cc", "cc open 5 6", "log", "log on off", "stream on log trace run power all", "stream on all power=50",
    "stream on old old", "stream on power power=5", "stream on power=5 power=6", "stream on power=1000000",
    "stream on POWER=50", "trace stream all now", "twin delete 4 confirm now", "twin delete 13 confirm",
    "twin rename 13 x", "twin rename 4 0123456789012345678901234", "twin rename 4 Exactly twenty-four chars",
    "twin learn sniff", "twin learn identify dry", "twin run all", "twin run 0 confirm", "twin predict 3 4",
    "twin list now", "twin status now", "twin learn inline confirm spoof lib 65536", "twin learn inline confirm spoof builtin 0",
    "selftest", "selftest now", "sniff stream", "dm hiz", "lcd show", "pdstress status", "ufcs result", "vooc listen",
    "a b c d e f g h i j k l", "a b c d e f g h i j k l m", "qc2 9000 confirm",
};

// ---- part 2: the printers over remote replies ---------------------------------------------------------------------------------
struct Call { std::uint8_t cmd; std::vector<std::uint8_t> req; std::uint8_t status; std::vector<std::uint8_t> rsp; };
struct Word { std::string name, action; std::vector<Call> calls; std::string out; };
std::vector<Word> g_words;

void begin(const char* name, const char* action) {
    g_words.push_back(Word{name, action, {}, {}});
    g_out.clear();
}
void end() { g_words.back().out = g_out; }
template <class F>
void reply(remote::Cmd cmd, std::vector<std::uint8_t> req, F&& enc, remote::Status st = remote::Status::Ok) {
    std::array<std::uint8_t, remote::kMaxRspPayload> b{};
    const std::size_t n = enc(std::span<std::uint8_t>(b));
    g_words.back().calls.push_back(Call{static_cast<std::uint8_t>(cmd), std::move(req), static_cast<std::uint8_t>(st), {b.begin(), b.begin() + n}});
}
void reply_bytes(remote::Cmd cmd, std::vector<std::uint8_t> req, std::vector<std::uint8_t> rsp, remote::Status st = remote::Status::Ok) {
    g_words.back().calls.push_back(Call{static_cast<std::uint8_t>(cmd), std::move(req), static_cast<std::uint8_t>(st), std::move(rsp)});
}

// Hw::state() of the base, over the remote's values (V is the latest VBUS sample on the remote, the 2.5 s mean in the base).
void print_state(const remote::StateInfo& s, const remote::FcInfo& f, const remote::PdTriggerSnapshot& t) {
    std::string l;
    const auto add = [&l](const char* fm, auto... a) {
        char b[96];
        const std::size_t n = fmt::format(std::span<char>(b, sizeof b), fm, a...);
        l.append(b, n);
    };
    if (s.pm_online) add(K2_P("V=%dmV I=%dmA"), int(s.vbus_mv), int(s.current_ma));
    else add(K2_P("V=n/a I=n/a"));
    if (s.adc_flags & 1) add(K2_P(" dp=%d dm=%d cc1=%d cc2=%d"), int(s.dp_mv), int(s.dm_mv), int(s.cc1_mv), int(s.cc2_mv));
    else add(K2_P(" dp=n/a dm=n/a cc1=n/a cc2=n/a"));
    add(K2_P(" fc=%s"), fastcharge::name(static_cast<fastcharge::Protocol>(s.fc)));
    add(K2_P(" trig=%s"), fc::name(static_cast<fc::State>(f.state)));
    add(K2_P(" pd=%dpdo"), s.pd_valid ? int(s.num_pdos) : 0);
    if (t.con_valid) add(K2_P(" %dmV/%dmA"), int(t.con_mv), int(t.con_ma));
    add("\r\n");
    put(l);
}

void words_state() {
    for (int v = 0; v < 2; v++) {
        begin(v ? "state offline" : "state", "state;");
        remote::StateInfo s;
        remote::FcInfo f;
        remote::PdTriggerSnapshot t;
        if (v == 0) {
            s.pm_online = 1; s.vbus_mv = 9012; s.current_ma = -1530; s.power_mw = 13788;
            s.adc_flags = 1; s.dp_mv = 600; s.dm_mv = 3300; s.cc1_mv = 1650; s.cc2_mv = 0;
            s.fc = static_cast<std::uint8_t>(fastcharge::Protocol::Qc3); s.pd_valid = 1; s.num_pdos = 5;
            f.state = static_cast<std::uint8_t>(fc::State::Active);
            t.con_valid = 1; t.con_mv = 9000; t.con_ma = 2000;
        } else {
            s.num_pdos = 3;   // caps not valid: pd=0pdo
        }
        reply(remote::Cmd::GetState, {}, [&](auto o) { return remote::encode_state(o, s); });
        reply(remote::Cmd::Fc, {remote::kFcStatus}, [&](auto o) { return remote::encode_fc(o, f); });
        reply(remote::Cmd::PdTriggerStatus, {}, [&](auto o) { return remote::encode_pd_trigger(o, t); });
        print_state(s, f, t);
        end();
    }
}

void words_stop() {
    begin("stop", "stop;");
    remote::StopInfo s;
    s.active = 5; s.vbus_mv = 5012; s.fc_release_busy = true;
    reply(remote::Cmd::Stop, {}, [&](auto o) { return remote::encode_stop(o, s); });
    tput(K2_P("stop active=%u vbus=%d fc_release_busy=%u raw=%u\r\n"), static_cast<unsigned>(s.active), static_cast<int>(s.vbus_mv),
         s.fc_release_busy ? 1u : 0u, 0u);
    done(nullptr);
    end();
}

void words_pd_reset() {
    begin("pd reset", "pdreset;");
    reply_bytes(remote::Cmd::PdReset, {}, {0});
    done(nullptr);
    end();
    begin("pd reset refused", "pdreset;");
    reply_bytes(remote::Cmd::PdReset, {}, {3}, remote::Status::Busy);
    done(K2_P("refused (sink attached or busy)"));
    end();
}

void words_fc() {
    begin("fc trigger", "fc1,9000c;");
    reply_bytes(remote::Cmd::Fc, {remote::kFcTrigger, 1, 0x28, 0x23, remote::kFcConfirm}, {});
    done(nullptr);
    end();
    begin("fc trigger 5 V", "fc0,5000;");
    reply_bytes(remote::Cmd::Fc, {remote::kFcTrigger, 0, 0x88, 0x13, 0}, {});
    done(nullptr);
    end();
    for (int k = 0; k < 4; k++) {
        static const char* const kNames[] = {"fc trigger svooc lock", "fc trigger busy", "fc trigger fail", "fc trigger refused"};
        begin(kNames[k], "fc5,11000c;");
        const std::vector<std::uint8_t> req{remote::kFcTrigger, 5, 0xF8, 0x2A, remote::kFcConfirm};
        if (k < 2) {
            reply_bytes(remote::Cmd::Fc, req, {}, remote::Status::Busy);
            remote::SvoocSnapshot v;
            v.stage = k == 0 ? svooc::Stage::Answer : svooc::Stage::Done;
            reply(remote::Cmd::Fc, {remote::kFcSvooc, remote::kSvoocStatus, 0}, [&](auto o) { return remote::encode_svooc(o, v); });
            done(k == 0 ? K2_P("busy (SuperVOOC trigger running)") : "busy");
        } else {
            reply_bytes(remote::Cmd::Fc, req, {}, remote::Status::BadArg);
            remote::FcInfo f;
            f.fail = static_cast<std::uint8_t>(k == 2 ? fc::Fail::NoHandshake : fc::Fail::None);
            reply(remote::Cmd::Fc, {remote::kFcStatus}, [&](auto o) { return remote::encode_fc(o, f); });
            done(k == 2 ? fc::name(fc::Fail::NoHandshake) : K2_P("refused"));
        }
        end();
    }
    begin("fc reset", "fcreset;");
    reply_bytes(remote::Cmd::Fc, {remote::kFcReset}, {});
    done(nullptr);
    end();
}

// Hw::vooc_monitor() of the base, after the switch.
void print_vooc(const remote::VoocSnapshot& m) {
    const vooc::Summary& s = m.s;
    tput(K2_P("vooc %s %s sessions=%u active=%u wakes=%u partials=%u edges=%u frames=%u\r\n"),
         m.enabled ? "on" : "off", m.running ? K2_P("running") : "idle", unsigned(s.sessions),
         unsigned(s.active), unsigned(s.wakes), unsigned(s.partials), unsigned(s.edges),
         unsigned(s.frames));
    tput(K2_P("vooc hs=%u/%u ident=0x%02X/0x%03X pairs=%u r82=0x%03X min=0x%03X max=0x%03X n=%u p82_us=%u/%u n=%u\r\n"),
         unsigned(s.handshake), unsigned(s.hs_pairs), unsigned(s.ident), unsigned(s.ident_reply),
         unsigned(s.pairs), unsigned(s.r82_last), unsigned(s.r82_min), unsigned(s.r82_max),
         unsigned(s.r82_n), unsigned(s.p82_last_us), unsigned(s.p82_mean_us()), unsigned(s.p82_n));
    tput(K2_P("vooc guard %s storms=%u last=%u/%ums retry_ms=%u\r\n"),
         m.guard.paused ? K2_P("paused") : "ok", unsigned(m.guard.storms), unsigned(m.guard.edges),
         unsigned(m.guard.ms), unsigned(m.guard.retry_ms));
    for (std::size_t i = 0; i < s.ncmds && i < s.cmds.size(); i++) {
        tput(K2_P("vooc cmd 0x%02X n=%u last=0x%03X\r\n"), unsigned(s.cmds[i].cmd),
             unsigned(s.cmds[i].count), unsigned(s.cmds[i].last));
    }
    if (s.other) tput(K2_P("vooc other=%u (table full)\r\n"), unsigned(s.other));
    if (s.stalled()) tput(K2_P("vooc stalled on 0x%02X, %u silent replies\r\n"), unsigned(s.stall_cmd), unsigned(s.stall_n));
}

void words_vooc() {
    struct V { const char* name; const char* action; int on; int ncmds; bool stall; };
    static const V kV[] = {{"fc vooc", "vooc2;", -1, 3, false}, {"fc vooc on", "vooc1;", 1, 0, false},
                           {"fc vooc off", "vooc0;", 0, 11, true}};
    for (const V& c : kV) {
        begin(c.name, c.action);
        remote::VoocSnapshot m;
        m.enabled = c.on != 0; m.running = c.on == -1;
        vooc::Summary& s = m.s;
        s.sessions = 2; s.active = true; s.wakes = 7; s.partials = 1; s.edges = 123456; s.frames = 4321; s.pairs = 999;
        s.handshake = true; s.hs_pairs = 12; s.ident = 0x5A; s.ident_reply = 0x1B3; s.r82_last = 0x2C1; s.r82_min = 0x201;
        s.r82_max = 0x3FF; s.r82_n = 40; s.p82_last_us = 1830; s.p82_n = 0;
        m.guard.paused = c.stall; m.guard.storms = 3; m.guard.edges = 812; m.guard.ms = 40; m.guard.retry_ms = 2500;
        s.ncmds = static_cast<std::uint8_t>(c.ncmds);
        for (int i = 0; i < c.ncmds && i < int(s.cmds.size()); i++) s.cmds[i] = vooc::CmdStat{std::uint8_t(0x80 + i), std::uint16_t(10 * i + 1), std::uint16_t(0x100 + i)};
        if (c.stall) { s.other = 4; s.stall_cmd = 0x88; s.stall_n = 277; }
        const std::vector<std::uint8_t> page0 = c.on < 0 ? std::vector<std::uint8_t>{remote::kFcVooc, 0}
                                                         : std::vector<std::uint8_t>{remote::kFcVooc, 0, std::uint8_t(c.on)};
        reply(remote::Cmd::Fc, page0, [&](auto o) { return remote::encode_vooc(o, m, 0); });
        for (std::uint8_t pg = 1; (pg - 1u) * remote::kVoocRowsPerPage < std::min<std::size_t>(s.ncmds, s.cmds.size()); pg++)
            reply(remote::Cmd::Fc, {remote::kFcVooc, pg}, [&](auto o) { return remote::encode_vooc(o, m, pg); });
        print_vooc(m);
        done(nullptr);
        end();
    }
    begin("fc vooc on svooc lock", "vooc1;");
    reply_bytes(remote::Cmd::Fc, {remote::kFcVooc, 0, 1}, {}, remote::Status::Busy);
    done(K2_P("busy (SuperVOOC trigger running)"));
    end();
}

// diag_print() of the base.
void print_diag(const pd::diag::Report& r, std::uint8_t state, unsigned sessions) {
    namespace dg = pd::diag;
    if (state == dg::wire::kStateNone) { put(K2_P("no PD session yet\r\n")); return; }
    tput(K2_P("session %s, %u.%u s, %u finished\r\n"), state == dg::wire::kStateOpen ? "open" : "last",
         unsigned(r.dur_ms / 1000), unsigned(r.dur_ms % 1000 / 100), sessions);
    const unsigned n = dg::line_count(r);
    for (unsigned i = 0; i < n; i++) {
        dg::Line l;
        if (!dg::line(r, i, l)) continue;
        const char* tag = l.kind != dg::LineKind::Title ? "" : l.sev == dg::Sev::Fail ? K2_P("FAIL ") : l.sev == dg::Sev::Warn ? K2_P("WARN ") : K2_P("     ");
        tput(K2_P("%s%s%s\r\n"), l.kind == dg::LineKind::Note ? K2_P("      ") : "  ", tag, l.text.data());
    }
}

void words_diag() {
    namespace dg = pd::diag;
    for (int v = 0; v < 2; v++) {
        begin(v ? "diag" : "diag none", "diag;");
        dg::Report r;
        const std::uint8_t state = v ? dg::wire::kStateLast : dg::wire::kStateNone;
        const std::uint16_t sessions = v ? 4 : 0;
        if (v) {
            r.empty = false; r.dur_ms = 73450; r.link = 1; r.power = 1;
            r.n = 3;
            r.f[0] = dg::Finding{dg::Sev::Fail, dg::Group::Contract, dg::Code::HardReset, 1200, 2, 0, 0, 0};
            r.f[1] = dg::Finding{dg::Sev::Warn, dg::Group::Power, dg::Code::PowerShort, 3000, 45000, 65000, 0, 0};
            r.f[2] = dg::Finding{dg::Sev::Info, dg::Group::Contract, dg::Code::ManyRequests, 9000, 12, 0, 0, 0};
        }
        const auto enc = [&](std::vector<std::uint8_t> req) {
            reply(remote::Cmd::Diagnose, req, [&](auto o) { return dg::wire::encode(r, state, sessions, req, o); });
        };
        enc({dg::wire::kOpStatus});
        if (v) {
            const unsigned n = dg::line_count(r);
            for (unsigned i = 0; i < n; i++) {
                dg::Line l;
                dg::line(r, i, l);
                const std::size_t len = std::strlen(l.text.data());
                std::size_t off = 0;
                do {
                    enc({dg::wire::kOpLine, std::uint8_t(i), std::uint8_t(off)});
                    off += std::min<std::size_t>(len - off, remote::kMaxRspPayload - dg::wire::kLineHeader);
                } while (off < len);
            }
        }
        print_diag(r, state, sessions);
        end();
    }
}

void words_mem() {
    for (int v = 0; v < 2; v++) {
        begin(v ? "mem not ready" : "mem", "mem;");
        memstat::Snapshot s;
        if (!v) {
            s.ok = true; s.fs_valid = true; s.ram_total = 98304; s.ram_static = 61234; s.psp_size = 36000; s.psp_now = 30111;
            s.psp_low = 7696; s.msp_size = 2048; s.msp_low = 1100; s.fs_blocks = 146; s.fs_used = 40; s.fs_block_bytes = 2048;
            s.image_bytes = 801836; s.flash_bytes = 815104;
        }
        reply(remote::Cmd::Memory, {}, [&](auto o) { return remote::encode_memory(o, s); });
        for (int i = 0; i < memstat::kRows; i++) {
            const auto row = static_cast<memstat::Row>(i);
            char val[memstat::kValueMax + 1];
            const std::size_t n = memstat::row_text(row, s, std::span<char>(val, memstat::kValueMax));
            put(memstat::row_label(row)); put(" "); put(std::string_view(val, n)); put("\r\n");
        }
        end();
    }
}

void words_stream() {
    struct S { const char* name; const char* action; std::vector<std::uint8_t> req; std::uint8_t err; const char* why; };
    const S kS[] = {
        {"log on", "log1;", {remote::kCdcLog, 1}, 0, nullptr},
        {"log off", "log0;", {remote::kCdcLog, 0}, 0, nullptr},
        {"stream on", "stream15,0;", {remote::kCdcStart, 15, 0, 0, 0}, 0, nullptr},
        {"stream on power", "stream12,50,old;", {remote::kCdcStart, 12, 50, 0, 1}, 0, nullptr},
        {"stream on running", "stream1,0;", {remote::kCdcStart, 1, 0, 0, 0}, remote::kCdcErrRunning, K2_P("already streaming (stream off first)")},
        {"stream off", "stream0,0;", {remote::kCdcStop}, 0, nullptr},
        {"stream off idle", "stream0,0;", {remote::kCdcStop}, remote::kCdcErrNotRunning, K2_P("no stream running")},
        {"trace stream", "trace1;", {remote::kCdcStart, 2, 0, 0, 0}, 0, nullptr},
        {"trace stream all", "trace2;", {remote::kCdcStart, 2, 0, 0, 1}, 0, nullptr},
        {"trace stop", "trace0;", {remote::kCdcStop}, 0, nullptr},
    };
    for (const S& c : kS) {
        begin(c.name, c.action);
        reply_bytes(remote::Cmd::CdcStream, c.req, {c.err, 0, 0, 1});
        done(c.why);
        end();
    }
}

// ---- twins -------------------------------------------------------------------------------------------------------------------
twin::Twin make_twin(const char* name, std::uint16_t vid, std::uint16_t pid) {
    twin::Twin t;
    std::strcpy(t.name.data(), name);
    t.vid = vid; t.pid = pid;
    t.id_hi = std::uint16_t((0x4C000000u | vid) >> 23);
    t.pd_rev = 2;
    t.num_pdos = 3;
    t.pdos = {0x0801912C, 0x0002D12C, 0xC0DC323C};
    t.rdo = 0x2002D12C;
    t.rdo_pdo = 0x0002D12C;
    return t;
}
void get_twin(std::uint8_t seq, const twin::Twin& t) {   // the record in GET parts, as the translators fetch it
    std::array<std::uint8_t, twin::kMaxFileBytes> rec{};
    const std::size_t n = twin::encode(t, seq, rec);
    const std::size_t parts = (n + twin::wire::kChunk - 1) / twin::wire::kChunk;
    for (std::uint8_t p = 0; p < parts; p++)
        reply(remote::Cmd::Twin, {remote::kTwGet, seq, p},
              [&](auto o) { return twin::wire::encode_chunk(seq, p, std::span<const std::uint8_t>(rec.data(), n), o); });
}
// vid_pid() of the base: an identity that is none prints as k2_remote prints it (pd::real_vid).
void print_vid_pid(std::uint16_t vid, std::uint16_t pid) {
    if (pd::real_vid(vid)) tput(K2_P("vid=%04X pid=%04X"), unsigned(vid), unsigned(pid));
    else tput(K2_P("vid=none pid=none"));
}
// twin_print() of the base; o == nullptr: the charger offered no list.
void print_twin(std::uint8_t seq, const twin::Twin& t, bool predict_it, const twin::Outcome* o) {
    if (!predict_it) {
        tput(K2_P("#%u %s  "), unsigned(seq), t.name.data());
        print_vid_pid(t.vid, t.pid);
        tput(K2_P(" pdos=%u\r\n"), unsigned(t.num_pdos));
        return;
    }
    if (!o) {
        tput(K2_P("#%u %s  no charger list\r\n"), unsigned(seq), t.name.data());
        return;
    }
    char s[24];
    twin::present::summary(*o, s);
    if (o->kind == twin::Kind::None) {
        tput(K2_P("#%u %s  %s\r\n"), unsigned(seq), t.name.data(), s);
        return;
    }
    tput(K2_P("#%u %s  %s  %s  pos %u %umV %umA%s\r\n"), unsigned(seq), t.name.data(), s, twin::present::note(o->limiter), unsigned(o->pos),
         unsigned(o->mv), unsigned(o->ma), o->mismatch ? K2_P(" mismatch") : "");
}

struct Lib { std::uint8_t seq; twin::Twin t; bool caps; twin::Outcome o; };
std::vector<Lib> library() {
    std::vector<Lib> l;
    twin::Outcome a; a.kind = twin::Kind::Fixed; a.pos = 2; a.mv = 9000; a.ma = 2000; a.mw = 18000; a.want_mw = 27000; a.limiter = twin::Limiter::Charger;
    twin::Outcome b; b.kind = twin::Kind::Pps; b.pos = 4; b.mv = 11000; b.ma = 3000; b.mw = 33000; b.want_mw = 33000; b.mismatch = true;
    twin::Outcome c;   // kind None
    l.push_back({2, make_twin("Pixel 9", 0x18D1, 0x4EE1), true, a});
    l.push_back({5, make_twin("Dock with a long nam", 0x17EF, 0x3071), true, b});
    l.push_back({7, make_twin("Camera", 0x04A9, 0x32D2), true, c});
    l.push_back({9, make_twin("Watch", 0, 0), false, {}});
    return l;
}
void list_reply(const std::vector<Lib>& l) {
    std::vector<std::uint8_t> s;
    for (const Lib& x : l) s.push_back(x.seq);
    reply(remote::Cmd::Twin, {remote::kTwList}, [&](auto o) { return twin::wire::encode_list(s, o); });
}
void predict_reply(const Lib& x) {
    if (!x.caps) { reply_bytes(remote::Cmd::Twin, {remote::kTwPredict, x.seq}, {twin::wire::kErrNoCaps}); return; }
    twin::Facts f;
    reply(remote::Cmd::Twin, {remote::kTwPredict, x.seq}, [&](auto o) { return twin::wire::encode_predict(x.seq, x.o, f, o); });
}

void words_twin_list() {
    const std::vector<Lib> l = library();
    begin("twin list", "twin0,0,'';");
    list_reply(l);
    for (const Lib& x : l) { get_twin(x.seq, x.t); print_twin(x.seq, x.t, false, nullptr); }
    done(nullptr);
    end();
    begin("twin list empty", "twin0,0,'';");
    list_reply({});
    put(K2_P("no twins saved\r\n"));
    done(nullptr);
    end();
    begin("twin predict all", "twin1,0,all,'';");
    list_reply(l);
    for (const Lib& x : l) { get_twin(x.seq, x.t); predict_reply(x); print_twin(x.seq, x.t, true, x.caps ? &x.o : nullptr); }
    done(nullptr);
    end();
    begin("twin predict one", "twin1,5,'';");
    list_reply(l);
    get_twin(l[1].seq, l[1].t); predict_reply(l[1]); print_twin(l[1].seq, l[1].t, true, &l[1].o);
    done(nullptr);
    end();
    begin("twin predict missing", "twin1,3,'';");
    list_reply(l);
    done(twin::err_name(twin::Err::NotFound));
    end();
}

void words_twin_status() {
    const std::vector<Lib> l = library();
    for (int v = 0; v < 2; v++) {
        begin(v ? "twin status inline" : "twin status", "twin3,0,'';");
        // STATUS [0, running, reason, count, done, current, restoring, mask u16, waking]: hand-built (a live::Runner has no setters)
        const std::uint16_t mask = (1u << (2 - 1)) | (1u << (9 - 1)) | (1u << (5 - 1));
        reply_bytes(remote::Cmd::Twin, {remote::kTwStatus},
                    {0, std::uint8_t(v ? 0 : 1), std::uint8_t(v ? twin::live::Reason::Cancelled : twin::live::Reason::Done), 3, 2, 5,
                     std::uint8_t(v), std::uint8_t(mask), std::uint8_t(mask >> 8), std::uint8_t(v ? 0 : 1)});
        tput(K2_P("twin %s %u/%u current=%u reason=%s%s%s\r\n"), v ? "idle" : K2_P("running"), 2u, 3u, 5u,
             twin::live::name(v ? twin::live::Reason::Cancelled : twin::live::Reason::Done), v ? K2_P(" restoring") : "",
             v ? "" : K2_P(" waking"));
        const twin::live::Slot slots[] = {{twin::live::Verdict::Granted, twin::live::Skip::None, 9010},
                                          {twin::live::Verdict::Skipped, twin::live::Skip::AboveCeiling, 0},
                                          {twin::live::Verdict::Refused, twin::live::Skip::None, 5000}};
        int si = 0;
        for (const Lib& x : l) {
            if (!(mask >> (x.seq - 1) & 1)) continue;
            const twin::live::Slot& s = slots[si++];
            reply(remote::Cmd::Twin, {remote::kTwResult, x.seq}, [&](auto o) { return twin::wire::encode_slot(x.seq, s, o); });
            get_twin(x.seq, x.t);
            predict_reply(x);
            const twin::Outcome o = x.caps ? x.o : twin::Outcome{};
            char p[24];
            twin::present::proof(s.verdict, s.measured_mv, o, p);
            tput(K2_P("#%u %s  %s%s%s\r\n"), unsigned(x.seq), x.t.name.data(), p, s.skip != twin::live::Skip::None ? "  " : "",
                 twin::live::name(s.skip));
        }
        pd::IqStatus q{};
        twin_hw::InlineLearn il{};
        if (v) {
            q.phase = pd::IqPhase::Done; q.why = pd::IqWhy::None; q.match = pd::IqMatch::Differs;
            q.id.valid = true; q.id.vid = 0x22D9; q.num_sink_pdos = 4; q.asked_mask = 0x3F; q.ok_mask = 0x1B; q.refused_mask = 0x04;
            q.silent_mask = 0x20; q.late_mask = 0x02; q.sent = 9; q.resets_sent = 2; q.resets_seen = 1;
            q.num_epr_pdos = 2; q.epr_pdos[0] = 0xC8D0A12C; q.epr_pdos[1] = 0x8642D0FA;
            q.spoof = true; q.sopp_queries = 3; q.sopp_replies = 2; q.sopp_real = true;
            q.first = {true, 2, 2, 0x2002D12C, 0x0002D12C}; q.second = {true, 4, 2, 0x4004B12C, 0x0004B12C};
            il.done = true; il.save = false; il.result.how = twin_hw::Learn::Ok; il.result.store.seq = 6; il.result.store.existed = true;
        }
        reply(remote::Cmd::Twin, {remote::kTwInline, twin::wire::kInlineStatus},
              [&](auto o) { return twin::wire::encode_iq_status(false, il, q, o); });
        if (q.phase != pd::IqPhase::Idle) {
            if (q.num_epr_pdos)
                reply(remote::Cmd::Twin, {remote::kTwInline, twin::wire::kInlineAnswers, 4},
                      [&](auto o) { return twin::wire::encode_iq_answers(q, 4, o); });
            const twin_hw::InlineLearn& lr = il;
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
            if (lr.done)
                tput(K2_P("inline learn %s #%u%s%s\r\n"), twin_hw::name(lr.result.how), unsigned(lr.result.store.seq),
                     lr.result.store.existed ? K2_P(" updated") : "", lr.save ? "" : K2_P(" (dry)"));
        }
        done(nullptr);
        end();
    }
}

void words_twin_actions() {
    const std::vector<Lib> l = library();
    for (int v = 0; v < 2; v++) {
        begin(v ? "twin cancel idle" : "twin cancel", "twin8,0,'';");
        reply_bytes(remote::Cmd::Twin, {remote::kTwCancel}, {0, std::uint8_t(v ? 0 : 1)});
        reply_bytes(remote::Cmd::Twin, {remote::kTwInline, twin::wire::kInlineAbort}, {0, twin::wire::kInlineAbort, 0});
        tput(K2_P("twin cancelled was_running=%u\r\n"), v ? 0u : 1u);
        done(nullptr);
        end();
    }
    begin("twin run one", "twin2,2,c,'';");
    get_twin(2, l[0].t);
    reply(remote::Cmd::Twin, {remote::kTwRun, twin::wire::kRunConfirm, 1, 2}, [&](auto o) { return twin::wire::encode_run(twin::live::Refusal::None, 1, o); });
    tput(K2_P("twin run started n=%u (twin status for the verdicts)\r\n"), 1u);
    done(nullptr);
    end();
    begin("twin run all", "twin2,0,all,c,'';");
    reply(remote::Cmd::Twin, {remote::kTwRun, twin::wire::kRunConfirm, 0}, [&](auto o) { return twin::wire::encode_run(twin::live::Refusal::None, 4, o); });
    tput(K2_P("twin run started n=%u (twin status for the verdicts)\r\n"), 4u);
    done(nullptr);
    end();
    begin("twin run refused", "twin2,0,all,c,'';");
    reply(remote::Cmd::Twin, {remote::kTwRun, twin::wire::kRunConfirm, 0}, [&](auto o) { return twin::wire::encode_run(twin::live::Refusal::NoSource, 4, o); });
    done(twin::live::name(twin::live::Refusal::NoSource));
    end();
    begin("twin run busy", "twin2,0,all,c,'';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwRun, twin::wire::kRunConfirm, 0}, {remote::kTwErrBusy}, remote::Status::Busy);
    done("busy");
    end();
    begin("twin run missing", "twin2,3,c,'';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwGet, 3, 0}, {std::uint8_t(twin::Err::NotFound)});
    done(twin::err_name(twin::Err::NotFound));
    end();
    // learn identify / sniff: [3, how, dry, name...]
    struct L { const char* name; const char* action; std::uint8_t how; bool dry; const char* typed; twin_hw::Learn res; twin::Err err; bool existed, unchanged; };
    const L kL[] = {
        {"twin learn identify", "twin4,0,'Pixel 9';", 0, false, "Pixel 9", twin_hw::Learn::Ok, twin::Err::Ok, false, false},
        {"twin learn sniff dry", "twin5,0,dry,'Camera';", 1, true, "Camera", twin_hw::Learn::Ok, twin::Err::Ok, true, true},
        {"twin learn not ready", "twin4,0,'';", 0, false, "", twin_hw::Learn::NotReady, twin::Err::Ok, false, false},
        {"twin learn full", "twin4,0,'X';", 0, false, "X", twin_hw::Learn::Store, twin::Err::Full, false, false},
    };
    for (const L& c : kL) {
        begin(c.name, c.action);
        std::vector<std::uint8_t> req{remote::kTwLearn, c.how, std::uint8_t(c.dry ? remote::kTwLearnDry : 0)};
        for (const char* p = c.typed; *p; p++) req.push_back(std::uint8_t(*p));
        const bool anon = c.how == 1;   // a sniffed device that never said who it is
        twin::Twin t = make_twin(*c.typed ? c.typed : "Phone 3", anon ? 0 : 0x2717, anon ? 0 : 0xFF40);
        twin::Result r;
        r.seq = 6; r.existed = c.existed; r.unchanged = c.unchanged; r.err = c.err;
        reply(remote::Cmd::Twin, req, [&](auto o) { return twin::wire::encode_learn(std::uint8_t(c.res), std::uint8_t(c.err), r, t, o); });
        if (c.res == twin_hw::Learn::Store) done(twin::err_name(c.err));
        else if (c.res != twin_hw::Learn::Ok) done(twin_hw::name(c.res));
        else {
            tput(K2_P("twin %s #%u %s "), c.dry ? K2_P("learned (dry, not saved)") : K2_P("saved"), unsigned(r.seq), t.name.data());
            print_vid_pid(t.vid, t.pid);
            tput(K2_P(" pdos=%u%s%s\r\n"), unsigned(t.num_pdos), r.existed ? K2_P(" updated") : "", r.unchanged ? K2_P(" unchanged") : "");
            done(nullptr);
        }
        end();
    }
    begin("twin learn busy", "twin4,0,'';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwLearn, 0, 0}, {remote::kTwErrBusy}, remote::Status::Busy);
    done("busy");
    end();
    // learn inline: [11, 1, flags, (kind, id u16,) name]
    struct I { const char* name; const char* action; std::vector<std::uint8_t> req; pd::IqRefusal r; bool dry, spoof; };
    const I kI[] = {
        {"twin learn inline", "twin9,0,c,'';", {remote::kTwInline, 1, twin::wire::kInlineConfirm}, pd::IqRefusal::None, false, false},
        {"twin learn inline spoof dry", "twin9,0,c,dry,spoof0:2,'Canon R5';",
         {remote::kTwInline, 1, twin::wire::kInlineConfirm | twin::wire::kInlineDry | twin::wire::kInlineSpoof, 0, 2, 0, 'C', 'a', 'n', 'o', 'n', ' ', 'R', '5'},
         pd::IqRefusal::None, true, true},
        {"twin learn inline refused", "twin9,0,c,'';", {remote::kTwInline, 1, twin::wire::kInlineConfirm}, pd::IqRefusal::NotInline, false, false},
    };
    for (const I& c : kI) {
        begin(c.name, c.action);
        reply_bytes(remote::Cmd::Twin, c.req,
                    {std::uint8_t(c.r == pd::IqRefusal::None ? 0 : twin::wire::kErrIqRefused), twin::wire::kInlineStart, std::uint8_t(c.r)});
        if (c.r != pd::IqRefusal::None) done(pd::iq_refusal_name(c.r));
        else {
            tput(K2_P("twin inline started%s%s (twin status follows it, twin cancel stops it)\r\n"), c.dry ? " dry" : "",
                 c.spoof ? K2_P(" with a cable spoof") : "");
            done(nullptr);
        }
        end();
    }
    // rename / delete: [4, seq, name] / [5, seq, 1] -> [err, seq]
    begin("twin rename", "twin7,4,'My phone';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwRename, 4, 'M', 'y', ' ', 'p', 'h', 'o', 'n', 'e'}, {0, 4});
    done(nullptr);
    end();
    begin("twin rename taken", "twin7,4,'My phone';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwRename, 4, 'M', 'y', ' ', 'p', 'h', 'o', 'n', 'e'}, {std::uint8_t(twin::Err::Exists), 4});
    done(twin::err_name(twin::Err::Exists));
    end();
    begin("twin delete", "twin6,4,c,'';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwDelete, 4, 1}, {0, 4});
    done(nullptr);
    end();
    begin("twin delete busy", "twin6,4,c,'';");
    reply_bytes(remote::Cmd::Twin, {remote::kTwDelete, 4, 1}, {remote::kTwErrBusy}, remote::Status::Busy);
    done("busy");
    end();
}

template <class E, class F>
void names(std::ostringstream& j, const char* key, int n, F&& f, bool last = false) {
    j << "  " << js(key) << ": [";
    for (int i = 0; i < n; i++) j << (i ? ", " : "") << js(text(f(static_cast<E>(i))));
    j << (last ? "]\n" : "],\n");
}

std::string build() {
    std::ostringstream j;
    j << "{\n \"help\": ";
    {
        Rec r;
        shell::Shell sh(r);
        sh.execute("help");
        j << js(r.out);
    }
    j << ",\n \"parse\": [\n";
    bool first = true;
    for (const char* line : kLines) {
        Rec r;
        shell::Shell sh(r);
        for (const char* p = line; *p; p++) sh.feed(*p);
        sh.feed('\r');
        if (std::strcmp(line, "help") == 0) r.out = "(help)";   // the help text is above
        if (lab_routed(line)) { r.out.clear(); r.calls = "LAB;"; }
        j << (first ? "" : ",\n") << "  {\"line\": " << js(line) << ", \"out\": " << js(r.out) << ", \"calls\": " << js(r.calls) << "}";
        first = false;
    }
    j << "\n ],\n \"words\": [\n";
    first = true;
    for (const Word& w : g_words) {
        j << (first ? "" : ",\n") << "  {\"name\": " << js(w.name) << ", \"action\": " << js(w.action) << ", \"out\": " << js(w.out)
          << ", \"calls\": [";
        for (std::size_t i = 0; i < w.calls.size(); i++) {
            const Call& c = w.calls[i];
            j << (i ? ", " : "") << "[" << int(c.cmd) << ", \"" << hex(c.req.data(), c.req.size()) << "\", " << int(c.status) << ", \""
              << hex(c.rsp.data(), c.rsp.size()) << "\"]";
        }
        j << "]}";
        first = false;
    }
    j << "\n ],\n \"names\": {\n";
    names<fc::State>(j, "fc_state", 8, [](fc::State v) { return fc::name(v); });
    names<fc::Fail>(j, "fc_fail", 24, [](fc::Fail v) { return fc::name(v); });
    names<fastcharge::Protocol>(j, "fc_label", 24, [](fastcharge::Protocol v) { return fastcharge::name(v); });
    names<pd::IqPhase>(j, "iq_phase", 12, [](pd::IqPhase v) { return pd::iq_phase_name(v); });
    names<pd::IqWhy>(j, "iq_why", 16, [](pd::IqWhy v) { return pd::iq_why_name(v); });
    names<pd::IqMatch>(j, "iq_match", 4, [](pd::IqMatch v) { return pd::iq_match_name(v); });
    names<pd::IqRefusal>(j, "iq_refusal", 16, [](pd::IqRefusal v) { return pd::iq_refusal_name(v); });
    names<twin::Err>(j, "twin_err", 7, [](twin::Err v) { return twin::err_name(v); });
    names<twin_hw::Learn>(j, "learn", 5, [](twin_hw::Learn v) { return twin_hw::name(v); });
    names<twin::live::Refusal>(j, "live_refusal", 7, [](twin::live::Refusal v) { return twin::live::name(v); });
    names<twin::live::Reason>(j, "live_reason", 4, [](twin::live::Reason v) { return twin::live::name(v); });
    names<twin::live::Skip>(j, "live_skip", 5, [](twin::live::Skip v) { return twin::live::name(v); });
    names<twin::Limiter>(j, "limiter", 4, [](twin::Limiter v) { return twin::present::note(v); }, true);
    j << " }\n}\n";
    return j.str();
}

}  // namespace

int main(int argc, char** argv) {
    words_state();
    words_stop();
    words_pd_reset();
    words_fc();
    words_vooc();
    words_diag();
    words_mem();
    words_stream();
    words_twin_list();
    words_twin_status();
    words_twin_actions();
    const std::string j = build();
    const char* path = "tests/fixtures/shell_words.json";
    if (argc > 1 && std::strcmp(argv[1], "--write") == 0) {
        std::ofstream(path, std::ios::binary) << j;
        std::printf("wrote %s\n", path);
        return 0;
    }
    std::ifstream in(path, std::ios::binary);
    std::stringstream have;
    have << in.rdbuf();
    CHECK_EQ(have.str() == j, true);   // stale: make host-build/test_shell_words && ./host-build/test_shell_words --write
    return test_report("test_shell_words");
}
