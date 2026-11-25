// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Debug shell line parser, see k2/core/shell.hpp.
#include "k2/core/shell.hpp"
#include "k2/core/build_config.h"
#include "k2/core/strpack.hpp"

#include <cstring>

namespace k2::shell {
namespace {

constexpr std::size_t kMaxTokens = 12;


constexpr const char* kUsageDrive = K2_P("usage: dp|dm hiz|0|0.6|3.3");
constexpr const char* kUsageCc = K2_P("usage: cc open <1..1000 ms>");
constexpr const char* kUsagePd = K2_P("usage: pd silent <s> | reset | rescan");
constexpr const char* kUsageFc = K2_P("usage: fc trigger <proto> <mV> [confirm] | fc reset");
constexpr const char* kUsageSniff = K2_P("usage: sniff stream | sniff stop | sniff synth <1..100000 edges/s>");
constexpr const char* kUsageTrace = K2_P("usage: trace stream [all] | trace stop");
constexpr const char* kUsageStream = K2_P("usage: stream on [log|trace|power[=1..100 Hz]|run|all] [old] | stream off");
constexpr const char* kUsageTwin = K2_P(
    "usage: twin list | predict [n|all] | run [n|all] confirm | status | cancel | learn identify|sniff [dry] [name] | "
    "learn inline confirm [spoof lib|builtin n] [dry] [name] | rename n name | delete n confirm");

constexpr std::array<const char*, static_cast<std::size_t>(fc::Proto::Count)> kProtos = {
    "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"}; // k2-plain: typed protocol words

bool is_space(char c) { return c == ' ' || c == '\t'; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

[[gnu::noinline]] bool same(std::string_view a, std::string_view b) {
    if (a.size() != b.size()) return false;
    for (std::size_t i = 0; i < a.size(); i++) if (lower(a[i]) != b[i]) return false;
    return true;
}

// Unsigned decimal, at most 6 digits; false on anything else.
[[gnu::noinline]] bool number(std::string_view s, std::uint32_t& out) {
    if (s.empty() || s.size() > 6) return false;
    std::uint32_t v = 0;
    for (char c : s) {
        if (c < '0' || c > '9') return false;
        v = v * 10 + static_cast<std::uint32_t>(c - '0');
    }
    out = v;
    return true;
}

[[gnu::noinline]] bool number_range(std::string_view s, std::uint32_t& out, std::uint32_t lo, std::uint32_t hi) {
    return number(s, out) && out >= lo && out <= hi;
}

struct Tokens {
    std::array<std::string_view, kMaxTokens> t{};
    std::size_t n = 0;
    bool overflow = false;
};

[[gnu::noinline]] Tokens split(std::string_view line) {
    Tokens r;
    std::size_t i = 0;
    while (i < line.size()) {
        while (i < line.size() && is_space(line[i])) i++;
        if (i >= line.size()) break;
        const std::size_t start = i;
        while (i < line.size() && !is_space(line[i])) i++;
        if (r.n == kMaxTokens) { r.overflow = true; break; }
        r.t[r.n++] = line.substr(start, i - start);
    }
    return r;
}

[[gnu::noinline]] void emit(Backend& b, std::string_view s) {
    if (!strpack::is_packed(s)) return b.write(s);
    strpack::Reader r(s.data());
    char buf[64];
    std::size_t n = 0;
    for (int ch; (ch = r.next()) >= 0;) {
        buf[n++] = static_cast<char>(ch);
        if (n == sizeof(buf)) { b.write({buf, n}); n = 0; }
    }
    if (n) b.write({buf, n});
}

[[gnu::noinline]] void err(Backend& b, const char* why) {
    b.write("err: "); // k2-plain: raw write before err text
    emit(b, why);
    b.write("\r\n");
}

[[gnu::noinline]] void done(Backend& b, const char* result) {
    if (result) err(b, result);
    else b.write("ok\r\n");
}

// D+/D- locked by the backend: the refusal is written and true returned; the command must not reach the backend.
[[gnu::noinline]] bool locked(Backend& b) {
    const char* why = b.lines_locked();
    if (why) err(b, why);
    return why != nullptr;
}

// Consumes an optional trailing `confirm` from [first, n); false when something else follows.
[[gnu::noinline]] bool trailing_confirm(const Tokens& k, std::size_t first, bool& confirm) {
    confirm = false;
    if (k.n == first) return true;
    if (k.n == first + 1 && same(k.t[first], "confirm")) { confirm = true; return true; }
    return false;
}

[[gnu::noinline]] void cmd_drive(Backend& b, const Tokens& k, bool dp) {
    if (k.n < 2) return err(b, kUsageDrive);
    dpdm::Drive d;
    bool needs_confirm = false;
    if (same(k.t[1], "hiz")) d = dpdm::Drive::HiZ;
    else if (k.t[1] == "0") d = dpdm::Drive::V0;
    else if (k.t[1] == "0.6") { d = dpdm::Drive::V0p6; needs_confirm = true; }
    else if (k.t[1] == "3.3") { d = dpdm::Drive::V3p3; needs_confirm = true; }
    else return err(b, K2_P("level is hiz, 0, 0.6 or 3.3"));
    bool confirm;
    if (!trailing_confirm(k, 2, confirm)) return err(b, K2_P("unexpected argument"));
    if (needs_confirm && !confirm) return err(b, K2_P("this level needs a trailing confirm"));
    if (locked(b)) return;
    done(b, b.drive(dp, d));
}

[[gnu::noinline]] void cmd_cc(Backend& b, const Tokens& k) {
    std::uint32_t ms;
    if (k.n != 3 || !same(k.t[1], "open") || !number_range(k.t[2], ms, 1, 1000))
        return err(b, kUsageCc);
    done(b, b.cc_open(ms));
}

[[gnu::noinline]] void cmd_pd(Backend& b, const Tokens& k) {
    std::uint32_t s;
    if (k.n == 3 && same(k.t[1], "silent")) {
        if (!number_range(k.t[2], s, 1, 600)) return err(b, K2_P("usage: pd silent <1..600 s>"));
        return done(b, b.pd_silent(s));
    }
    if (k.n == 2 && same(k.t[1], "reset")) return done(b, b.pd_reset());
    if (k.n == 2 && same(k.t[1], "rescan")) return done(b, b.pd_rescan());
    err(b, kUsagePd);
}

[[gnu::noinline]] void cmd_fc(Backend& b, const Tokens& k) {
    if (k.n == 2 && same(k.t[1], "reset")) return done(b, b.fc_reset());
    if (k.n >= 2 && same(k.t[1], "vooc")) {
        if (k.n == 2) return done(b, b.vooc_monitor(2));
        if (k.n == 3 && same(k.t[2], "on")) return locked(b) ? void() : done(b, b.vooc_monitor(1));
        if (k.n == 3 && same(k.t[2], "off")) return locked(b) ? void() : done(b, b.vooc_monitor(0));
        return err(b, K2_P("usage: fc vooc [on|off]"));
    }
    if (k.n < 4 || !same(k.t[1], "trigger")) return err(b, kUsageFc);
    std::size_t proto = kProtos.size();
    for (std::size_t i = 0; i < kProtos.size(); i++) if (same(k.t[2], kProtos[i])) proto = i;
    if (proto == kProtos.size()) return err(b, K2_P("unknown protocol"));
    std::uint32_t mv;
    if (!number_range(k.t[3], mv, 1, static_cast<std::uint32_t>(kMaxMv)))
        return err(b, K2_P("mV must be 1..36000"));
    bool confirm;
    if (!trailing_confirm(k, 4, confirm)) return err(b, K2_P("unexpected argument"));
    if (static_cast<int>(mv) > fc::kConfirmAboveMv && !confirm) return err(b, K2_P("above 5000 mV needs a trailing confirm"));
    if (locked(b)) return;
    done(b, b.fc_trigger(static_cast<fc::Proto>(proto), static_cast<int>(mv), confirm));
}

[[gnu::noinline]] void cmd_sniff(Backend& b, const Tokens& k) {
    std::uint32_t rate = 0;
    int mode = -1;
    if (k.n == 2 && same(k.t[1], "stream")) mode = 1;
    else if (k.n == 2 && same(k.t[1], "stop")) mode = 0;
    else if (k.n == 3 && same(k.t[1], "synth") && number_range(k.t[2], rate, 1, 100000)) mode = 2;
    if (mode >= 0) return locked(b) ? void() : done(b, b.sniff(mode, mode == 2 ? rate : 0));
    err(b, kUsageSniff);
}

[[gnu::noinline]] void cmd_trace(Backend& b, const Tokens& k) {
    if (k.n == 2 && same(k.t[1], "stream")) return done(b, b.trace(1));
    if (k.n == 3 && same(k.t[1], "stream") && same(k.t[2], "all")) return done(b, b.trace(2));
    if (k.n == 2 && same(k.t[1], "stop")) return done(b, b.trace(0));
    err(b, kUsageTrace);
}

// stream on [log|trace|power[=Hz]|run|all ...] [old] | stream off. Kind bits match k2::dbg::Mask. `all power=50` is fine
// (every kind, power at 50 Hz); naming one kind twice is a typo.
[[gnu::noinline]] void cmd_stream(Backend& b, const Tokens& k) {
    constexpr const char* kUsage = kUsageStream;
    if (k.n == 2 && same(k.t[1], "off")) return done(b, b.stream(0, 0, false));
    if (k.n < 2 || !same(k.t[1], "on")) return err(b, kUsage);
    struct Kind { const char* name; unsigned bit; };
    static constexpr Kind kKinds[] = {{"log", 1}, {"trace", 2}, {"run", 8}, {"all", 15}, {"power", 4}}; // k2-plain: typed words
    unsigned mask = 0, named = 0, hz = 0;
    bool history = false;
    for (std::size_t i = 2; i < k.n; i++) {
        unsigned bit = 0;
        std::uint32_t v = 0;
        const std::string_view t = k.t[i];
        if (same(t, "old")) {
            if (history) return err(b, kUsage);
            history = true;
            continue;
        }
        for (const Kind& kd : kKinds) if (same(t, kd.name)) { bit = kd.bit; break; }
        if (!bit) {
            if (t.size() > 6 && same(t.substr(0, 6), "power=") && number_range(t.substr(6), v, 1, 100)) {
                if (hz) return err(b, kUsage);
                hz = v;
                mask |= 4;
                continue;
            }
            return err(b, kUsage);
        }
        if (named & bit) return err(b, kUsage);
        named |= bit;
        mask |= bit;
    }
    done(b, b.stream(mask ? mask : 15, hz, history));
}

// A library number 1..12.
bool twin_seq(std::string_view s, std::uint8_t& out) {
    std::uint32_t v;
    if (!number_range(s, v, 1, kTwinMax)) return false;
    out = static_cast<std::uint8_t>(v);
    return true;
}

// The rest of the line from token `first` on, as one name (single spaces inside are kept as typed); false when it is empty or too long.
bool twin_name(const Tokens& k, std::size_t first, std::string_view& name) {
    if (k.n <= first) return false;
    const char* b = k.t[first].data();
    const char* e = k.t[k.n - 1].data() + k.t[k.n - 1].size();
    name = std::string_view(b, static_cast<std::size_t>(e - b));
    return name.size() <= kTwinNameMax;
}

[[gnu::noinline]] void cmd_twin(Backend& b, const Tokens& k) {
    constexpr const char* kUsage = kUsageTwin;
    constexpr const char* kInlineUsage = K2_P("usage: twin learn inline confirm [spoof lib|builtin <n>] [dry] [name]");
    if (k.n < 2) return err(b, kUsage);
    const std::string_view s = k.t[1];
    TwinCmd c;
    struct Simple { const char* word; TwinOp op; };
    static constexpr Simple kSimple[] = {{"list", TwinOp::List}, {"status", TwinOp::Status}, {"cancel", TwinOp::Cancel}}; // k2-plain: typed words
    for (const Simple& sp : kSimple) {
        if (same(s, sp.word) && k.n == 2) { c.op = sp.op; return done(b, b.twin(c)); }
    }
    if (same(s, "predict")) {
        c.op = TwinOp::Predict;
        if (k.n == 2 || (k.n == 3 && same(k.t[2], "all"))) c.all = true;
        else if (k.n != 3 || !twin_seq(k.t[2], c.seq)) return err(b, K2_P("usage: twin predict [1..12|all]"));
        return done(b, b.twin(c));
    }
    if (same(s, "run")) {
        c.op = TwinOp::Run;
        std::size_t i = 2;
        if (k.n > i && same(k.t[i], "all")) { c.all = true; i++; }
        else if (k.n > i && !same(k.t[i], "confirm")) {
            if (!twin_seq(k.t[i], c.seq)) return err(b, K2_P("usage: twin run [1..12|all] confirm"));
            i++;
        } else c.all = true;
        if (k.n == i) return err(b, K2_P("a live run negotiates with the charger and needs a trailing confirm"));
        if (k.n != i + 1 || !same(k.t[i], "confirm")) return err(b, K2_P("usage: twin run [1..12|all] confirm"));
        c.confirm = true;
        return done(b, b.twin(c));
    }
    if (same(s, "learn")) {
        if (k.n < 3) return err(b, kUsage);
        std::size_t i = 3;
        if (same(k.t[2], "identify")) c.op = TwinOp::Learn;
        else if (same(k.t[2], "sniff")) c.op = TwinOp::LearnSniff;
        else if (same(k.t[2], "inline")) {
            c.op = TwinOp::LearnInline;
            if (k.n == i || !same(k.t[i], "confirm"))
                return err(b, K2_P("an inline interrogation hard-resets the link twice: twin learn inline confirm [dry] [name]"));
            c.confirm = true;
            i++;
            if (k.n > i && same(k.t[i], "spoof")) {
                std::uint32_t id;
                if (k.n < i + 3 || !number(k.t[i + 2], id) || id > 0xFFFFu || (same(k.t[i + 1], "lib") && id == 0))
                    return err(b, kInlineUsage);
                if (same(k.t[i + 1], "lib")) c.spoof_kind = 1;
                else if (!same(k.t[i + 1], "builtin")) return err(b, kInlineUsage);
                c.spoof = true;
                c.spoof_id = static_cast<std::uint16_t>(id);
                i += 3;
            }
        } else return err(b, K2_P("usage: twin learn identify|sniff|inline [confirm] [dry] [name]"));
        if (k.n > i && same(k.t[i], "dry")) { c.dry = true; i++; }
        if (k.n > i && !twin_name(k, i, c.name)) return err(b, K2_P("name is at most 24 characters"));
        return done(b, b.twin(c));
    }
    if (same(s, "rename")) {
        c.op = TwinOp::Rename;
        if (k.n < 4 || !twin_seq(k.t[2], c.seq)) return err(b, K2_P("usage: twin rename 1..12 <name>"));
        if (!twin_name(k, 3, c.name)) return err(b, K2_P("name is at most 24 characters"));
        return done(b, b.twin(c));
    }
    if (same(s, "delete")) {
        c.op = TwinOp::Delete;
        if (k.n < 3 || !twin_seq(k.t[2], c.seq) || k.n > 4) return err(b, K2_P("usage: twin delete 1..12 confirm"));
        if (k.n == 3) return err(b, K2_P("a delete needs a trailing confirm"));
        if (!same(k.t[3], "confirm")) return err(b, K2_P("usage: twin delete 1..12 confirm"));
        c.confirm = true;
        return done(b, b.twin(c));
    }
    err(b, kUsage);
}

constexpr const char* kUsageTerm = K2_P("usage: term [echo|raw]");
constexpr const char* kUsageWatch = K2_P("usage: watch [1..60 s] <read-only command>");
constexpr const char* kErase = "\r\x1b[K"; // k2-plain: VT100 control

enum : std::uint8_t { kConfirm = 1, kDrives = 2, kProgram = 4, kReadOnly = 8, kStreams = 16 };   // kStreams: a program in echo mode
enum Prog : std::uint8_t { kNone, kWatch, kTop, kTail, kStream };
constexpr std::uint32_t kTopMs = 250;

// Prefix match, the typed word folded to lower case.
bool starts(std::string_view c, std::string_view w) {
    if (w.size() > c.size()) return false;
    for (std::size_t i = 0; i < w.size(); i++) if (lower(w[i]) != c[i]) return false;
    return true;
}

// The family of a lab id ("accp" of "accp.read") and its verb ("read", empty for a verb-less entry like "qc2").
std::string_view lab_family(lab::Id id) {
    const std::string_view n = lab::name(id);
    return n.substr(0, n.find('.'));
}
std::string_view lab_verb(lab::Id id) {
    const std::string_view n = lab::name(id);
    const std::size_t d = n.find('.');
    return d == std::string_view::npos ? std::string_view{} : n.substr(d + 1);
}

// "ESC [ n x": cursor n columns left (D) or right (C).
[[gnu::noinline]] void cursor(Backend& b, std::size_t n, char dir) {
    if (n == 0) return;
    char s[8] = {'\x1b', '['};
    std::size_t i = 2;
    if (n >= 100) s[i++] = static_cast<char>('0' + n / 100);
    if (n >= 10) s[i++] = static_cast<char>('0' + n / 10 % 10);
    s[i++] = static_cast<char>('0' + n % 10);
    s[i++] = dir;
    b.write({s, i});
}

}  // namespace

struct Impl {
    using Fn = void (*)(Shell&, const Tokens&);
    struct Entry {
        const char* name;      // typed word (plain)
        const char* summary;   // one help line
        const char* usage;     // help <cmd>; also the command's own usage error
        const char* detail;    // more help, or nullptr
        const char* subs;      // second words for Tab (plain, space-separated), or nullptr
        Fn fn;
        std::uint8_t flags;
    };

