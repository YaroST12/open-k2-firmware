// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2 screen's compact diagnosis, see k2/pd/diag_screen.hpp. The finding fields (a, b, c, d) mean what diag.cpp's
// evaluate() puts in them; the full-line texts in diag.cpp title() / note() are the reference for each code.
#include "k2/pd/diag_screen.hpp"

#include <cstring>

#include "k2/core/strpack.hpp"
#include "k2/pd/diag_out.hpp"
#include "k2/pd/pd_spec_timing.hpp"

namespace k2::pd::diag::screen {
namespace {

using detail::Out;

constexpr unsigned kReject = 4, kWait = 12, kNotSupported = 16;   // control message types (a swap's answer)
constexpr std::uint16_t kSvidDp = 0xFF01;

std::uint32_t un(std::int32_t v) { return v < 0 ? 0 : std::uint32_t(v); }

// The fixed label of a finding (<= kLabelChars): the same words every time, the numbers go to the note.
// Dynamic labels (OverDraw, Draw, SwapRefused, ModeNak) keep nullptr in kLabels and format below.
constexpr const char* kLabels[] = {
    K2_P("Power short"),      K2_P("Mismatch flagged"), K2_P("No mismatch flag"), nullptr,
    K2_P("Pinned at limit"),  nullptr,                  K2_P("Draw reduced"),     K2_P("5V contract only"),
    K2_P("Contract unseen"),  K2_P("No contract"),      K2_P("K2 is the sink"),   K2_P("Hard reset"),
    K2_P("Soft reset"),       K2_P("Re-attached"),      K2_P("Request rejected"), K2_P("Answered Wait"),
    K2_P("Many Requests"),    K2_P("No Accept"),        K2_P("Accept late"),      K2_P("No PS_RDY"),
    K2_P("PS_RDY late"),      K2_P("Offer unanswered"), K2_P("VBUS low"),         K2_P("VBUS high"),
    K2_P("VBUS lost"),        K2_P("Input cuts out"),   K2_P("Sustained over"),   K2_P("No GoodCRC"),
    K2_P("Retries"),          K2_P("K2 send failed"),   K2_P("Garbled frames"),   nullptr,
    nullptr,                  K2_P("Enter_USB NAK"),    K2_P("EPR entry failed"), K2_P("Cable caps 3A"),
    K2_P("VDM repeats"),      K2_P("Cable silent"),     K2_P("Capture gap"),
};
static_assert(std::size(kLabels) == static_cast<std::size_t>(Code::CaptureGap) + 1);

const char* label(const Finding& f) {
    if (const char* s = kLabels[static_cast<std::size_t>(f.code)]) return s;
    switch (f.code) {
    case Code::OverDraw:
        return (f.d & 3) == 3 ? K2_P("Over: drop+reset") : f.d & 1 ? K2_P("Over, VBUS fell")
                                                         : f.d & 2 ? K2_P("Over, hard reset")
                                                                   : K2_P("Over contract");
    case Code::SwapRefused:
        if (f.a == 1) return f.b ? K2_P("Won't take power") : K2_P("Won't give power");
        return f.a == 2 ? K2_P("DR_Swap refused") : f.a == 4 ? K2_P("VCONN refused") : K2_P("FR_Swap refused");
    case Code::ModeNak:
        return f.a & 1 ? K2_P("DP mode refused") : f.a & 2 ? K2_P("TBT mode refused") : K2_P("Mode refused");
    default: return "?";
    }
}

constexpr std::uint32_t code_lo(Code c) { return unsigned(c) < 32 ? (1u << unsigned(c)) : 0u; }
constexpr std::uint32_t code_hi(Code c) { return unsigned(c) >= 32 ? (1u << (unsigned(c) - 32)) : 0u; }
constexpr bool has_code(std::uint32_t lo, std::uint32_t hi, Code c) {
    const unsigned i = unsigned(c);
    return (((i < 32 ? lo : hi) >> (i & 31)) & 1u) != 0;
}

// Findings whose t_ms is the moment the event happened (the tail shows it). The others carry the contract's or the
// Request's time, or none: a tail there would read as "it happened at 0:00".
bool timed(Code c) {
    constexpr std::uint32_t kLo =
        code_lo(Code::MismatchFlag) | code_lo(Code::OverDraw) | code_lo(Code::DrawReduced) | code_lo(Code::HardReset) |
        code_lo(Code::SoftReset) | code_lo(Code::Reattach) | code_lo(Code::Rejected) | code_lo(Code::NoAccept) |
        code_lo(Code::NoPsRdy) | code_lo(Code::VbusLow) | code_lo(Code::VbusHigh) | code_lo(Code::VbusLost) |
        code_lo(Code::InputCuts) | code_lo(Code::OverSustained) | code_lo(Code::SwapRefused);
    constexpr std::uint32_t kHi = code_hi(Code::ModeNak);
    return has_code(kLo, kHi, c);
}

// The tail time, <= kTailChars: m:ss below an hour, then "1h05m" / "12h05m", from 100 h whole hours.
void tail_clock(Out& o, std::uint32_t ms) {
    const std::uint32_t t = ms / 1000;
    if (t < 3600) { o.clock(ms); return; }
    o.u(t / 3600); o.c('h');
    if (t / 3600 < 100) { o.two(t / 60 % 60); o.c('m'); }
}

const char* vdm_cmd(std::uint32_t key) {   // <= 17 characters
    static constexpr const char* kBasic[] = {
        K2_P("Discover_Identity"), K2_P("Discover_SVIDs"), K2_P("Discover_Modes"),
        K2_P("Enter_Mode"),        K2_P("Exit_Mode"),      K2_P("Attention"),
    };
    const unsigned cmd = key & 0x1F, svid = key >> 8;
    if (cmd >= 1 && cmd <= std::size(kBasic)) return kBasic[cmd - 1];
    if (cmd == 16) return svid == kSvidDp ? K2_P("DP Status") : K2_P("VDM 16");
    if (cmd == 17) return svid == kSvidDp ? K2_P("DP Configure") : K2_P("VDM 17");
    return K2_P("VDM request");
}
const char* vdm_answer(std::uint32_t a) {
    static constexpr const char* kAns[] = {"ACK", "NAK", "BUSY", "Not_Supported"};   // k2-plain: strlen measured (VdmLoop note)
    return (a >= 1 && a <= std::size(kAns)) ? kAns[a - 1] : "no answer";             // k2-plain: strlen measured
}

// The count: "3 times" (the tail shows the first time, so the note does not repeat it).
void times(Out& o, const Finding& f) { o.u(un(f.a)); o.s(f.a == 1 ? K2_P(" time") : K2_P(" times")); }

void note(const Report& r, const Finding& f, Out& o) {
    switch (f.code) {
    case Code::PowerShort:   // "needs 65W (twin), gets 60W" (the offer's top)
        o.s(K2_P("needs ")); o.watts(f.a);
        o.s(r.need_from == NeedFrom::SinkCaps ? K2_P(" (caps)") : r.need_from == NeedFrom::Skedb ? K2_P(" (PDP)") : K2_P(" (twin)"));
        o.s(K2_P(", gets ")); o.watts(f.b);
        break;
    case Code::MismatchFlag: o.s(K2_P("set in its Request")); break;
    case Code::NoMismatchFlag: o.s(K2_P("took ")); o.volts(f.a); o.amps(f.b); o.s(K2_P(", bit not set")); break;
    case Code::OverDraw: {   // "6.05A on 3.25A, 48 bursts" / "for 7.9s" / ", 40% of time"
        o.amps(f.a); o.s(" on "); o.amps(f.b);
        const unsigned bursts = un(f.c) >> 8 & 0xFF, hi = un(f.d) >> 12 & 0x3FF;
        if (bursts > 1) { o.s(", "); o.u(bursts); o.s(K2_P(" bursts")); }
        else if (bursts) { o.s(K2_P(" for ")); o.u(hi / 10); o.c('.'); o.u(hi % 10); o.c('s'); }
        else { o.s(", "); o.u(un(f.c) & 0xFF); o.s(K2_P("% of time")); }
        break;
    }
    case Code::Pinned: o.amps(f.a); o.s(K2_P(" pinned, ")); o.u(un(f.b)); o.s(K2_P("% of ")); o.dur(un(f.c)); break;
    case Code::Draw:
        if (f.a) { o.s("on "); o.volts(f.a); o.amps(f.b); }
        else { o.s("at "); o.volts(r.vbus_mv); }
        o.s(K2_P(", peak ")); o.amps(r.peak_ma);
        break;
    case Code::DrawReduced:
        o.amps(f.a); o.s(" to "); o.amps(f.b);
        if (f.c > 1) { o.s(", "); o.u(un(f.c)); o.c('x'); }
        o.s(f.d ? K2_P(", no PD") : K2_P(", with PD"));
        break;
    case Code::FiveVoltOnly: o.s(K2_P("offer ")); o.volts(f.a); o.s(K2_P(", device ")); o.volts(f.b); break;
    case Code::ContractUnseen:
        if (f.b) { o.s(K2_P("VBUS ")); o.volts(f.a); o.s(K2_P(" when the K2 saw it")); }
        else o.s(K2_P("no VBUS reading"));
        break;
    case Code::NoContract: o.s(K2_P("VBUS ")); o.volts(f.a); o.s(K2_P(", no Accept/PS_RDY")); break;
    case Code::ActiveSink:
        if (f.a) { o.volts(f.a); o.amps(f.b); }
        else { o.s("PDO "); o.u(un(f.c)); }
        o.s(K2_P(" contract, no load"));
        break;
    case Code::HardReset: case Code::Rejected: case Code::NoPsRdy: times(o, f); break;
    case Code::SoftReset:
        times(o, f);
        if (f.b) { o.s(", "); o.u(un(f.b)); o.s(K2_P(" by K2")); }
        break;
    case Code::Reattach: times(o, f); o.s(K2_P(", CC back")); break;
    case Code::NoAccept: times(o, f); o.s(K2_P(", no answer")); break;
    case Code::WaitLoop: o.u(un(f.a)); o.s(K2_P("x, the source said retry")); break;
    case Code::ManyRequests: o.u(un(f.a)); o.s(K2_P(" fixed, by the device")); break;
    case Code::LateAccept: o.u(un(f.a)); o.s(K2_P("ms, limit ")); o.u(spec::kAcceptLimitMs); o.s("ms"); break;
    case Code::LatePsRdy:
        o.u(un(f.a)); o.s(K2_P("ms, limit ")); o.u(f.b ? spec::kPsTransitionEprMaxMs : spec::kPsTransitionMaxMs); o.s("ms");
        break;
    case Code::CapsUnanswered: o.u(un(f.a)); o.s(K2_P("x, no GoodCRC or Request")); break;
    case Code::VbusLow:   // "18.45V on 20V -8% at 0.89A"
        o.volts2(f.a); o.s(" on "); o.volts(f.b);
        if (f.b > 0) { o.s(" -"); o.u((un(f.b - f.a) * 100 + un(f.b) / 2) / un(f.b)); o.c('%'); }
        o.s(o.n + 10 <= kNoteChars ? " at " : " "); o.amps(f.c);   // "at" only while the widest current still fits
        break;
    case Code::VbusHigh: o.volts2(f.a); o.s(" on "); o.volts(f.b); o.s(K2_P(" contract")); break;
    case Code::VbusLost:   // the source cut out: CC stayed attached
        if (f.c && f.b * 1000 > f.c * 1050) { o.s(K2_P("CC on; drew ")); o.amps(f.b); o.s(" on "); o.amps(f.c); }
        else o.s(K2_P("CC still attached"));
        break;
    case Code::InputCuts: o.s(K2_P("0mA in ")); o.u(un(f.a)); o.s(" of "); o.u(un(f.b)); o.s(K2_P(" windows")); break;
    case Code::OverSustained:   // "3.89A on 3.25A, 83% of 20s"
        o.amps(f.a); o.s(" on "); o.amps(f.b); o.s(", "); o.u(un(f.c) >> 16); o.s(o.n + 10 <= kNoteChars ? K2_P("% of ") : "% "); o.dur(un(f.d));
        break;
    case Code::NoGoodCrc: o.u(un(f.a)); o.s(K2_P(" SOP frames unacknowledged")); break;
    case Code::Retries: o.u(un(f.a)); o.s(K2_P(" frames sent again")); break;
    case Code::TxFail: o.u(un(f.a)); o.s(K2_P(" sends, no GoodCRC on SOP")); break;
    case Code::RxBad: o.u(un(f.a)); o.s(K2_P(" frames, unknown token")); break;
    case Code::SwapRefused:
        if (f.a == 1) {   // "PR_Swap rejected; 20V source" / "PR_Swap unanswered; stays sink"
            const unsigned t = un(f.c);
            o.s(K2_P("PR_Swap "));
            o.s(t == kReject ? K2_P("rejected") : t == kWait ? "Wait" : t == kNotSupported ? K2_P("unsupported") : K2_P("no reply"));
            if (f.b) { o.s(K2_P("; src ")); o.milli(f.d ? f.d : 5000, 0); o.s("V"); }
            else o.s(K2_P("; stays sink"));
        } else {
            o.s(f.a == 2 ? K2_P("DR_Swap") : f.a == 4 ? K2_P("VCONN_Swap") : K2_P("FR_Swap")); o.s(K2_P(" not accepted"));
        }
        break;
    case Code::ModeNak: o.s(f.b ? K2_P("cable plug NAKed Enter_Mode") : K2_P("Enter_Mode answered NAK")); break;
    case Code::EnterUsbRefused: o.s(K2_P("not accepted by the other end")); break;
    case Code::EprFailed: o.s(K2_P("Enter_Failed, reason ")); o.u(un(f.a)); break;
    case Code::CableCap: o.s(K2_P("e-marker 3A, wants ")); o.amps(f.a); break;
    case Code::VdmLoop: {   // "Discover_SVIDs 5x, ACK" (the answer only when it fits)
        o.s(vdm_cmd(un(f.a))); o.c(' '); o.u(un(f.b)); o.c('x');
        const char* a = vdm_answer(un(f.c));
        if (o.n + 2 + std::strlen(a) <= kNoteChars) { o.s(", "); o.s(a); }
        break;
    }
    case Code::CableSilent: o.s(K2_P("Discover_Identity ")); o.u(un(f.a)); o.s(K2_P("x, no ID")); break;
    case Code::CaptureGap: o.u(un(f.a)); o.s(f.a == 1 ? K2_P(" frame not decoded") : K2_P(" frames not decoded")); break;
    }
}

// The healthy lines, in the full text's order (diag.cpp line()).
unsigned healthy_count(const Report& r) {
    return unsigned(r.quiet_contract && r.quiet_link) + unsigned(r.quiet_quality && r.band_checked) + unsigned(r.quiet_roles);
}

void lanes_note(const Report& r, Out& o) {   // "unobserved; PD: USB4 TBT DP D"
    const auto& l = r.lanes;
    o.s(K2_P("unobserved; PD: "));
    bool any = false;
    auto sep = [&] { if (any) o.c(' '); any = true; };
    if (l.eusb) { sep(); o.s(l.usb_mode == 2 ? "USB4" : l.usb_mode == 1 ? "USB3" : "USB2"); }
    if (l.tbt) { sep(); o.s("TBT"); }
    if (l.dp) {
        sep();
        if (!l.eusb && !l.tbt && !l.dp_pin) o.s(K2_P("DP alt mode"));
        else { o.s("DP"); if (l.dp_pin) { o.c(' '); o.c(l.dp_pin); } }
    }
    if (!any) o.s(K2_P("no alt mode"));
}

const char* power_word(std::uint8_t p) {   // <= 12 characters
    switch (p) {
    case kPowerShort: return K2_P("power short");
    case kPowerOk: return K2_P("power OK");
    case kPowerUnknown: return K2_P("need unknown");
    case kPowerUnseen: return K2_P("not observed");
    case kPowerNone: return K2_P("no contract");
    case kPowerActive: return K2_P("K2 is sink");
    case kPowerOver: return K2_P("over draw");
    default: return "";
    }
}

}  // namespace

unsigned row_count(const Report& r) { return r.empty ? 0 : r.n + healthy_count(r) + 1; }

bool row(const Report& r, unsigned idx, Row& out) {
    out = Row();
    if (idx >= row_count(r)) return false;
    Out lb{out.label}, nt{out.note};
    lb.tight = nt.tight = true;
    if (idx < r.n) {
        const Finding& f = r.f[idx];
        out.sev = f.sev;
        if (f.code == Code::Draw) { lb.s(K2_P("Draw ")); lb.watts(f.c); }
        else lb.s(label(f));
        note(r, f, nt);
        if (timed(f.code) && f.t_ms) { Out t{out.tail}; tail_clock(t, f.t_ms); }
        return true;
    }
    idx -= r.n;
    out.sev = Sev::Ok;
    if (r.quiet_contract && r.quiet_link && idx-- == 0) { lb.s(K2_P("No resets")); nt.s(K2_P("no resets, retries or rejects")); return true; }
    if (r.quiet_quality && r.band_checked && idx-- == 0) { lb.s(K2_P("VBUS in band")); nt.s(K2_P("within 5% of the contract")); return true; }
    if (r.quiet_roles && idx-- == 0) { lb.s(K2_P("No refusals")); nt.s(K2_P("no refused swaps or modes")); return true; }
    out.lanes = true;
    lb.s(K2_P("Data lanes"));
    lanes_note(r, nt);
    return true;
}

void verdict(const Report& r, std::span<char> out) {
    Out o{out};
    o.tight = true;
    if (!out.empty()) out[0] = 0;
    if (r.empty) { o.s(K2_P("No PD session yet")); return; }
    if (r.no_pd) { o.s(K2_P("No PD seen, VBUS ")); o.volts(r.vbus_mv); return; }
    o.s(r.link == 2 ? K2_P("Link unstable, ") : r.link == 1 ? K2_P("Link degraded, ") : K2_P("Link OK, "));
    o.s(power_word(r.power));
}

Sev worst(const Report& r) {
    Sev w = Sev::Ok;
    for (unsigned i = 0; i < r.n; i++) if (r.f[i].sev < w) w = r.f[i].sev;
    return w;
}

bool names_top_finding(const Report& r) { return !r.empty && !r.no_pd && r.n && r.f[0].sev <= Sev::Warn; }

bool is_event(Code c) {
    constexpr std::uint32_t kLo =
        code_lo(Code::OverDraw) | code_lo(Code::OverSustained) | code_lo(Code::InputCuts) | code_lo(Code::HardReset) |
        code_lo(Code::SoftReset) | code_lo(Code::Reattach) | code_lo(Code::Rejected) | code_lo(Code::WaitLoop) |
        code_lo(Code::ManyRequests) | code_lo(Code::NoAccept) | code_lo(Code::LateAccept) | code_lo(Code::NoPsRdy) |
        code_lo(Code::LatePsRdy) | code_lo(Code::VbusLow) | code_lo(Code::VbusHigh) | code_lo(Code::VbusLost) |
        code_lo(Code::NoGoodCrc) | code_lo(Code::Retries) | code_lo(Code::TxFail) | code_lo(Code::RxBad);
    constexpr std::uint32_t kHi = code_hi(Code::ModeNak) | code_hi(Code::EnterUsbRefused) | code_hi(Code::EprFailed);
    return has_code(kLo, kHi, c);
}

void word(const Report& r, std::span<char> out, Sev& sev, std::uint16_t hide) {
    Out o{out};
    if (!out.empty()) out[0] = 0;
    sev = Sev::Ok;
    if (r.empty) { o.s(K2_P("No PD session")); return; }
    if (r.no_pd) { o.s(K2_P("No PD seen")); return; }
    for (unsigned i = 0; i < r.n && r.f[i].sev <= Sev::Warn; i++) {   // findings are ranked: the first shown is the worst
        if (i < 16 && (hide >> i & 1u)) continue;
        sev = r.f[i].sev;
        Row w;
        row(r, i, w);
        o.s(w.label.data());
        return;
    }
    static constexpr const char* kPow[] = {
        K2_P("Link healthy"), K2_P("Contract unseen"), K2_P("No contract"), K2_P("K2 is the sink"),
    };
    o.s((r.power >= kPowerUnknown && r.power <= kPowerActive) ? kPow[r.power - kPowerUnknown] : K2_P("Healthy"));
}

}  // namespace k2::pd::diag::screen
