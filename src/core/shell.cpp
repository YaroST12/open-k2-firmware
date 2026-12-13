// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Debug shell line parser, see k2/core/shell.hpp.
#include "k2/core/shell.hpp"
#include "k2/core/build_config.h"
#include "k2/core/strpack.hpp"

namespace k2::shell {
namespace {

constexpr std::size_t kMaxTokens = 12;

#if K2_PDSTRESS
#define K2_SHELL_HELP_PDSTRESS \
    "pdstress start [--mask m --cycles pct --pace 0..2 --max-s s --max-trans n] confirm | status | result [off] | stop   PD Stress, docs/features/PD_SPEC_CHECK.md\r\n" // k2-plain: concatenated into the packed kHelp
#else
#define K2_SHELL_HELP_PDSTRESS ""
#endif

constexpr const char* kHelp = K2_P(
    "state                       V/A, D+/D-, CC, fast-charge, PD\r\n"
    "diag                        Black Box diagnosis of the PD session (read-only)\r\n"
    "mem                         stacks (now, low-water), static RAM, littlefs and image sizes (read-only)\r\n"
    "selftest                    math/FPU/CPU selftest and cycle benchmark (read-only)\r\n"
    "log on|off                  stream the chip log here\r\n"
    "dp|dm hiz|0|0.6|3.3         raw D+/D- drive (0.6 and 3.3 need confirm)\r\n"
    "cc open <ms>                open the CC lines (1..1000 ms)\r\n"
    "pd silent <s>               legacy only, no PD answers (1..600 s)\r\n"
    "pd reset | pd rescan        PD hard reset / CC rescan\r\n"
    "fc trigger <proto> <mV> [confirm]   qc2 qc3 qc3+ afc fcp scp vooc svooc svooc65 ufcs vivo\r\n"
    "fc reset                    back to 5 V, passive idle\r\n"
    "fc vooc [on|off]            inline VOOC monitor summary (passive, raw words; on/off RAM only)\r\n"
    "stop                        cancel test, stop FC, release PD to 5 V, disarm spoof (no confirm)\r\n"
    "sniff stream | sniff stop  passive D+/D- edge stream (binary frames, tools/sniff_stream.py)\r\n"
    "trace stream [all] | trace stop   PD black box records as binary frames (tools/pd_trace.py stream)\r\n"
    "stream on [log|trace|power[=Hz]|run|all] [old] | stream off   everything, one binary stream (tools/k2_stream.py)\r\n"
    "lab: accp|qc2|qc3|qc3+|afc|fcp|scp|vooc|ufcs|vivo|dpdm|vbus|cc rp|rd|pd caps|request|... see docs/dev/PROTOCOL_LAB.md\r\n"
    "ufcs show|set <field> <v>|reset|probe|result   UFCS frame/timing tuner (RAM) and the 5 V probe, no confirm\r\n"
    "lcd show | lcd spi <2|4|8>    LCD SPI clock divider (RAM only, /4 = 30 MHz at boot, /2 = 60 MHz visual check) and paint totals, no confirm\r\n"
    "twin list|predict [n]|status|cancel|learn identify|sniff [dry] [name]|rename n name   device twins (docs/features/DEVICE_TWIN.md)\r\n"
    "twin run [n|all] confirm | twin delete n confirm   the live proof negotiates with the charger as the twin\r\n"
    K2_SHELL_HELP_PDSTRESS
    "above 5 V needs a trailing confirm; closing the port returns to 5 V\r\n");
#undef K2_SHELL_HELP_PDSTRESS

constexpr std::array<const char*, static_cast<std::size_t>(fc::Proto::Count)> kProtos = {
    "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"}; // k2-plain: typed protocol words

bool is_space(char c) { return c == ' ' || c == '\t'; }

char lower(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c + 32) : c; }

// b is a NUL-terminated lower-case word: no string_view (and no strlen) at the many call sites.
[[gnu::noinline]] bool same(std::string_view a, const char* b) {
    for (const char c : a) if (*b == '\0' || lower(c) != *b++) return false;
    return *b == '\0';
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
    write_text(s, [](void* c, std::string_view v) { static_cast<Backend*>(c)->write(v); }, &b);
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
    if (k.n < 2) return err(b, K2_P("usage: dp|dm hiz|0|0.6|3.3"));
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
        return err(b, K2_P("usage: cc open <1..1000 ms>"));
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
    err(b, K2_P("usage: pd silent <s> | reset | rescan"));
}

[[gnu::noinline]] void cmd_fc(Backend& b, const Tokens& k) {
    // --json: the lab client's flag on every line (no output to format: ok or err either way)
    if (k.n >= 2 && same(k.t[1], "reset") && (k.n == 2 || (k.n == 3 && same(k.t[2], "--json")))) return done(b, b.fc_reset());
    if (k.n >= 2 && same(k.t[1], "vooc")) {
        if (k.n == 2) return done(b, b.vooc_monitor(2));
        if (k.n == 3 && same(k.t[2], "on")) return locked(b) ? void() : done(b, b.vooc_monitor(1));
        if (k.n == 3 && same(k.t[2], "off")) return locked(b) ? void() : done(b, b.vooc_monitor(0));
        return err(b, K2_P("usage: fc vooc [on|off]"));
    }
    if (k.n < 4 || !same(k.t[1], "trigger")) return err(b, K2_P("usage: fc trigger <proto> <mV> [confirm] | fc reset"));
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
    err(b, K2_P("usage: sniff stream | sniff stop | sniff synth <1..100000 edges/s>"));
}

[[gnu::noinline]] void cmd_trace(Backend& b, const Tokens& k) {
    if (k.n == 2 && same(k.t[1], "stream")) return done(b, b.trace(1));
    if (k.n == 3 && same(k.t[1], "stream") && same(k.t[2], "all")) return done(b, b.trace(2));
    if (k.n == 2 && same(k.t[1], "stop")) return done(b, b.trace(0));
    err(b, K2_P("usage: trace stream [all] | trace stop"));
}

// stream on [log|trace|power[=Hz]|run|all ...] [old] | stream off. Kind bits match k2::dbg::Mask. `all power=50` is fine
// (every kind, power at 50 Hz); naming one kind twice is a typo.
[[gnu::noinline]] void cmd_stream(Backend& b, const Tokens& k) {
    constexpr const char* kUsage = K2_P("usage: stream on [log|trace|power[=1..100 Hz]|run|all] [old] | stream off");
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
    constexpr const char* kUsage = K2_P(
        "usage: twin list | predict [n|all] | run [n|all] confirm | status | cancel | learn identify|sniff [dry] [name] | "
        "learn inline confirm [spoof lib|builtin n] [dry] [name] | rename n name | delete n confirm");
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

}  // namespace

[[gnu::noinline]] void write_text(std::string_view s, void (*out)(void* ctx, std::string_view), void* ctx) {
    if (!strpack::is_packed(s)) return out(ctx, s);
    strpack::Reader r(s.data());
    char buf[64];
    std::size_t n = 0;
    for (int ch; (ch = r.next()) >= 0;) {
        buf[n++] = static_cast<char>(ch);
        if (n == sizeof(buf)) { out(ctx, {buf, n}); n = 0; }
    }
    if (n) out(ctx, {buf, n});
}

void Shell::execute(std::string_view line) {
    const Tokens k = split(line);
    if (k.n == 0) return;
    if (k.overflow) return err(b_, K2_P("too many arguments"));
    const std::string_view c = k.t[0];
    if (same(c, "help")) return emit(b_, kHelp);
    if (same(c, "state")) return b_.state();
    if (same(c, "stop")) {
        if (k.n != 1) return err(b_, K2_P("usage: stop"));
        return done(b_, b_.stop());
    }
    if (same(c, "log")) {
        if (k.n == 2 && (same(k.t[1], "on") || same(k.t[1], "off"))) {
            b_.log_stream(same(k.t[1], "on"));
            return done(b_, nullptr);
        }
        return err(b_, K2_P("usage: log on|off"));
    }
    if (same(c, "dp")) return cmd_drive(b_, k, true);
    if (same(c, "dm")) return cmd_drive(b_, k, false);
    const bool legacy_cc = same(c, "cc") && k.n > 1 && same(k.t[1], "open");
    const bool legacy_pd = same(c, "pd") && k.n > 1 && (same(k.t[1], "silent") || same(k.t[1], "reset") || same(k.t[1], "rescan"));
    if (legacy_cc) return cmd_cc(b_, k);
    if (legacy_pd) return cmd_pd(b_, k);
    if (lab::is_family(c)) {
        if constexpr (!K2_LAB) return err(b_, K2_P("needs a K2_LAB=1 build"));   // a K2_SELFTEST=1 image: the parser, no lab
        lab::Cmd cmd;
        if (const char* why = lab::parse(k.t.data(), k.n, cmd)) return err(b_, why);
        if (lab::drives_lines(cmd.id) && locked(b_)) return;
        return done(b_, b_.lab(cmd));
    }
    struct CmdEntry { const char* name; void (*fn)(Backend&, const Tokens&); };
    static constexpr CmdEntry kCmds[] = {
        {"fc", cmd_fc}, {"sniff", cmd_sniff}, {"trace", cmd_trace}, {"stream", cmd_stream}, {"twin", cmd_twin}, // k2-plain: typed command words
    };
    for (const CmdEntry& ce : kCmds) if (same(c, ce.name)) return ce.fn(b_, k);
    struct NoArg { const char* name; const char* usage; const char* (Backend::*fn)(); };
    static constexpr NoArg kNoArg[] = {
        {"diag", K2_P("usage: diag"), &Backend::diag},
        {"mem", K2_P("usage: mem"), &Backend::memory},
        {"selftest", K2_P("usage: selftest"), &Backend::selftest},   // k2-plain: typed command word
    };
    for (const NoArg& na : kNoArg) {
        if (same(c, na.name)) {
            if (k.n != 1) return err(b_, na.usage);
            if (const char* why = (b_.*(na.fn))()) err(b_, why);
            return;
        }
    }
    err(b_, K2_P("unknown command (help)"));
}

[[gnu::noinline]] void Shell::feed(char c) {
    const bool after_cr = last_cr_;
    last_cr_ = c == '\r';
    if (c == '\n' && after_cr) return;   // second half of CR LF
    if (c == '\r' || c == '\n') {
        if (overflow_) err(b_, K2_P("line too long"));
        else execute({buf_.data(), len_});
        len_ = 0;
        overflow_ = false;
        esc_ = 0;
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

}  // namespace k2::shell