    static Backend& b(Shell& s) { return s.b_; }

    static void help(Shell& s, const Tokens& k);
    static void term(Shell& s, const Tokens& k);
    static void watch(Shell& s, const Tokens& k);
    static void top(Shell& s, const Tokens& k) {
        if (k.n != 1) return err(s.b_, K2_P("usage: top"));
        s.prog_ = kTop;
        s.first_ = true;
    }
    static void tail(Shell& s, const Tokens& k) {
        if (k.n != 1) return err(s.b_, K2_P("usage: tail"));
        s.b_.log_stream(true);
        s.prog_ = kTail;
    }
    static void lab_cmd(Shell& s, const Tokens& k);
    static void state(Shell& s, const Tokens&) { s.b_.state(); }
    static void stop(Shell& s, const Tokens& k) {
        if (k.n != 1) return err(s.b_, K2_P("usage: stop"));
        done(s.b_, s.b_.stop());
    }
    static void log(Shell& s, const Tokens& k) {
        if (k.n == 2 && (same(k.t[1], "on") || same(k.t[1], "off"))) {
            s.b_.log_stream(same(k.t[1], "on"));
            return done(s.b_, nullptr);
        }
        err(s.b_, K2_P("usage: log on|off"));
    }
    static void noarg(Shell& s, const Tokens& k, const char* usage, const char* (Backend::*fn)()) {
        if (k.n != 1) return err(s.b_, usage);
        if (const char* why = (s.b_.*fn)()) err(s.b_, why);
    }
    static const Entry* find(std::string_view w);
    static bool read_only(const Tokens& k, std::size_t i);
    static void help_lab(Backend& b, std::string_view fam);
    static void help_topic(Backend& b, std::string_view w);
};

namespace {

using Entry = Impl::Entry;

// The command registry: dispatch, help, Tab and the watch rule. Lab families without a row here still run (lab_cmd).
constexpr Entry kCmds[] = {
    {"help", K2_P("this list; help <cmd>, help lab, <cmd> --help"), K2_P("usage: help [cmd|lab|<lab family>]"), nullptr, nullptr, &Impl::help, 0}, // k2-plain: typed word
    {"state", K2_P("V/A, D+/D-, CC, fast-charge, PD (read-only)"), K2_P("usage: state"), nullptr, nullptr, &Impl::state, kReadOnly}, // k2-plain: typed word
    {"diag", K2_P("Black Box diagnosis of the PD session (read-only)"), K2_P("usage: diag"), nullptr, nullptr,
     [](Shell& s, const Tokens& k) { Impl::noarg(s, k, K2_P("usage: diag"), &Backend::diag); }, kReadOnly}, // k2-plain: typed word
    {"mem", K2_P("stacks, static RAM, littlefs and image sizes (read-only)"), K2_P("usage: mem"), nullptr, nullptr,
     [](Shell& s, const Tokens& k) { Impl::noarg(s, k, K2_P("usage: mem"), &Backend::memory); }, kReadOnly}, // k2-plain: typed word
    {"selftest", K2_P("math/FPU/CPU selftest and cycle benchmark"), K2_P("usage: selftest"), nullptr, nullptr, // k2-plain: typed word
     [](Shell& s, const Tokens& k) { Impl::noarg(s, k, K2_P("usage: selftest"), &Backend::selftest); }, 0},
    {"log", K2_P("stream the chip log here"), K2_P("usage: log on|off"), nullptr, "on off", &Impl::log, 0}, // k2-plain: typed words
    {"dp", K2_P("raw D+ drive (0.6 and 3.3 need confirm)"), kUsageDrive, nullptr, "hiz 0 0.6 3.3", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_drive(Impl::b(s), k, true); }, kConfirm | kDrives},
    {"dm", K2_P("raw D- drive (0.6 and 3.3 need confirm)"), kUsageDrive, nullptr, "hiz 0 0.6 3.3", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_drive(Impl::b(s), k, false); }, kConfirm | kDrives},
    {"cc", K2_P("open the CC lines (1..1000 ms); lab rp/rd"), kUsageCc, nullptr, "open", &Impl::lab_cmd, 0}, // k2-plain: typed word
    {"pd", K2_P("legacy-only, hard reset, rescan; lab PD verbs"), kUsagePd, nullptr, "silent reset rescan", &Impl::lab_cmd, kConfirm}, // k2-plain: typed words
    {"fc", K2_P("fast-charge trigger / reset / VOOC monitor"), kUsageFc,
     K2_P("protocols: qc2 qc3 qc3+ afc fcp scp vooc svooc svooc65 ufcs vivo\r\nfc vooc [on|off]: inline VOOC monitor (passive)"),
     "trigger reset vooc", [](Shell& s, const Tokens& k) { cmd_fc(Impl::b(s), k); }, kConfirm | kDrives}, // k2-plain: typed words
    {"stop", K2_P("cancel test, stop FC, PD to 5 V, disarm spoof"), K2_P("usage: stop"), nullptr, nullptr, &Impl::stop, 0}, // k2-plain: typed word
    {"sniff", K2_P("passive D+/D- edge stream (tools/sniff_stream.py)"), kUsageSniff, nullptr, "stream stop synth", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_sniff(Impl::b(s), k); }, kDrives | kProgram | kStreams},
    {"trace", K2_P("PD black box records as binary frames"), kUsageTrace, nullptr, "stream stop", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_trace(Impl::b(s), k); }, kProgram | kStreams},
    {"stream", K2_P("log, trace, power, run as one binary stream"), kUsageStream, nullptr, "on off", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_stream(Impl::b(s), k); }, kProgram | kStreams},
    {"twin", K2_P("device twins (docs/DEVICE_TWIN.md)"), kUsageTwin, nullptr, "list predict run status cancel learn rename delete", // k2-plain: typed words
     [](Shell& s, const Tokens& k) { cmd_twin(Impl::b(s), k); }, kConfirm},
    {"ufcs", K2_P("UFCS tuner (RAM), 5 V probe and lab verbs"), nullptr, nullptr, nullptr, &Impl::lab_cmd, kDrives}, // k2-plain: typed word
    {"lcd", K2_P("LCD SPI clock divider (RAM) and paint totals"), nullptr, nullptr, nullptr, &Impl::lab_cmd, 0}, // k2-plain: typed word
