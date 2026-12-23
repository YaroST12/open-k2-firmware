// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The device twin's one-line texts, pure: the screen, the CDC shell and the host tool's table print exactly these.
//
//   summary   what the device would get, in the Home protocol-row style:
//             "PPS up to 27W"       (a predicted PPS range: the ceiling, never an operating point; likewise "AVS up to 45W",
//                                    "EPR AVS up to 140W")
//             "27W PPS"             (the Request the K2 saw, repeated: a fact; "45W AVS", "140W EPR AVS")
//             "36W 12V"             (the contract meets what the device wants; an EPR fixed level "140W EPR 28V")
//             "60W of 96W"          (it gets less than it wants)
//             "5V only"             (the device would sit on the 5 V level)
//             "no contract"         (the charger offers it nothing, or the list is unusable)
//   note      what limits it: "full", "limited by the cable", "limited by this charger", "the device takes no more"
//   proof     the live verdict: "PPS ok 9.0V", "36W 12V ok 12.0V", "refused", "out of band 7.4V"
//
// Every function writes into the caller's span, never beyond it, always terminated; the return value is the length.
#pragma once
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <span>

#include "k2/core/dec_digits.hpp"
#include "k2/twin/live.hpp"
#include "k2/twin/predict.hpp"
#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"

namespace k2::twin::present {

namespace detail {

// Appends text and numbers into a span, cutting at the end (one byte stays for the terminator).
struct Out {
    std::span<char> b;
    std::size_t n = 0;
    explicit Out(std::span<char> s) : b(s) { if (!b.empty()) b[0] = '\0'; }
    void ch(char c) {
        if (n + 1 < b.size()) { b[n++] = c; b[n] = '\0'; }
    }
    void str(const char* s) {
        n = strpack::append(b.data(), n, strpack::text_room(b.size()), s);
        if (!b.empty()) b[n] = '\0';
    }
    void num(std::uint32_t v) {
        char t[10];
        int k = static_cast<int>(k2::dec_digits(t, v));
        while (k) ch(t[--k]);
    }
    // 9012 mV -> "9.0V" (one decimal, rounded).
    void volts(std::uint32_t mv) {
        const std::uint32_t d = round::milli_to_tenths(mv);
        num(d / 10);
        ch('.');
        num(d % 10);
        ch('V');
    }
    int len() const { return int(n); }
};

constexpr std::uint32_t whole_w(std::uint32_t mw) { return round::mw_to_w(mw); }

}  // namespace detail

// The kind word of a programmable level (PPS, SPR AVS, EPR AVS); nullptr for a fixed one.
constexpr const char* prog_word(Kind k) {
    switch (k) {
        case Kind::Pps: return K2_P("PPS");
        case Kind::Avs: return K2_P("AVS");
        case Kind::EprAvs: return K2_P("EPR AVS");
        default: return nullptr;
    }
}

// Rule 12's caution (predict.hpp): the long form for the shell, the cards and the web, the short one for the K2's value column.
inline const char* avs_late_text(bool short_form) {
    return short_form ? K2_P("AVS after PPS: may be unused") : K2_P("AVS listed after PPS: the device may not use it");
}

inline int summary(const Outcome& o, std::span<char> out) {
    detail::Out w(out);
    const char* pw = prog_word(o.kind);
    if (o.kind == Kind::None) {
        w.str(K2_P("no contract"));
    } else if (o.kind == Kind::FiveV) {
        w.str(K2_P("5V only"));
    } else if (pw && !o.observed) {
        // A predicted programmable contract is a range: the device picks its own voltage inside it (a direct-charge phone runs near 8-9 V),
        // so the text gives the ceiling, not an operating point. What the device would still want is the note's job.
        w.str(pw);
        w.str(K2_P(" up to "));
        w.num(detail::whole_w(o.mw));
        w.ch('W');
    } else {
        w.num(detail::whole_w(o.mw));
        w.ch('W');
        // "of NW" when the device wants visibly more than it gets; a rounding difference is not a shortfall.
        if (detail::whole_w(o.want_mw) > detail::whole_w(o.mw)) {
            w.str(" of ");
            w.num(detail::whole_w(o.want_mw));
            w.ch('W');
        } else if (pw) {
            w.ch(' ');
            w.str(pw);
        } else {
            w.ch(' ');
            if (o.kind == Kind::EprFixed) w.str(K2_P("EPR "));
            w.num((o.mv + 500u) / 1000u);
            w.ch('V');
        }
    }
    return w.len();
}

constexpr const char* note(Limiter l) {
    return strpack::names<"?",
        strpack::Of<Limiter::None, "full">, strpack::Of<Limiter::Device, "the device takes no more">,
        strpack::Of<Limiter::Charger, "limited by this charger">, strpack::Of<Limiter::Cable, "limited by the cable">>(l);
}

// The device would get all it needs: a contract exists, no capability mismatch, and nothing the charger or the cable holds
// back (a device that takes no more than it is given counts as full).
constexpr bool is_full(const Outcome& o) {
    return o.kind != Kind::None && !o.mismatch && (o.limiter == Limiter::None || o.limiter == Limiter::Device);
}

// The one colour rule of a prediction, shared by the Sink library list marker and its detail page: Full (green) when the device
// is the limit or nothing holds it back (a 5 V device with Higher Capability set included: the K2 shows "device max" there), else by
// power against what it wants (twin::grade): Partial (amber) from 60 %, Poor (red) below and with no contract.
constexpr Grade rating(const Outcome& o) {
    if (o.kind != Kind::None && (o.limiter == Limiter::None || o.limiter == Limiter::Device)) return Grade::Full;
    const Grade g = grade(o, o.want_mw);   // Poor with no contract
    return g == Grade::Full ? Grade::Partial : g;
}

// The Device twins page footer (at most 27 cells): the one fact about this charger and the stored devices.
//   "No twin yet. Learn one"      the library is empty
//   "No charger. No predictions"  no Source_Capabilities to predict from
//   "3 of 5 full on charger"      `full` of `twins` devices would get all they need
inline int footer(unsigned twins, unsigned full, bool have_caps, std::span<char> out) {
    detail::Out w(out);
    if (twins == 0) {
        w.str(K2_P("No twin yet. Learn one"));
    } else if (!have_caps) {
        w.str(K2_P("No charger. No predictions"));
    } else {
        w.num(full);
        w.str(" of ");
        w.num(twins);
        w.str(K2_P(" full on charger"));
    }
    return w.len();
}

inline int proof(live::Verdict v, std::uint16_t measured_mv, const Outcome& o, std::span<char> out) {
    detail::Out w(out);
    if (v == live::Verdict::Granted) {
        if (prog_word(o.kind) && !o.observed) {
            w.str(prog_word(o.kind));   // the range was predicted, so the proof states what was measured: "PPS ok 9.0V"
        } else {
            char s[16];
            summary(o, s);
            w.str(s);
        }
        w.str(" ok ");
        w.volts(measured_mv);
        return w.len();
    }
    w.str(live::name(v));
    if (v == live::Verdict::OutOfBand && measured_mv) {
        w.ch(' ');
        w.volts(measured_mv);
    }
    return w.len();
}

}  // namespace k2::twin::present
