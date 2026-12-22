// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_emarker.hpp"
#include "k2/core/strpack.hpp"
#include <cstring>

namespace k2 {

namespace {
enum Kind : uint8_t { Vendor, Vid, Pid, HwFw, Length, Latency, Term, Xid, Sop, Temp, Usb4, Tbt, Vdo };

// Row kinds in display order; raw VDOs (one row each) come last.
int layout(const pd::Emarker &e, bool tbt, uint8_t *kinds) {
    int n = 0;
    kinds[n++] = Vendor; kinds[n++] = Vid; kinds[n++] = Pid; kinds[n++] = HwFw;
    kinds[n++] = Length; kinds[n++] = Latency; kinds[n++] = Term; kinds[n++] = Xid; kinds[n++] = Sop;
    if (e.vdo2_valid) { kinds[n++] = Temp; kinds[n++] = Usb4; }
    if (tbt) kinds[n++] = Tbt;
    const int vdos = e.num_vdos > 6 ? 6 : e.num_vdos;
    for (int i = 0; i < vdos && n < kEmKvMax; i++) kinds[n++] = Vdo;
    return n;
}

// "<10 ns (~1 m)" -> "<10 ns": the text before the bracket.
void latency_short(const char *s, StrBuf<20> &out) {
    if (!s) { out.fmt<"n/a">(); return; }
    for (; *s && *s != '('; s++)
        if (!(*s == ' ' && s[1] == '(')) out.put_char(*s);
}
}  // namespace

void emarker_amps_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uA">(e.max_current_a); }
void emarker_volts_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uV">(e.max_voltage_v); }
void emarker_watts_text(const pd::Emarker &e, StrBuf<8> &out) { out.fmt<"%uW">(e.max_power_w); }

void emarker_speed_pill(const pd::Emarker &e, StrBuf<12> &out) {
    const char *s = e.speed_str ? e.speed_str : "USB 2.0";   // k2-plain: strncmp below
    if (!std::strncmp(s, "Thunderbolt", 11)) out.fmt<"TBT">();
    else if (!std::strncmp(s, "USB 3.2 Gen1", 12)) out.fmt<"USB3.2 G1">();
    else if (!std::strncmp(s, "USB 3.2 Gen2", 12)) out.fmt<"USB3.2 G2">();
    else if (!std::strncmp(s, "USB4 Gen3", 9)) out.fmt<"USB4 G3">();
    else if (!std::strncmp(s, "USB4 Gen4", 9)) out.fmt<"USB4 G4">();
    else out.fmt<"USB2.0">();
}

int emarker_kv_count(const pd::Emarker &e, bool tbt) {
    uint8_t k[kEmKvMax];
    return layout(e, tbt, k);
}

void emarker_kv(const pd::Emarker &e, bool tbt, int i, StrBuf<12> &key, StrBuf<20> &val) {
    uint8_t k[kEmKvMax];
    const int n = layout(e, tbt, k);
    if (i < 0 || i >= n) return;
    switch (k[i]) {
    case Vendor: key.fmt<"Vendor">(); val.put(pd::vendor_known(e.vendor_str.view()) ? e.vendor_str.c_str() : K2_P("n/a")); break;
    case Vid: key.fmt<"VID">(); val.put_hex(e.vid, 4); break;
    case Pid: key.fmt<"PID">(); val.put_hex(e.pid, 4); break;
    case HwFw: key.fmt<"HW/FW">(); val.fmt<"%u / %u">(e.hw_rev, e.fw_rev); break;
    case Length:
        key.fmt<"Length">();
        if (e.latency_code >= 1 && e.latency_code <= 7) val.fmt<"~%u m">(e.latency_code);
        else if (e.latency_code == 8) val.fmt<">7 m">();
        else val.fmt<"n/a">();
        break;
    case Latency: key.fmt<"Latency">(); latency_short(e.latency_str, val); break;
    case Term:
        key.fmt<"Term">();
        val.put(e.termination == 1 ? K2_R("VCONN req") : e.termination == 2 ? K2_R("active 1") : e.termination == 3 ? K2_R("active 2") : K2_R("passive"));
        break;
    case Xid: key.fmt<"XID">(); val.put_hex(e.xid, 8); break;
    case Sop:
        key.fmt<"SOP">();
        val.fmt<"%s%s">(e.sop == 2 ? K2_R("''") : K2_R("'"), e.spec_rev == 1 ? K2_R(" PD2.0") : K2_R(" PD3.x"));
        break;
    case Temp: key.fmt<"Temp">(); val.fmt<"%u/%uC">(e.max_temp_c, e.shutdown_temp_c); break;
    case Usb4:
        key.fmt<"USB4">();
        val.fmt<"%s%uln">(e.usb4_supported ? K2_R("yes ") : K2_R("no "), e.usb_lanes);
        break;
    case Tbt: key.fmt<"TBT">(); val.fmt<"SVID 8087">(); break;
    default: {
        int idx = 0;
        for (int j = 0; j < i; j++) if (k[j] == Vdo) idx++;
        key.fmt<"VDO%u">(static_cast<uint32_t>(idx));
        val.put_hex(e.raw_vdos[idx], 8);
    }
    }
}

}  // namespace k2