#if K2_PDSTRESS
    {"pdstress", K2_P("PD Stress start/status/result/stop"), nullptr, nullptr, nullptr, &Impl::lab_cmd, kConfirm}, // k2-plain: typed word
#endif
    {"term", K2_P("echo and prompt on, or raw for scripts"), kUsageTerm, nullptr, "echo raw", &Impl::term, 0}, // k2-plain: typed words
    {"watch", K2_P("re-run a read-only command every N s"), kUsageWatch, nullptr, nullptr, &Impl::watch, kProgram}, // k2-plain: typed word
    {"top", K2_P("live V, A, W, CC, fc/pd line (Ctrl-C ends)"), K2_P("usage: top"), nullptr, nullptr, &Impl::top, kProgram}, // k2-plain: typed word
    {"tail", K2_P("the chip log until Ctrl-C"), K2_P("usage: tail"), nullptr, nullptr, &Impl::tail, kProgram}, // k2-plain: typed word
};

[[gnu::noinline]] void pad(Backend& b, std::size_t used, std::size_t col) {
    while (used++ < col) b.write(" ");
}

}  // namespace

const Impl::Entry* Impl::find(std::string_view w) {
    for (const Entry& e : kCmds) if (same(w, e.name)) return &e;
    return nullptr;
}

// Lab families with their verbs: one family (fam) or all of them (empty), one line each.
void Impl::help_lab(Backend& b, std::string_view fam) {
    std::string_view prev;
    for (int i = 0; i < static_cast<int>(lab::Id::Count); i++) {
        const auto id = static_cast<lab::Id>(i);
        const std::string_view f = lab_family(id), v = lab_verb(id);
        if (!fam.empty() && !same(fam, f)) continue;
        if (f != prev) {
            if (!prev.empty()) b.write("\r\n");
            b.write(f);
            b.write(":");
            prev = f;
        }
        if (!v.empty()) { b.write(" "); b.write(v); }
    }
    if (!prev.empty()) emit(b, K2_P("\r\nsee docs/PROTOCOL_LAB.md\r\n"));
}

