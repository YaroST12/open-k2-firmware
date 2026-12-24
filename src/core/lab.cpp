// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Protocol lab grammar, see k2/core/lab.hpp. One table row per command: family, verb, id, the positional
// kinds and the rule that decides whether the command needs `confirm`.
#include <array>
#include <cstddef>
#include <iterator>

#include "k2/core/lab.hpp"
#include "k2/core/strpack.hpp"
#include "k2/drivers/lcd_timing.hpp"
#include "k2/fastcharge/ufcs_tune.hpp"

namespace k2::lab {
namespace {

// Positional kinds: b byte, B optional byte, n number, o optional number, v value, w word, x hex bytes.
// Numbers are decimal or 0x hex and at most kMaxMv (voltages, currents, pulse counts, PDO positions);
// a value ('v') is a required number without that cap (tuner fields such as the baud rate).
enum class Raise : std::uint8_t {
    Never,
    Always,    // can raise VBUS or drive the adapter in any case
    Mv0,       // positional 0 is mV: above 5000 needs confirm
    PdReq,     // positional 0 is the PDO position (> 1 is above vSafe5V), positional 1 optional mV
    Levels,    // dpdm: a raw 0.6 V / 3.3 V level
};

// The rows list the family and the verb apart so they read plainly; the name is always family[.verb], checked below, and the stored
// entry keeps only the name (12 B a row instead of 36 B, 50 rows).
struct Row {
    const char *fam, *verb, *name;
    Id id;
    const char* args;
    Raise raise;
};

// Stored row, 6 B: the name as an offset into kNames, the positional kinds inline (up to 3, NUL-padded). The index is the Id.
struct Entry {
    std::uint16_t name;
    char args[3];
    Raise raise;
};

// k2-plain-begin: lab command, option and VDM words are matched against typed tokens
constexpr Row kRows[] = {
    {"accp", "ping", "accp.ping", Id::AccpPing, "", Raise::Never},
    {"accp", "read", "accp.read", Id::AccpRead, "bB", Raise::Never},
    {"accp", "write", "accp.write", Id::AccpWrite, "bb", Raise::Always},
    {"accp", "dump", "accp.dump", Id::AccpDump, "bb", Raise::Never},
    {"qc2", "", "qc2", Id::Qc2, "n", Raise::Mv0},
    {"qc3", "set", "qc3.set", Id::Qc3Set, "n", Raise::Mv0},
    {"qc3", "up", "qc3.up", Id::Qc3Up, "o", Raise::Always},
    {"qc3", "down", "qc3.down", Id::Qc3Down, "o", Raise::Always},
    {"qc3+", "set", "qc3+.set", Id::Qc3pSet, "n", Raise::Mv0},
    {"qc3+", "up", "qc3+.up", Id::Qc3pUp, "o", Raise::Always},
    {"qc3+", "down", "qc3+.down", Id::Qc3pDown, "o", Raise::Always},
    {"afc", "", "afc", Id::Afc, "no", Raise::Mv0},
    {"fcp", "", "fcp", Id::Fcp, "no", Raise::Mv0},
    {"scp", "", "scp", Id::Scp, "nn", Raise::Mv0},
    {"vooc", "wake", "vooc.wake", Id::VoocWake, "", Raise::Always},
    {"vooc", "listen", "vooc.listen", Id::VoocListen, "", Raise::Never},
    {"vooc", "answer", "vooc.answer", Id::VoocAnswer, "bb", Raise::Always},
    {"vooc", "sniff", "vooc.sniff", Id::VoocSniff, "", Raise::Never},
    {"ufcs", "ping", "ufcs.ping", Id::UfcsPing, "", Raise::Never},
    {"ufcs", "caps", "ufcs.caps", Id::UfcsCaps, "", Raise::Never},
    {"ufcs", "request", "ufcs.request", Id::UfcsRequest, "nn", Raise::Mv0},
    {"ufcs", "raw", "ufcs.raw", Id::UfcsRaw, "x", Raise::Always},
    {"ufcs", "set", "ufcs.set", Id::UfcsSet, "wv", Raise::Never},   // RAM tuner field; never touches the bus
    {"ufcs", "show", "ufcs.show", Id::UfcsShow, "", Raise::Never},
    {"ufcs", "reset", "ufcs.reset", Id::UfcsReset, "", Raise::Never},
    {"ufcs", "probe", "ufcs.probe", Id::UfcsProbe, "", Raise::Never},   // 5 V handshake + opener only
    {"ufcs", "result", "ufcs.result", Id::UfcsResult, "", Raise::Never},
    {"vivo", "raw", "vivo.raw", Id::VivoRaw, "x", Raise::Always},
    {"vivo", "request", "vivo.request", Id::VivoRequest, "nn", Raise::Mv0},
    {"dpdm", "", "dpdm", Id::Dpdm, "ww", Raise::Levels},
    {"cc", "rp", "cc.rp", Id::CcRp, "o", Raise::Never},
    {"cc", "rd", "cc.rd", Id::CcRd, "o", Raise::Never},
    {"vbus", "", "vbus", Id::Vbus, "", Raise::Never},
    {"pd", "caps", "pd.caps", Id::PdCaps, "", Raise::Never},
    {"pd", "request", "pd.request", Id::PdRequest, "noo", Raise::PdReq},
    {"pd", "pps", "pd.pps", Id::PdPps, "nn", Raise::Mv0},
    {"pd", "avs", "pd.avs", Id::PdAvs, "nn", Raise::Always},
    {"pd", "epr", "pd.epr", Id::PdEpr, "no", Raise::Always},
    {"pd", "vdm", "pd.vdm", Id::PdVdm, "w", Raise::Never},
    {"pd", "get", "pd.get", Id::PdGet, "w", Raise::Never},
    {"pd", "reread", "pd.reread", Id::PdReread, "o", Raise::Never},
    {"pd", "hardreset", "pd.hardreset", Id::PdHardReset, "", Raise::Never},
    {"pd", "softreset", "pd.softreset", Id::PdSoftReset, "", Raise::Never},
    {"pd", "raw", "pd.raw", Id::PdRaw, "x", Raise::Always},
    {"lcd", "show", "lcd.show", Id::LcdShow, "", Raise::Never},
    {"lcd", "spi", "lcd.spi", Id::LcdSpi, "n", Raise::Never},   // LCD SPI clock divider 2, 4 or 8: RAM only, never touches VBUS
    // PD Stress (k2/pdstress): start renegotiates the charger's PDOs hard, so it needs confirm; the rest only reads or stops
    {"pdstress", "start", "pdstress.start", Id::PdStressStart, "", Raise::Always},
    {"pdstress", "status", "pdstress.status", Id::PdStressStatus, "", Raise::Never},
    {"pdstress", "result", "pdstress.result", Id::PdStressResult, "o", Raise::Never},
    {"pdstress", "stop", "pdstress.stop", Id::PdStressStop, "", Raise::Never},
    {"accp", "raw", "accp.raw", Id::AccpRaw, "x", Raise::Always},   // a whole frame without its CRC (appended), e.g. a multi-byte write
    {"qc3+", "tier", "qc3+.tier", Id::Qc3pTier, "", Raise::Always},   // the QC3.5 tier query, on a live QC3 session at about 6 V
};
static_assert(sizeof(kRows) / sizeof(kRows[0]) == static_cast<std::size_t>(Id::Count));

constexpr bool joined(const Row& r) {
    const char *f = r.fam, *v = r.verb, *n = r.name;
    while (*f) if (*f++ != *n++) return false;
    if (*v && *n++ != '.') return false;
    while (*v) if (*v++ != *n++) return false;
    return *n == '\0';
}

constexpr bool all_joined() {
    for (const Row& r : kRows) if (!joined(r)) return false;
    return true;
}
static_assert(all_joined(), "a lab row's name must be family[.verb]");

constexpr std::size_t clen(const char* s) {
    std::size_t n = 0;
    while (s[n]) n++;
    return n;
}

constexpr bool rows_ok() {
    for (std::size_t i = 0; i < std::size(kRows); i++)
        if (kRows[i].id != static_cast<Id>(i) || clen(kRows[i].args) > 3) return false;
    return true;
}
static_assert(rows_ok(), "lab rows are in Id order, at most 3 positionals");

constexpr std::size_t kNamesLen = [] {
    std::size_t n = 0;
    for (const Row& r : kRows) n += clen(r.name) + 1;
    return n;
}();

// Every name, NUL-terminated, back to back.
constexpr auto kNames = [] {
    std::array<char, kNamesLen> a{};
    std::size_t o = 0;
    for (const Row& r : kRows) {
        for (const char* s = r.name; *s; s++) a[o++] = *s;
        a[o++] = '\0';
    }
    return a;
}();
static_assert(kNamesLen <= 0xFFFF);

constexpr auto kTable = [] {
    std::array<Entry, std::size(kRows)> t{};
    std::size_t o = 0;
    for (std::size_t i = 0; i < t.size(); ++i) {
        t[i].name = static_cast<std::uint16_t>(o);
        o += clen(kRows[i].name) + 1;
        for (std::size_t k = 0; kRows[i].args[k]; k++) t[i].args[k] = kRows[i].args[k];
        t[i].raise = kRows[i].raise;
    }
    return t;
}();

const char* entry_name(const Entry& e) { return kNames.data() + e.name; }

struct OptDef {   // 12 B a row: the field as its offset in Opts
    const char* name;
    std::uint32_t hi;
    std::uint8_t field, lo;
};
static_assert(sizeof(Opts) <= 256, "kOpts keeps each field's offset in a byte");
#define K2_OPT(n, f, lo, hi) \
    {n, hi, (static_cast<void>(static_cast<std::uint32_t Opts::*>(&Opts::f)), static_cast<std::uint8_t>(offsetof(Opts, f))), lo}

constexpr OptDef kOpts[] = {
    K2_OPT("--retries", retries, 1, 10),
    K2_OPT("--timeout-ms", timeout_ms, 1, 60000),
    K2_OPT("--hs-ms", hs_ms, 1, 5000),
    K2_OPT("--hold-ms", hold_ms, 1, 10000),
    K2_OPT("--pulse-us", pulse_us, 20, 20000),
    K2_OPT("--gap-us", gap_us, 20, 20000),
    K2_OPT("--frame-gap-us", frame_gap_us, 1, 100000),
    K2_OPT("--watch", watch_ms, 10, 10000),   // blocks the main loop: keep it short
    K2_OPT("--sop", sop, 0, 2),
    K2_OPT("--mask", mask, 1, 0xFFF),          // pdstress start: sequence bits P1..P12
    K2_OPT("--cycles", cycles, 1, 0xFFFF),     // percent of each sequence's cycle count
    K2_OPT("--pace", pace, 0, 2),
    K2_OPT("--max-s", max_s, 1, 0xFFFF),
    K2_OPT("--max-trans", max_trans, 1, 0xFFFF),
};

constexpr std::string_view kVdmWords[] = {"discover-identity", "svids", "modes"};
// k2-plain-end

bool number(std::string_view s, std::uint32_t& out) {
    std::uint32_t v = 0;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s.remove_prefix(2);
        if (s.empty() || s.size() > 6) return false;
        for (char c : s) {
            const int d = c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1;
            if (d < 0) return false;
            v = v * 16 + static_cast<std::uint32_t>(d);
        }
    } else {
        if (s.empty() || s.size() > 6) return false;
        for (char c : s) {
            if (c < '0' || c > '9') return false;
            v = v * 10 + static_cast<std::uint32_t>(c - '0');
        }
    }
    out = v;
    return true;
}

bool hex_bytes(std::string_view s, Cmd& out) {
    if (s.empty() || s.size() % 2 != 0 || s.size() / 2 > kMaxBytes) return false;
    auto nib = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (std::size_t i = 0; i < s.size(); i += 2) {
        const int h = nib(s[i]), l = nib(s[i + 1]);
        if (h < 0 || l < 0) return false;
        out.bytes[i / 2] = static_cast<std::uint8_t>(h << 4 | l);
    }
    out.nbytes = s.size() / 2;
    return true;
}

// Exact match against a NUL-terminated word: no string_view (and no strlen) at the call sites.
[[gnu::noinline]] bool eq(std::string_view a, const char* b) {
    for (const char c : a) if (*b == '\0' || c != *b++) return false;
    return *b == '\0';
}

// Lower-case kinds are required positionals, upper-case and 'o' optional.
bool required(char k) { return k == 'b' || k == 'n' || k == 'v' || k == 'w' || k == 'x'; }

// dpdm level word -> dpdm::Drive value (0 HiZ, 1 V0, 2 V0p6, 4 V3p3); -1 when unknown.
int level(std::string_view w, bool& raises) {
    raises = false;
    if (eq(w, "hiz")) return 0;
    if (eq(w, "0")) return 1;
    if (eq(w, "0.6")) { raises = true; return 2; }
    if (eq(w, "3.3")) { raises = true; return 4; }
    return -1;
}

// "fam.verb" -> {fam, verb}; a bare "fam" has an empty verb.
struct FamVerb { std::string_view fam, verb; };
FamVerb split_name(const char* name) {
    const std::string_view s(name);
    const auto dot = s.find('.');
    if (dot == std::string_view::npos) return {s, {}};
    return {s.substr(0, dot), s.substr(dot + 1)};
}

const Entry* find(std::string_view fam, std::string_view verb, bool& verbless) {
    verbless = false;
    const Entry* bare = nullptr;
    for (const Entry& e : kTable) {
        const auto [f, v] = split_name(entry_name(e));
        if (f != fam) continue;
        if (v.empty()) bare = &e;
        else if (v == verb) return &e;
    }
    if (bare) { verbless = true; return bare; }
    return nullptr;
}

}  // namespace

