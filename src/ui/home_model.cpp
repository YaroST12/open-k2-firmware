// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/strpack.hpp"
#include "k2/ui/home_model.hpp"

#include "k2/pd/diag_screen.hpp"

namespace k2::home {
namespace {

int put_text(std::span<char> out, std::string_view s) {
    size_t n = 0;
    K2_EXPECT_PLAIN(s);   // hot: home text stays plain
    for (char c : s) {
        if (n + 1 >= out.size()) break;
        out[n++] = c;
    }
    if (!out.empty()) out[n] = '\0';
    return static_cast<int>(n);
}

int32_t magnitude(int32_t v) { return v < 0 ? (v == INT32_MIN ? INT32_MAX : -v) : v; }

// fmt_fit right-aligns in its width; the fields align themselves, so the text is returned trimmed.
int fit_trimmed(std::span<char> out, int32_t milli, int width, int max_decimals) {
    char t[16];
    const int n = fmt_fit(t, milli, width, max_decimals);
    int lead = 0;
    while (lead < n && t[lead] == ' ') lead++;
    return put_text(out, {t + lead, static_cast<size_t>(n - lead)});
}

void put_2d(StrBuf<10> &s, uint32_t v) { s.put_char(static_cast<char>('0' + v / 10)).put_char(static_cast<char>('0' + v % 10)); }

}  // namespace

int fmt_hero(std::span<char> out, int32_t milli) { return fit_trimmed(out, magnitude(milli), 5, 3); }

int fmt_watts(std::span<char> out, int32_t milli) { return fit_trimmed(out, magnitude(milli), 4, 2); }

int fmt_energy(std::span<char> out, int32_t milli) {
    const int32_t m = magnitude(milli);
    if (m >= 999500) {   // kilo-units, three characters: "1.2k" while a single digit, "12k" above
        char t[8];
        const int n = fit_trimmed({t, sizeof t}, m / 1000, 3, 1);
        StrBuf<8> s;
        s.put({t, static_cast<size_t>(n)}).put_char('k');
        return put_text(out, s.view());
    }
    return fit_trimmed(out, m, m >= 100000 ? 3 : 4, m >= 10000 ? 1 : 2);
}

int fmt_elapsed(std::span<char> out, uint32_t secs) {
    StrBuf<10> s;
    if (secs >= 3600) {
        uint32_t h = secs / 3600;
        uint32_t m = (secs / 60) % 60;
        if (h > 99) { h = 99; m = 59; }
        if (h >= 10) {   // "10h05": the field is five characters wide
            s.put_u32(h).put_char('h');
            put_2d(s, m);
        } else {
            s.put_u32(h).put_char(':');
            put_2d(s, m);
            s.put_char('h');
        }
    } else {
        s.put_u32(secs / 60).put_char(':');
        put_2d(s, secs % 60);
    }
    return put_text(out, s.view());
}

int fmt_level(std::span<char> out, uint32_t milli) {
    const uint32_t h = (milli + 5) / 10;   // hundredths
    StrBuf<12> s;
    s.put_u32(h / 100);
    if (h % 100 != 0) {
        s.put_char('.').put_char(static_cast<char>('0' + (h % 100) / 10));
        if (h % 10 != 0) s.put_char(static_cast<char>('0' + h % 10));
    }
    return put_text(out, s.view());
}

void put_level(StrBufBase &s, uint32_t milli, char unit) {
    char t[12];
    const int n = fmt_level(t, milli);
    s.put({t, static_cast<size_t>(n)});
    if (unit) s.put_char(unit);
}

namespace {

void level(StrBuf<20> &s, uint32_t milli, char unit) { put_level(s, milli, unit); }
// A live reading at 0.1 resolution, always one decimal: "9.0", "10.0".
void tenths(StrBuf<20> &s, uint32_t milli, char unit) {
    const uint32_t t = (milli + 50) / 100;
    s.put_u32(t / 10).put_char('.').put_char(static_cast<char>('0' + t % 10)).put_char(unit);
}
// "20V", "20V5A": the voltage, then the current when the rating is known. A measured pair: "9.0V3.6A".
void fixed(StrBuf<20> &s, const ProtoInfo &p) {
    if (p.measured) {
        tenths(s, p.mv, 'V');
        tenths(s, p.shown_ma, 'A');
        return;
    }
    level(s, p.mv, 'V');
    if (p.ma) level(s, p.ma, 'A');
}
// "3.3-21V", "3.3-21V 5A": a range, then one space and the current when known. Equal bounds are one
// level ("9V"): a PPS keep-alive labelled from the measured VBUS has no range without caps.
void range(StrBuf<20> &s, const ProtoInfo &p) {
    if (p.lo_mv == p.hi_mv) {
        level(s, p.hi_mv, 'V');
        if (p.ma) {
            s.put_char(' ');
            level(s, p.ma, 'A');
        }
        return;
    }
    level(s, p.lo_mv, 0);
    s.put_char('-');
    level(s, p.hi_mv, 'V');
    if (p.ma) {
        s.put_char(' ');
        level(s, p.ma, 'A');
    }
}

}  // namespace

bool steady_snapshot(int32_t prev_mv, int32_t cur_mv, const ProtoInfo &prev, const ProtoInfo &cur) {
    const int64_t a = prev_mv < 0 ? -int64_t(prev_mv) : prev_mv, b = cur_mv < 0 ? -int64_t(cur_mv) : cur_mv;
    const int64_t d = a > b ? a - b : b - a, hi = a > b ? a : b;
    if (d * 10 > hi) return false;
    return prev.kind == cur.kind && prev.ma == cur.ma && prev.lo_mv == cur.lo_mv && prev.hi_mv == cur.hi_mv &&
           prev.mw == cur.mw && prev.max_mv == cur.max_mv && prev.measured == cur.measured &&
           (cur.measured || prev.mv == cur.mv);
}

void format_proto(const ProtoInfo &p, ProtoText &out) {
    out.tag.clear();
    out.value.clear();
    switch (p.kind) {
    case ProtoKind::PdFixed: out.tag.put("PD"); fixed(out.value, p); break;
    case ProtoKind::PdEpr: out.tag.put("EPR"); fixed(out.value, p); break;
    case ProtoKind::Pps: out.tag.put("PPS"); range(out.value, p); break;
    case ProtoKind::Avs:
        out.tag.put("AVS");
        if (p.lo_mv == p.hi_mv) level(out.value, p.hi_mv, 'V');   // one level (an own contract): "AVS 12.6V"
        else {
            level(out.value, p.lo_mv, 0);
            out.value.put_char('-');
            level(out.value, p.hi_mv, 'V');
        }
        if (p.mw) {
            out.value.put_char(' ');
            out.value.put_u32(p.mw / 1000).put_char('W');
        }
        break;
    case ProtoKind::Qc2: out.tag.put("QC2"); fixed(out.value, p); break;
    case ProtoKind::Qc3: out.tag.put("QC3"); range(out.value, p); break;
    case ProtoKind::Fcp: out.tag.put("FCP"); fixed(out.value, p); break;
    case ProtoKind::Scp: out.tag.put("SCP"); fixed(out.value, p); break;
    case ProtoKind::Ufcs: out.tag.put("UFCS"); range(out.value, p); break;
    case ProtoKind::Svooc: out.tag.put(K2_P("SVOOC")); fixed(out.value, p); break;
    case ProtoKind::TypeC: out.tag.put("CC"); fixed(out.value, p); break;
    case ProtoKind::Dcp: out.tag.put("DCP"); fixed(out.value, p); break;
    case ProtoKind::Detecting: out.tag.put(".."); out.value.put(K2_P("Detecting")); break;
    case ProtoKind::Unknown: out.tag.put("?"); out.value.put(K2_P("Unknown source")); break;
    case ProtoKind::None: out.tag.put("--"); out.value.put(K2_P("No source")); break;
    }
}

void format_limit(ProtoText &out, ProtoKind kind, std::string_view label) {
    if (label.empty() || (kind != ProtoKind::PdFixed && kind != ProtoKind::PdEpr && kind != ProtoKind::Pps && kind != ProtoKind::Avs)) return;
    StrBuf<12> suffix;
    suffix.put(" lim").put(label);
    std::string_view v = out.value.view();
    if (v.size() + suffix.view().size() > static_cast<std::size_t>(kProtoChars)) {
        const std::size_t volt = v.find('V');   // every PD value names its voltage first
        if (volt != std::string_view::npos) v = std::string_view(v.data(), volt + 1);   // not substr: it can throw
        if (v.size() + suffix.view().size() > static_cast<std::size_t>(kProtoChars) && v.back() == 'V') v.remove_suffix(1);
    }
    if (v.size() + suffix.view().size() > static_cast<std::size_t>(kProtoChars)) {
        suffix.clear();
        suffix.put(" L").put(label);
        while (v.size() + suffix.view().size() > static_cast<std::size_t>(kProtoChars) && !v.empty()) v.remove_suffix(1);
    }
    StrBuf<20> joined;
    joined.put(v).put(suffix.view());
    out.value = joined;
}

void format_limit(ProtoText &out, ProtoKind kind, uint32_t watts) {
    if (watts == 0) return;
    StrBuf<10> l;
    l.put_u32(watts).put_char('W');
    format_limit(out, kind, l.view());
}

void format_idle_wait(raguard::WaitKind wait, ProtoText &out) {
    out.tag.clear();
    out.value.clear();
    out.tag.put("--");
    switch (wait) {
    case raguard::WaitKind::ChargerWaiting: out.value.put(K2_P("Charger waiting")); break;
    case raguard::WaitKind::DualRolePort:   out.value.put(K2_P("Dual-role port")); break;
    case raguard::WaitKind::NoSource:
    case raguard::WaitKind::Unknown:        out.value.put(K2_P("No source")); break;
    }
}

void format_lines(bool data_lines, int32_t a_mv, int32_t b_mv, LinesText &out) {
    out.tag.clear();
    out.value.clear();
    out.tag.put(data_lines ? K2_P("D+/D-") : K2_P("CC1/2"));
    for (int i = 0; i < 2; i++) {
        const int32_t mv = i ? b_mv : a_mv;
        if (mv < 0) out.value.put("-.--");
        else out.value.put_fixed(mv, 2);
        if (!i) out.value.put_char('/');
    }
    out.value.put_char('V');
}

bool format_diag(Mode m, const pd::diag::Report &r, DiagText &out, std::uint16_t hide) {
    out.value.clear();
    out.tone = DiagTone::Dim;
    if ((m != Mode::Live && m != Mode::Stale) || r.no_pd) return false;
    char w[pd::diag::screen::kLabelChars + 8];
    pd::diag::Sev sev = pd::diag::Sev::Ok;
    pd::diag::screen::word(r, w, sev, hide);
    out.value.put(w);
    out.tone = m == Mode::Stale ? DiagTone::Stale
             : sev == pd::diag::Sev::Fail ? DiagTone::Error
             : sev == pd::diag::Sev::Warn ? DiagTone::Caution : DiagTone::Dim;
    return true;
}

namespace {
// What makes one occurrence of an event: its code, severity, first time and the field that moves when it happens again
// (a count, a peak, a level). A field that grows with the session's length (InputCuts' window count, OverSustained's
// running mean) is left out, or the word would never fall back.
uint32_t event_sig(const pd::diag::Finding &f) {
    using pd::diag::Code;
    uint32_t moved = static_cast<uint32_t>(f.a), more = static_cast<uint32_t>(f.b);
    if (f.code == Code::InputCuts) more = 0;                                                // b: windows so far
    if (f.code == Code::OverDraw) more = static_cast<uint32_t>(f.c) >> 8 & 0xFFu;           // the burst count
    if (f.code == Code::OverSustained) { moved = static_cast<uint32_t>(f.d); more = 0; }   // the over blocks' time
    uint32_t h = 2166136261u;
    for (uint32_t v : {static_cast<uint32_t>(f.code) | static_cast<uint32_t>(f.sev) << 8, f.t_ms, moved, more})
        h = (h ^ v) * 16777619u;
    return h;
}
}  // namespace

std::uint16_t DiagDwell::update(const pd::diag::Report &r, uint32_t now_ms) {
    if (r.empty || r.start_us != start_us_) {   // a new session: every event is new
        n_ = 0;
        start_us_ = r.start_us;
    }
    std::array<Seen, pd::diag::kMaxFindings> next{};
    uint8_t nn = 0;
    std::uint16_t hide = 0;
    for (unsigned i = 0; i < r.n && i < next.size(); i++) {
        const pd::diag::Finding &f = r.f[i];
        if (f.sev > pd::diag::Sev::Warn || !pd::diag::screen::is_event(f.code)) continue;
        const uint32_t sig = event_sig(f);
        uint32_t since = now_ms;
        for (unsigned k = 0; k < n_; k++)
            if (seen_[k].sig == sig) { since = seen_[k].since; break; }
        next[nn++] = Seen{sig, since};
        if (now_ms - since >= kDiagEventDwellMs) hide = static_cast<std::uint16_t>(hide | 1u << i);
    }
    seen_ = next;   // only what the report still holds: a vanished event is forgotten
    n_ = nn;
    return hide;
}

bool max_text(Mode m, uint32_t milli, char unit, StrBuf<12> &out) {
    out.clear();
    if (m != Mode::Live || milli == 0) return false;
    char t[12];
    const int n = fmt_level(t, milli);
    out.put("max ").put({t, static_cast<size_t>(n)}).put_char(unit);
    return true;
}

bool max_volts_text(Mode m, const ProtoInfo &p, StrBuf<12> &out) { return max_text(m, p.max_mv, 'V', out); }
bool max_amps_text(Mode m, const ProtoInfo &p, StrBuf<12> &out) { return max_text(m, p.ma, 'A', out); }

void alarm_text(Alarm a, uint32_t abs, uint32_t max, StrBuf<20> &out, char unit, bool brief) {
    out.clear();
    if (a == Alarm::None) return;
    if (brief) {
        if (a == Alarm::Over) out.put("OVER");
        else out.put_u32(pct_of(abs, max)).put_char('%');
        return;
    }
    char t[12];
    const int n = fmt_level(t, max);
    const std::string_view lim{t, static_cast<size_t>(n)};
    if (a == Alarm::Over) {
        out.put(K2_P("OVER ")).put(lim).put_char(unit).put(K2_P(" LIMIT"));
    } else {
        out.put_u32(pct_of(abs, max)).put(K2_P("% OF ")).put(lim).put_char(unit);
    }
}

}  // namespace k2::home