void Impl::help(Shell& s, const Tokens& k) {
    Backend& b = s.b_;
    if (k.n == 1) {
        for (const Entry& e : kCmds) {
            b.write(e.name);
            pad(b, std::strlen(e.name), 10);
            emit(b, e.summary);
            b.write("\r\n");
        }
        b.write("lab:"); // k2-plain: help label
        std::string_view prev;
        for (int i = 0; i < static_cast<int>(lab::Id::Count); i++) {
            const std::string_view f = lab_family(static_cast<lab::Id>(i));
            if (f != prev && !find(f)) { b.write(" "); b.write(f); }
            prev = f;
        }
        emit(b, K2_P("\r\n          (help lab, help <family>)\r\nabove 5 V needs a trailing confirm; closing the port returns to 5 V\r\n"));
        return;
    }
    if (k.n != 2) return err(b, K2_P("usage: help [cmd|lab|<lab family>]"));
    help_topic(b, k.t[1]);
}

void Impl::help_topic(Backend& b, std::string_view w) {
    if (same(w, "lab")) return help_lab(b, {});
    const Entry* e = find(w);
    if (!e && !lab::is_family(w)) return err(b, K2_P("no such command (help)"));
    if (e) {
        if (e->usage) { emit(b, e->usage); b.write("\r\n"); }
        else { emit(b, e->summary); b.write("\r\n"); }
        if (e->detail) { emit(b, e->detail); b.write("\r\n"); }
    }
    if (lab::is_family(w)) help_lab(b, w);
}