[[gnu::noinline]] bool is_family(std::string_view w) {
    for (const Entry& e : kTable) if (split_name(entry_name(e)).fam == w) return true;
    return false;
}

std::string_view name(Id id) {
    const auto idx = static_cast<std::size_t>(id);
    if (idx < static_cast<std::size_t>(Id::Count)) return entry_name(kTable[idx]);
    return {};
}

[[gnu::noinline]] const char* parse(const std::string_view* t, std::size_t n, Cmd& out) {
    out = Cmd{};
    if (n == 0) return K2_P("empty");
    bool verbless;
    const Entry* e = find(t[0], n > 1 ? t[1] : std::string_view{}, verbless);
    if (!e) return K2_P("unknown verb (see help)");
    out.id = static_cast<Id>(e - kTable.data());
    const std::size_t first = verbless ? 1 : 2;
    const char* kinds = e->args;
    std::size_t want = 0, need = 0;
    for (; want < sizeof e->args && kinds[want]; want++) if (required(kinds[want])) need++;
    std::size_t got = 0;
    std::string_view words[2];
    std::size_t nwords = 0;
    for (std::size_t i = first; i < n; i++) {
        const std::string_view tok = t[i];
        if (eq(tok, "confirm") || eq(tok, "--confirm")) { out.o.confirm = true; continue; }
        if (eq(tok, "--hold")) { out.o.hold = true; continue; }
        if (eq(tok, "--release")) { out.o.release = true; continue; }
        if (eq(tok, "--json")) { out.o.json = true; continue; }
        if (eq(tok, "--log")) {
            if (i + 1 >= n || (!eq(t[i + 1], "raw") && !eq(t[i + 1], "decoded"))) return K2_P("--log needs raw or decoded");
            out.o.raw_log = eq(t[++i], "raw");
            continue;
        }
        if (tok.size() >= 2 && tok[0] == '-' && tok[1] == '-') {
            const OptDef* d = nullptr;
            for (const OptDef& od : kOpts) if (eq(tok, od.name)) d = &od;
            if (!d) return K2_P("unknown option");
            std::uint32_t v;
            if (i + 1 >= n || !number(t[i + 1], v)) return K2_P("option needs a number");
            if (v < d->lo || v > d->hi) return K2_P("option out of range");
            __builtin_memcpy(reinterpret_cast<char*>(&out.o) + d->field, &v, sizeof v);
            i++;
            continue;
        }
        if (got >= want) return K2_P("too many arguments");
        const char kind = kinds[got++];
        std::uint32_t v;
        switch (kind) {
        case 'b': case 'B':
            if (!number(tok, v) || v > 255) return K2_P("argument must be a byte (0..255 or 0x00..0xFF)");
            out.a[out.na++] = v;
            break;
        case 'n': case 'o':
            if (!number(tok, v) || v > static_cast<std::uint32_t>(kMaxMv)) return K2_P("argument must be a number (max 48000)");
            out.a[out.na++] = v;
            break;
        case 'v':
            if (!number(tok, v)) return K2_P("argument must be a number (decimal or 0x hex)");
            out.a[out.na++] = v;
            break;
        case 'w':
            if (nwords < 2) words[nwords++] = tok;
            break;
        default:   // 'x'
            if (!hex_bytes(tok, out)) return K2_P("argument must be an even-length hex string (max 32 bytes)");
            break;
        }
    }
    std::size_t needed_seen = 0;   // required positionals must all be present
    for (std::size_t i = 0; i < got; i++) if (required(kinds[i])) needed_seen++;
    if (needed_seen < need) return K2_P("missing argument");

    bool raises = false;
    switch (e->raise) {
    case Raise::Never: break;
    case Raise::Always: raises = true; break;
    case Raise::Mv0: raises = out.a[0] > 5000; break;
    case Raise::PdReq: raises = out.a[0] > 1 || (out.na > 1 && out.a[1] > 5000); break;
    case Raise::Levels: break;   // decided below
    }
    switch (out.id) {
    case Id::AccpDump:
        if (out.a[0] > out.a[1]) return K2_P("dump range is <from> <to>, from <= to");
        break;
    case Id::Dpdm: {
        bool r0, r1;
        const int d0 = level(words[0], r0), d1 = level(words[1], r1);
        if (d0 < 0 || d1 < 0) return K2_P("level is hiz, 0, 0.6 or 3.3");
        out.a[0] = static_cast<std::uint32_t>(d0);
        out.a[1] = static_cast<std::uint32_t>(d1);
        out.na = 2;
        raises = r0 || r1;
        break;
    }
    case Id::PdVdm: {
        bool known = false;
        for (std::string_view w : kVdmWords) if (w == words[0]) known = true;
        if (!known) return K2_P("vdm is discover-identity, svids or modes");
        out.word = words[0];
        break;
    }
    case Id::PdGet:
        out.word = words[0];
        break;
    case Id::LcdSpi: {
        lcd::SpiDiv d;
        if (!lcd::lab_spi_div(out.a[0], d)) return K2_P("divider is 4 (30 MHz, the default), 8 (15 MHz) or 2 (60 MHz, visual check)");
        break;
    }
    case Id::UfcsSet: {   // a[0] = value, a[1] = ufcs::Field index; the range is the field's own
        ufcs::Field f;
        if (!ufcs::find_field(words[0], f)) return K2_P("unknown tuner field (ufcs show lists them)");
        const ufcs::FieldDef& d = ufcs::kFields[static_cast<std::size_t>(f)];
        if (out.a[0] < d.lo || out.a[0] > d.hi) return K2_P("value out of range for this field (ufcs show lists ranges)");
        out.a[1] = static_cast<std::uint32_t>(f);
        out.na = 2;
        out.word = words[0];
        break;
    }
    case Id::PdReread:   // optional step mask: 1 caps-ext, 2 identity, 4 svids, 8 get-cap, 16 get-cap again
        if (out.na && (out.a[0] == 0 || out.a[0] > 31)) return K2_P("mask is 1..31 (1 caps-ext, 2 identity, 4 svids, 8 get-cap, 16 second get-cap)");
        break;
    default: break;
    }
    if (out.o.sop > 2) return K2_P("sop is 0 (SOP), 1 (SOP') or 2 (SOP'')");
    if (raises && !out.o.confirm) return K2_P("this can raise VBUS: add --confirm or a trailing confirm");
    return nullptr;
}

}  // namespace k2::lab
