// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/provenance.hpp"

#include <algorithm>

#include "k2/core/strpack.hpp"
#include "k2/pd/emrec.hpp"

namespace k2::provenance {

namespace {
void put16(std::uint8_t* p, std::uint32_t v) { p[0] = std::uint8_t(v); p[1] = std::uint8_t(v >> 8); }
void put32(std::uint8_t* p, std::uint32_t v) { put16(p, v); put16(p + 2, v >> 16); }
std::uint16_t get16(const std::uint8_t* p) { return std::uint16_t(p[0] | p[1] << 8); }
std::uint32_t get32(const std::uint8_t* p) { return get16(p) | std::uint32_t(get16(p + 2)) << 16; }

// The USB highest speed code as parse_emarker reads it (pd.cpp): a code past the layout's top counts as the top; 5 = Thunderbolt.
std::uint8_t speed_code(const pd::Emarker& e) {
    if (e.num_vdos < 5) return 0;
    const bool svdm2 = ((e.raw_vdos[0] >> 13) & 3u) != 0;
    const std::uint8_t top = svdm2 && (!e.is_active || e.vdo_version >= 3) ? 4 : 2;
    const std::uint8_t c = std::min<std::uint8_t>(std::uint8_t(e.raw_vdos[4] & 7u), top);
    return e.vid == 0x8087 && c >= 2 ? 5 : c;
}
void cable_of(Prov& p, const pd::Emarker& e) {
    p.vid = e.vid; p.pid = e.pid;
    p.vdo1 = e.num_vdos >= 5 ? e.raw_vdos[4] : 0;
    p.vdo2 = e.vdo2_valid && e.num_vdos >= 6 ? e.raw_vdos[5] : 0;
    p.active = e.is_active; p.epr = e.epr_capable;
    p.max_a = e.max_current_a; p.max_v = e.max_voltage_v;
    p.speed = speed_code(e);
}
std::size_t put(char* out, std::size_t at, std::size_t cap, std::string_view s) {   // a packed K2_PSV literal too
    strpack::for_chars(s, [&](char ch) { if (at + 1 < cap) out[at++] = ch; });
    out[at < cap ? at : cap - 1] = 0;
    return at;
}
std::size_t put_u(char* out, std::size_t at, std::size_t cap, std::uint32_t v) {
    char d[10];
    unsigned n = 0;
    do { d[n++] = char('0' + v % 10); v /= 10; } while (v);
    while (n) at = put(out, at, cap, std::string_view(&d[--n], 1));
    return at;
}
}  // namespace

void encode(const Prov& p, std::span<std::uint8_t, kBytes> o) {
    std::fill(o.begin(), o.end(), std::uint8_t{0});
    o[0] = kVersion;
    o[1] = std::uint8_t(unsigned(p.seen) & 3u) | (p.active ? 4u : 0u) | (p.epr ? 8u : 0u) | (p.fw.dirty ? 16u : 0u) | (p.fw.known ? 32u : 0u);
    o[2] = p.fw.major; o[3] = p.fw.minor; o[4] = p.fw.patch;
    const std::uint32_t it = std::min<std::uint32_t>(p.fw.iter, 0xFFFFFFu);
    o[5] = std::uint8_t(it); o[6] = std::uint8_t(it >> 8); o[7] = std::uint8_t(it >> 16);
    put32(&o[8], p.fw.hash);
    put16(&o[12], p.vid); put16(&o[14], p.pid);
    put32(&o[16], p.vdo1); put32(&o[20], p.vdo2);
    o[24] = p.max_a; o[25] = p.max_v; o[26] = p.speed; o[27] = p.builtin;
    put16(&o[28], p.seq);
}

bool decode(std::span<const std::uint8_t> in, Prov& p) {
    if (in.size() != kBytes || in[0] != kVersion || (in[1] & 0xC0u) || in[26] > 5) return false;
    p = {};
    p.seen = Seen(in[1] & 3u);
    p.active = in[1] & 4u; p.epr = in[1] & 8u;
    p.fw.dirty = in[1] & 16u; p.fw.known = in[1] & 32u;
    p.fw.major = in[2]; p.fw.minor = in[3]; p.fw.patch = in[4];
    p.fw.iter = in[5] | std::uint32_t(in[6]) << 8 | std::uint32_t(in[7]) << 16;
    p.fw.hash = get32(&in[8]);
    p.vid = get16(&in[12]); p.pid = get16(&in[14]);
    p.vdo1 = get32(&in[16]); p.vdo2 = get32(&in[20]);
    p.max_a = in[24]; p.max_v = in[25]; p.speed = in[26]; p.builtin = in[27];
    p.seq = get16(&in[28]);
    return true;
}

Prov classify(const Facts& f, const FwId& fw) {
    Prov p;
    p.fw = fw;
    if (f.spoof_run && f.asked) {
        if (!f.answered) { p.seen = Seen::NoEmarker; return p; }
        p.seen = Seen::Spoof;
        p.builtin = f.builtin; p.seq = f.builtin ? 0 : f.seq;
        if (f.spoof && f.spoof->valid) cable_of(p, *f.spoof);
        return p;
    }
    if (f.real && f.real->valid) {
        p.seen = Seen::Emarker;
        cable_of(p, *f.real);
    } else if (f.kept_ma) {
        p.seen = Seen::Emarker;
        p.max_a = std::uint8_t(f.kept_ma / 1000u); p.max_v = std::uint8_t(f.kept_mv / 1000u);
    }
    return p;
}

std::size_t fw_short(const FwId& fw, char* out, std::size_t cap) {
    if (!fw.known) return put(out, 0, cap, "n/a");
    std::size_t at = put_u(out, 0, cap, fw.major);
    at = put(out, at, cap, ".");
    at = put_u(out, at, cap, fw.minor);
    at = put(out, at, cap, ".");
    at = put_u(out, at, cap, fw.patch);
    at = put(out, at, cap, "-");
    return put_u(out, at, cap, fw.iter);
}

std::size_t fw_long(const FwId& fw, char* out, std::size_t cap) {
    std::size_t at = fw_short(fw, out, cap);
    if (!fw.known) return at;
    at = put(out, at, cap, "-");
    constexpr char kHex[] = "0123456789abcdef";   // k2-plain: digit table
    for (int s = 28; s >= 0; s -= 4) at = put(out, at, cap, std::string_view(&kHex[(fw.hash >> s) & 15u], 1));
    return fw.dirty ? put(out, at, cap, K2_PSV("-dirty")) : at;
}

std::size_t cable_short(const Prov& p, char* out, std::size_t cap) {
    switch (p.seen) {
    case Seen::NotRead: return put(out, 0, cap, K2_PSV("Not read"));
    case Seen::NoEmarker: return put(out, 0, cap, K2_PSV("No e-marker"));
    case Seen::Spoof: {
        const std::size_t at = put(out, 0, cap, K2_PSV("Spoof "));
        return put(out, at, cap, p.builtin ? emrec::builtin_info(p.builtin - 1u).label : K2_PSV("clone"));
    }
    case Seen::Emarker: break;
    }
    std::size_t at = put_u(out, 0, cap, p.max_a);
    at = put(out, at, cap, "A ");
    at = put_u(out, at, cap, p.max_v);
    at = put(out, at, cap, "V");
    return p.epr ? put(out, at, cap, " EPR") : at;
}

}  // namespace k2::provenance