void Impl::term(Shell& s, const Tokens& k) {
    if (k.n == 1 || (k.n == 2 && same(k.t[1], "echo"))) s.echo_ = true;
    else if (k.n == 2 && same(k.t[1], "raw")) s.echo_ = false;
    else return err(s.b_, kUsageTerm);
    done(s.b_, nullptr);
}

// Read-only commands only: what watch may repeat (nothing that arms, drives or changes state).
bool Impl::read_only(const Tokens& k, std::size_t i) {
    const Entry* e = find(k.t[i]);
    if (!e) return false;
    if (e->flags & kReadOnly) return true;
    const std::size_t n = k.n - i;
    if (same(k.t[i], "fc")) return n == 2 && same(k.t[i + 1], "vooc");
    if (same(k.t[i], "twin")) return n >= 2 && (same(k.t[i + 1], "status") || same(k.t[i + 1], "list") || same(k.t[i + 1], "predict"));
    return false;
}

// The watched command is kept in the line buffer: keys are ignored while a program runs.
void Impl::watch(Shell& s, const Tokens& k) {
    std::size_t i = 1;
    std::uint32_t secs = 1;
    if (k.n > 2 && number(k.t[1], secs)) {
        if (secs < 1 || secs > 60) return err(s.b_, kUsageWatch);
        i = 2;
    }
    if (k.n <= i) return err(s.b_, kUsageWatch);
    if (!read_only(k, i)) return err(s.b_, K2_P("watch runs read-only commands only (state, mem, diag, fc vooc, twin status)"));
    const char* from = k.t[i].data();
    const std::size_t n = static_cast<std::size_t>(k.t[k.n - 1].data() + k.t[k.n - 1].size() - from);
    std::memmove(s.buf_.data(), from, n);
    s.len_ = static_cast<std::uint8_t>(n);
    s.cur_ = 0;
    s.period_s_ = static_cast<std::uint8_t>(secs);
    s.prog_ = kWatch;
    s.first_ = true;
}

