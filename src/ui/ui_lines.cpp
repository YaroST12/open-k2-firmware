// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_lines.hpp"

#include <iterator>

#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/trunc.hpp"

namespace k2 {

void rp_text(StrBuf<24> &s, bool have, std::uint8_t active_cc, int32_t cc1, int32_t cc2) {
    if (!have) { s.fmt<"n/a">(); return; }   // empty fields: a short dim word, never "--"
    // The live Rp-over-Rd wire is the one the PD engine listens on; name that wire even when it is
    // the lower-voltage one. Without an active line, fall back to the higher-voltage wire.
    const bool second = active_cc == 2 || (active_cc != 1 && cc2 > cc1);
    const int32_t mv = second ? cc2 : cc1;
    if (mv < 200) { s.fmt<"none on CC">(); return; }
    if (mv < 660) s.fmt<"USB">();
    else if (mv < 1230) s.fmt<"1.5A">();
    else if (mv < 2200) s.fmt<"3.0A">();
    else s.fmt<"n/a">();
    s.put(second ? K2_R(" on CC2") : K2_R(" on CC1"));
}

void mcu_text(StrBuf<24> &s, bool valid, int32_t d) {
    if (!valid) { s.fmt<"n/a">(); return; }
    const int32_t whole = round::div10_i32(d);
    s.fmt<"%0C">(whole * 1000);   // plain C, as every other temperature
}

void mcu_hot_text(StrBufBase &out, int degrees) {
    // "K2 is hot, 150C" (the sensor's top) is the longest: it takes Home's row, Graphs' 16-cell word and the toast.
    static_assert(sizeof("K2 is hot, 150C") - 1 <= 16);
    out.fmt<"K2 is hot, %0C">(degrees * 1000);
}

void warning_text(StrBufBase &out, curwarn::Warning w) {
    using curwarn::Kind;
    if (w.kind == Kind::Hot) return mcu_hot_text(out, w.value);
    static_assert(sizeof("Over 10A: 65.5A") - 1 <= 16);   // the most a u16 of mA holds
    out.fmt<"Over %uA: %1A">(w.kind == Kind::Over10 ? 10u : 6u, static_cast<std::int32_t>(w.value));
}

namespace {
// Indexed by fastcharge::Protocol.
constexpr const char *kDpDmWords[] = {
    "n/a", "n/a", "none", K2_P("DCP short"), K2_P("QC3.0"), K2_P("QC2.0 5V"), K2_P("QC2.0 9V"), K2_P("QC2.0 12V"), K2_P("QC2.0 20V"), K2_P("AFC/FCP"), "SCP",
    K2_P("Apple 2.4A"), K2_P("Apple 2.1A"), K2_P("Apple 1.0A"), K2_P("USB2.0"), K2_P("USB1.1"), K2_P("Samsung 2A"), "VOOC", K2_P("SVOOC"),
    "none", "none", "none", K2_P("USB data"), "none"};
static_assert(std::size(kDpDmWords) == static_cast<std::size_t>(fastcharge::Protocol::PdLikely) + 1);
static_assert(all_fit_p(kDpDmWords, 8, 12 * 8), "the Lines value cell holds 12 cells of the 16 px font");
}  // namespace

DpDmWord dpdm_word(fastcharge::Protocol p) {
    using fastcharge::Protocol;
    const auto i = static_cast<std::size_t>(p);
    if (i >= std::size(kDpDmWords)) return {"n/a", true};
    const bool dim = p == Protocol::Pending || p == Protocol::NoInput || p == Protocol::NoQuick || p == Protocol::Usb2Hi ||
                     p == Protocol::Usb11Low || p == Protocol::UsbData || kDpDmWords[i][0] == 'n';
    return {kDpDmWords[i], dim};
}

LinesVerdict lines_verdict(fastcharge::Protocol p, bool pd_decoded) {
    using fastcharge::Protocol;
    LinesVerdict v;
    auto set = [&](const char *main, const char *extra, Tone t) {
        v.main.put(main); v.extra.put(extra); v.tone = t;
    };
    // A PD-family verdict is only proven by a decoded PD message (a contract or source caps); without
    // one the chip stays a neutral "PD?" caution, whatever the CC and D+/D- levels suggest.
    if (!pd_decoded && (p == Protocol::Pd || p == Protocol::PdPe || p == Protocol::PdMtk)) {
        set("PD?", "", Tone::Caution);
        return v;
    }
    switch (p) {
    case Protocol::Pending:  set("...", "", Tone::Dim); break;
    case Protocol::NoInput:  set(K2_P("No VBUS"), "", Tone::Caution); break;
    case Protocol::NoQuick:  set(K2_P("5V only"), "", Tone::Dim); break;
    case Protocol::Dcp5V:    set(K2_P("DCP short"), "", Tone::Ok); break;
    case Protocol::Qc3:      set(K2_P("QC3.0"), "", Tone::Info); break;
    case Protocol::Qc2_5V:   set(K2_P("QC2.0"), "5V", Tone::Info); break;
    case Protocol::Qc2_9V:   set(K2_P("QC2.0"), "9V", Tone::Info); break;
    case Protocol::Qc2_12V:  set(K2_P("QC2.0"), "12V", Tone::Info); break;
    case Protocol::Qc2_20V:  set(K2_P("QC2.0"), "20V", Tone::Info); break;
    case Protocol::AfcFcp:   set(K2_P("AFC/FCP"), "", Tone::Info); break;
    case Protocol::Scp:      set("SCP", "", Tone::Info); break;
    case Protocol::Apple24:  set(K2_P("Divider"), K2_P("Apple 2.4A"), Tone::Info); break;
    case Protocol::Apple21:  set(K2_P("Divider"), K2_P("Apple 2.1A"), Tone::Info); break;
    case Protocol::Apple10:  set(K2_P("Divider"), K2_P("Apple 1.0A"), Tone::Info); break;
    case Protocol::Usb2Hi:   set(K2_P("USB2.0"), "", Tone::Dim); break;
    case Protocol::Usb11Low: set(K2_P("USB1.1"), "", Tone::Dim); break;
    case Protocol::Sam20:    set(K2_P("Divider"), K2_P("Samsung 2A"), Tone::Info); break;
    case Protocol::VoocWarp: set("VOOC", "", Tone::Info); break;
    case Protocol::Svooc:    set(K2_P("SVOOC"), "", Tone::Info); break;
    case Protocol::PdPe:     set(K2_P("PD PE"), "", Tone::Ok); break;
    case Protocol::PdMtk:    set(K2_P("PD MTK"), "", Tone::Ok); break;
    case Protocol::Pd:       set("PD", "", Tone::Ok); break;
    case Protocol::UsbData:  set(K2_P("USB data"), "", Tone::Dim); break;
    case Protocol::PdLikely: set("PD?", "", Tone::Caution); break;
    }
    return v;
}

void cable_r_text(StrBuf<24> &out, const kelvin::Result &r) {
    out.fmt<"%umOhm">(r.total);
    if (r.vbus && r.total < 1000) out.fmt<" V%u G%u">(r.vbus, r.gnd);
}

}  // namespace k2
