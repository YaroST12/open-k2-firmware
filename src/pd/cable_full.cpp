// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/cable_full.hpp"
#include "k2/core/strpack.hpp"

namespace k2::cable_full {
namespace {

using emk_learn::Cls;
using emk_learn::Reply;
using emk_learn::Request;

enum class Got : std::uint8_t { Lost, Silent, Ack, Refused };

Got got(bool sent, std::uint32_t req0, const Reply& rep) {
    if (!sent) return Got::Lost;
    switch (emk_learn::classify(req0, rep)) {
        case Cls::None: return Got::Silent;
        case Cls::Ack: return Got::Ack;
        default: return Got::Refused;
    }
}

// Two SVIDs per data object, upper half first; a zero half ends the list.
void take_svids(const Reply& rep, Plug& p) {
    p.svids_ack = true;
    bool more = true;
    for (unsigned i = 1; i < rep.n && more; i++) {
        for (const std::uint32_t half : {rep.w[i] >> 16, rep.w[i] & 0xFFFFu}) {
            more = half != 0 && p.nsvid < kMaxSvids;
            if (!more) break;
            p.svid[p.nsvid++] = static_cast<std::uint16_t>(half);
        }
    }
}

}  // namespace

void begin(Cursor& c, Full& out) {
    c = {};
    out = {};
    out.valid = true;
}

bool request(const Cursor& c, const Full& out, emk_variant::Variant var, Request& req) {
    if (c.at == Ask::Done) return false;
    const bool p2 = c.at >= Ask::Id2;
    const Plug& p = p2 ? out.p2 : out.p1;
    std::uint16_t svid = 0xFF00;
    std::uint8_t cmd = 2;   // Discover SVIDs
    if (c.at == Ask::Id2) cmd = 1;
    else if (c.at == Ask::P1Modes || c.at == Ask::P2Modes) { svid = p.svid[c.i]; cmd = 3; }
    req = {};
    req.sop = p2 ? kSopDouble : kSopPrime;
    req.spec_rev = var.spec_rev;
    req.n = 1;
    req.w[0] = emk_learn::vdm_request(svid, cmd, var);
    return true;
}

// Discover SVIDs, then Discover Modes of each SVID listed, on SOP'; on an active cable Discover Identity on SOP'' and the same
// there. SOP' no longer acknowledged ends the read lost; on SOP'' nothing is fatal (the spec has no Discover Identity there: a
// refusal or silence is the normal answer).
void answer(Cursor& c, bool sent, std::uint32_t req0, const Reply& rep, bool active, Full& out) {
    const Got g = got(sent, req0, rep);
    const Ask after_p1 = active ? Ask::Id2 : Ask::Done;
    switch (c.at) {
    case Ask::P1Svids:
    case Ask::P2Svids: {
        const bool p2 = c.at == Ask::P2Svids;
        if (g == Got::Lost && !p2) c.lost = true;
        if (g != Got::Ack) { c.at = g == Got::Lost || p2 ? Ask::Done : after_p1; return; }
        Plug& p = p2 ? out.p2 : out.p1;
        take_svids(rep, p);
        c.i = 0;
        c.at = p.nsvid != 0 ? (p2 ? Ask::P2Modes : Ask::P1Modes) : (p2 ? Ask::Done : after_p1);
        return;
    }
    case Ask::P1Modes:
    case Ask::P2Modes: {
        const bool p2 = c.at == Ask::P2Modes;
        if (g == Got::Lost) { c.lost = !p2; c.at = Ask::Done; return; }
        Plug& p = p2 ? out.p2 : out.p1;
        if (g == Got::Ack && rep.n >= 2) {
            p.mode[c.i] = rep.w[1];
            p.mode_ack = static_cast<std::uint8_t>(p.mode_ack | (1u << c.i));
        }
        if (++c.i < p.nsvid) return;
        c.at = p2 ? Ask::Done : after_p1;
        return;
    }
    case Ask::Id2:
        if (g != Got::Ack) { c.at = Ask::Done; return; }
        out.id2_ack = true;
        out.id2_n = static_cast<std::uint8_t>(rep.n - 1u > out.id2.size() ? out.id2.size() : rep.n - 1u);
        for (unsigned i = 0; i < out.id2_n; i++) out.id2[i] = rep.w[1 + i];
        c.at = Ask::P2Svids;
        return;
    case Ask::Done: return;
    }
}

bool read(emk_learn::ExchangeFn fn, void* ctx, emk_variant::Variant var, bool active, Full& out) {
    Cursor c;
    begin(c, out);
    Request req;
    while (request(c, out, var, req)) {
        Reply rep;
        const bool sent = fn(ctx, req, rep);
        answer(c, sent, req.w[0], rep, active, out);
    }
    return !c.lost;
}

const char* u3_power_text(std::uint8_t code) {
    static constexpr const char* kText[] = {K2_P(">10mW"), K2_P("5-10mW"), K2_P("1-5mW"), K2_P("0.5-1mW"), K2_P("0.2-0.5mW"), K2_P("50-200uW"), K2_P("<50uW")};
    return code < 7 ? kText[code] : "?";
}

ActiveExtra decode_active_extra(std::uint32_t v, bool v13) {
    ActiveExtra a;
    a.optical = v13 && (v >> 10 & 1u);
    a.retimer = v13 && (v >> 9 & 1u);
    a.usb2 = !(v >> 5 & 1u);
    a.usb32 = !(v >> 4 & 1u);
    a.hub_hops = static_cast<std::uint8_t>(v >> 6 & 3u);
    a.u3_via_u3s = v >> 11 & 1u;
    a.asym = v >> 1 & 1u;
    return a;
}

Tbt decode_tbt(std::uint32_t v) {
    Tbt t;
    t.tbt_mode = v & 1u;
    t.speed = static_cast<std::uint8_t>(v >> 16 & 7u);
    t.rounded = v >> 19 & 1u;
    t.optical = v >> 21 & 1u;
    t.retimer = v >> 22 & 1u;
    t.uni_training = v >> 23 & 1u;
    t.active = v >> 25 & 1u;
    return t;
}

const char* tbt_speed_text(std::uint8_t speed) {
    switch (speed) {
        case 1: return "USB3";
        case 2: return "10G";
        case 3: return K2_P("10/20G");
        default: return "?";
    }
}

Dp decode_dp(std::uint32_t v) {
    Dp d;
    d.rate = static_cast<std::uint8_t>(v >> 2 & 15u);
    d.uhbr13_5 = v >> 26 & 1u;
    d.cable = static_cast<std::uint8_t>(v >> 28 & 3u);
    d.pins = static_cast<std::uint8_t>(((v >> 8) | (v >> 16)) & 0x3Fu);
    return d;
}

const char* dp_rate_text(const Dp& d) {
    switch (d.rate) {
        case 1: return "HBR3";
        case 2: return d.uhbr13_5 ? K2_P("UHBR13.5") : K2_P("UHBR10");
        case 3: return K2_P("UHBR20");
        default: return "";
    }
}

const char* dp_cable_text(std::uint8_t cable) {
    static constexpr const char* kText[] = {K2_P("passive"), K2_P("retimer"), K2_P("redriver"), K2_P("optical")};
    return kText[cable & 3];
}

}  // namespace k2::cable_full