void Impl::lab_cmd(Shell& s, const Tokens& k) {
    Backend& b = s.b_;
    const std::string_view c = k.t[0];
    const bool legacy_cc = same(c, "cc") && k.n > 1 && same(k.t[1], "open");
    const bool legacy_pd = same(c, "pd") && k.n > 1 && (same(k.t[1], "silent") || same(k.t[1], "reset") || same(k.t[1], "rescan"));
    if (legacy_cc) return cmd_cc(b, k);
    if (legacy_pd) return cmd_pd(b, k);
    lab::Cmd cmd;
    if (const char* why = lab::parse(k.t.data(), k.n, cmd)) return err(b, why);
    if (lab::drives_lines(cmd.id) && locked(b)) return;
    done(b, b.lab(cmd));
}

namespace {
// Marks the shell as the writer for one call, so its own text never counts as foreign output.
struct Writing {
    bool& f;
    bool was;
    explicit Writing(bool& flag) : f(flag), was(flag) { f = true; }
    ~Writing() { f = was; }
};
}  // namespace

void Shell::execute(std::string_view line) {
    Writing w(in_);
    const Tokens k = split(line);
    if (k.n == 0) return;
    if (k.overflow) return err(b_, K2_P("too many arguments"));
    if (k.n == 2 && same(k.t[1], "--help") && (Impl::find(k.t[0]) || lab::is_family(k.t[0]))) return Impl::help_topic(b_, k.t[0]);
    const Impl::Entry* e = Impl::find(k.t[0]);
    if (!e) {
        if (lab::is_family(k.t[0])) return Impl::lab_cmd(*this, k);
        return err(b_, K2_P("unknown command (help)"));
    }
    e->fn(*this, k);
    // A stream started in echo mode is a foreground program: Ctrl-C is its own stop.
    if ((e->flags & kStreams) && echo_ && prog_ == kNone && b_.streaming()) {
        prog_ = kStream;
        sniff_ = same(k.t[0], "sniff");
    }
}

[[gnu::noinline]] void Shell::open() {
    Writing w(in_);
    echo_ = true;
    prog_ = kNone;
    len_ = cur_ = 0;
    hist_pos_ = 0;
    esc_ = 0;
    overflow_ = false;
    dirty_ = false;
    emit(b_, K2_P("open-k2 shell, 'help' lists the commands\r\n"));
    prompt();
}

void Shell::close() {
    prog_ = kNone;
    echo_ = false;
    dirty_ = false;
    len_ = cur_ = 0;
}

void Shell::prompt() { b_.write("k2> "); } // k2-plain: prompt

// Prompt, the whole line, then the cursor back to its place.
void Shell::refresh() {
    b_.write("\r");
    prompt();
    b_.write({buf_.data(), len_});
    b_.write(kErase + 1);
    cursor(b_, len_ - cur_, 'D');
}

[[gnu::noinline]] void Shell::poll(std::uint32_t now) {
    Writing w(in_);
    if (prog_ == kWatch || prog_ == kTop) {
        if (first_ || static_cast<std::int32_t>(now - next_ms_) >= 0) {
            first_ = false;
            if (prog_ == kTop) {
                next_ms_ = now + kTopMs;
                b_.write("\r");
                b_.top_line();
                b_.write(kErase + 1);
            } else {
                next_ms_ = now + period_s_ * 1000u;
                b_.write("\x1b[H\x1b[2J"); // k2-plain: VT100 control
                emit(b_, K2_P("every "));
                const char d[3] = {static_cast<char>('0' + period_s_ / 10), static_cast<char>('0' + period_s_ % 10), 0};
                b_.write(period_s_ >= 10 ? std::string_view(d, 2) : std::string_view(d + 1, 1));
                emit(b_, K2_P(" s: "));
                b_.write({buf_.data(), len_});
                emit(b_, K2_P("   (Ctrl-C ends)\r\n"));
                execute({buf_.data(), len_});
            }
        }
    } else if (prog_ == kStream && !b_.streaming()) {
        prog_ = kNone;
        len_ = cur_ = 0;
        if (echo_) prompt();
    }
    if (dirty_) {
        dirty_ = false;
        if (echo_ && prog_ == kNone) refresh();
    }
}

void Shell::stop_program() {
    if (prog_ == kTail) b_.log_stream(false);
    else if (prog_ == kStream) sniff_ ? (void)b_.sniff(0, 0) : (void)b_.stream(0, 0, false);
    prog_ = kNone;
    len_ = cur_ = 0;
    b_.write("^C\r\n"); // k2-plain: terminal echo
    if (echo_) prompt();
}

[[gnu::noinline]] void Shell::feed(char c) {
    Writing w(in_);
    if (prog_ != kNone) {
        if (c == 0x03) stop_program();
        return;
    }
    if (!echo_) return feed_raw(c);
    key(c);
}

[[gnu::noinline]] void Shell::feed_raw(char c) {
    const bool after_cr = last_cr_;
    last_cr_ = c == '\r';
    if (c == '\n' && after_cr) return;   // second half of CR LF
    if (c == '\r' || c == '\n') {
        const std::size_t n = len_;
        const bool over = overflow_;
        len_ = 0;
        overflow_ = false;
        esc_ = 0;
        if (over) err(b_, K2_P("line too long"));
        else execute({buf_.data(), n});
        if (echo_ && prog_ == kNone) prompt();   // \`term\` switched echo on
        return;
    }
    // Terminal keys (arrows, Delete, F-keys) are discarded whole: ESC [ params final, ESC O x, ESC x.
    if (esc_ != 0) {
        const auto u = static_cast<unsigned char>(c);
        if (esc_ == 1) esc_ = c == '[' ? 2 : c == 'O' ? 3 : 0;
        else if (esc_ == 3 || u < 0x20 || u > 0x3F) esc_ = 0;
        return;
    }
    if (c == 0x1B) { esc_ = 1; return; }
    if (c == '\b' || c == 0x7F) {
        if (len_ > 0 && !overflow_) len_--;
        return;
    }
    if (c < ' ') return;
    if (len_ == buf_.size()) overflow_ = true;
    else if (!overflow_) buf_[len_++] = c;
}

[[gnu::noinline]] void Shell::key(char c) {
    const bool after_cr = last_cr_;
    last_cr_ = c == '\r';
    if (c == '\n' && after_cr) return;
    if (esc_ != 0) {
        const auto u = static_cast<unsigned char>(c);
        if (esc_ == 1) {
            esc_ = c == '[' ? 2 : c == 'O' ? 3 : 0;
            esc_n_ = 0;
        } else if (esc_ == 3) {
            esc_ = 0;
            key_final(c, 0);
        } else if (c >= '0' && c <= '9') {
            if (esc_n_ < 100) esc_n_ = static_cast<std::uint8_t>(esc_n_ * 10 + (c - '0'));
        } else if (u < 0x20 || u > 0x3F) {
            esc_ = 0;
            if (u >= 0x40 && u <= 0x7E) key_final(c, esc_n_);
        }
        return;
    }
    switch (c) {
    case '\r': case '\n': return enter();
    case 0x1B: esc_ = 1; return;
    case 0x03:   // Ctrl-C
        b_.write("^C\r\n"); // k2-plain: terminal echo
        len_ = cur_ = 0;
        hist_pos_ = 0;
        return prompt();
    case 0x01: return move_to(0);
    case 0x05: return move_to(len_);
    case 0x02: return move_to(cur_ ? cur_ - 1u : 0u);
    case 0x06: return move_to(cur_ < len_ ? cur_ + 1u : cur_);
    case '\b': case 0x7F: return cur_ ? erase(cur_ - 1u, cur_) : void();
    case 0x15: return erase(0, cur_);      // Ctrl-U
    case 0x0B: return erase(cur_, len_);   // Ctrl-K
    case 0x17: {                           // Ctrl-W: the word left of the cursor and the spaces after it
        std::size_t p = cur_;
        while (p && buf_[p - 1] == ' ') p--;
        while (p && buf_[p - 1] != ' ') p--;
        return erase(p, cur_);
    }
    case 0x0C:   // Ctrl-L
        b_.write("\x1b[H\x1b[2J"); // k2-plain: VT100 control
        return refresh();
    case '\t': return complete();
    default: break;
    }
    if (c < ' ') return;
    insert({&c, 1});
}

void Shell::key_final(char c, unsigned n) {
    switch (c) {
    case 'A': return history_step(true);
    case 'B': return history_step(false);
    case 'C': return move_to(cur_ < len_ ? cur_ + 1u : cur_);
    case 'D': return move_to(cur_ ? cur_ - 1u : 0u);
    case 'H': return move_to(0);
    case 'F': return move_to(len_);
    case '~':
        if (n == 1 || n == 7) return move_to(0);
        if (n == 4 || n == 8) return move_to(len_);
        if (n == 3 && cur_ < len_) return erase(cur_, cur_ + 1u);
        return;
    default: return;
    }
}

void Shell::enter() {
    b_.write("\r\n");
    const std::size_t n = len_;
    history_add({buf_.data(), n});
    hist_pos_ = 0;
    len_ = cur_ = 0;
    execute({buf_.data(), n});
    if (echo_ && prog_ == kNone) prompt();
}

// Inserts at the cursor; a full line refuses with the bell.
void Shell::insert(std::string_view s) {
    const bool at_end = cur_ == len_;
    std::size_t n = 0;
    for (char c : s) {
        if (len_ == kLineMax) break;
        std::memmove(buf_.data() + cur_ + 1, buf_.data() + cur_, len_ - cur_);
        buf_[cur_++] = c;
        len_++;
        n++;
    }
    if (at_end) b_.write(s.substr(0, n));
    else if (n) refresh();
    if (n < s.size()) b_.write("\x07"); // k2-plain: bell
}

void Shell::erase(std::size_t from, std::size_t to) {
    if (from >= to) return;
    std::memmove(buf_.data() + from, buf_.data() + to, len_ - to);
    len_ = static_cast<std::uint8_t>(len_ - (to - from));
    cur_ = static_cast<std::uint8_t>(from);
    refresh();
}

void Shell::move_to(std::size_t p) {
    if (p < cur_) cursor(b_, cur_ - p, 'D');
    else cursor(b_, p - cur_, 'C');
    cur_ = static_cast<std::uint8_t>(p);
}

void Shell::history_add(std::string_view s) {
    std::size_t a = 0;
    while (a < s.size() && is_space(s[a])) a++;
    if (a == s.size() || s.size() + 1 > hist_.size()) return;
    std::string_view last;
    if (history_get(1, last) && last == s) return;
    while (hist_len_ + s.size() + 1 > hist_.size()) {   // drop the oldest line
        std::size_t e = 0;
        while (hist_[e] != '\0') e++;
        e++;
        std::memmove(hist_.data(), hist_.data() + e, hist_len_ - e);
        hist_len_ = static_cast<std::uint16_t>(hist_len_ - e);
    }
    std::memcpy(hist_.data() + hist_len_, s.data(), s.size());
    hist_len_ = static_cast<std::uint16_t>(hist_len_ + s.size());
    hist_[hist_len_++] = '\0';
}

// The k-th newest line (1 = newest).
bool Shell::history_get(unsigned k, std::string_view& out) const {
    std::size_t end = hist_len_;
    for (unsigned i = 0; i < k; i++) {
        if (end == 0) return false;
        const std::size_t e = end - 1;
        std::size_t s = e;
        while (s > 0 && hist_[s - 1] != '\0') s--;
        out = {hist_.data() + s, e - s};
        end = s;
    }
    return k > 0;
}

void Shell::history_step(bool up) {
    std::string_view h;
    const unsigned want = up ? hist_pos_ + 1u : hist_pos_ - 1u;
    if (up ? !history_get(want, h) : hist_pos_ == 0 || (want && !history_get(want, h))) { b_.write("\x07"); return; } // k2-plain: bell
    hist_pos_ = static_cast<std::uint8_t>(want);
    if (want) std::memcpy(buf_.data(), h.data(), h.size());
    len_ = cur_ = static_cast<std::uint8_t>(want ? h.size() : 0);
    refresh();
}

namespace {
// Every Tab candidate for the word under the cursor: command names and lab families for the first word; for the second, the
// row's fixed subcommand words or the lab family's verbs.
using Visit = void (*)(void*, std::string_view);
[[gnu::noinline]] void each_candidate(std::string_view first, bool is_first, Visit visit, void* ctx) {
    auto f = [&](std::string_view c) { visit(ctx, c); };
    if (is_first) {
        for (const Entry& e : kCmds) f(std::string_view(e.name));
        std::string_view prev;
        for (int i = 0; i < static_cast<int>(lab::Id::Count); i++) {
            const std::string_view fam = lab_family(static_cast<lab::Id>(i));
            if (fam != prev && !Impl::find(fam)) f(fam);
            prev = fam;
        }
        return;
    }
    if (const Entry* e = Impl::find(first); e && e->subs) {
        std::string_view s(e->subs);
        while (!s.empty()) {
            const std::size_t sp = s.find(' ');
            f(s.substr(0, sp));
            s = sp == std::string_view::npos ? std::string_view{} : s.substr(sp + 1);
        }
    }
    if (lab::is_family(first)) {
        for (int i = 0; i < static_cast<int>(lab::Id::Count); i++) {
            const auto id = static_cast<lab::Id>(i);
            if (same(first, lab_family(id)) && !lab_verb(id).empty()) f(lab_verb(id));
        }
    }
}
}  // namespace

[[gnu::noinline]] void Shell::complete() {
    std::size_t ws = cur_;
    while (ws && buf_[ws - 1] != ' ') ws--;
    const std::string_view before(buf_.data(), ws), word(buf_.data() + ws, cur_ - ws);
    const Tokens k = split(before);
    if (k.n > 1) { b_.write("\x07"); return; } // k2-plain: bell
    const std::string_view first = k.n ? k.t[0] : std::string_view{};
    struct Match {
        Backend& b;
        std::string_view word, hit;
        std::size_t common = 0;
        unsigned n = 0;
        bool list = false;
    } m{b_, word, {}};
    const Visit visit = [](void* p, std::string_view c) {
        Match& m = *static_cast<Match*>(p);
        if (!starts(c, m.word)) return;
        if (m.list) { m.b.write(c); m.b.write("  "); return; }
        if (m.n++ == 0) { m.hit = c; m.common = c.size(); return; }
        std::size_t i = 0;
        while (i < m.common && i < c.size() && c[i] == m.hit[i]) i++;
        m.common = i;
    };
    each_candidate(first, k.n == 0, visit, &m);
    const std::string_view hit = m.hit;
    const std::size_t common = m.common, n = m.n;
    if (n == 0) { b_.write("\x07"); return; } // k2-plain: bell
    if (n == 1) {
        insert(hit.substr(word.size()));
        insert(" ");
        return;
    }
    if (common > word.size()) return insert(hit.substr(word.size(), common - word.size()));
    b_.write("\r\n");
    m.list = true;
    each_candidate(first, k.n == 0, visit, &m);
    b_.write("\r\n");
    refresh();
}

}  // namespace k2::shell
