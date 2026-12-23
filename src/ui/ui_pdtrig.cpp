// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/ui_pdtrig.hpp"
#include "k2/pd/pd_probe.hpp"

#include <algorithm>

#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_wizard.hpp"

namespace k2 {

namespace {
inline void put_volts(StrBufBase &s, uint32_t mv) {
    if (mv % 1000 == 0) s.put_u32(mv / 1000);
    else if (mv % 100 == 0) s.put_fixed(static_cast<int32_t>(mv), 1);
    else if (mv % 10 == 0) s.put_fixed(static_cast<int32_t>(mv), 2);
    else s.put_fixed(static_cast<int32_t>(mv), 3);
}
}  // namespace

bool trigger_needs_confirm(const pd::SourceCaps &caps, pd::Choice c, uint32_t cap_mv) {
    if (c.pos == 0) return false;  // reading the EPR list changes no voltage
    const pd::Plan p = pd::plan_request(caps, c, cap_mv, c.pos >= 8);
    return p.err == pd::Err::Ok && p.mv > pd::kVsafe5vMv;
}

// ---- Identify rows ----

namespace {
void add(IdRow *rows, int &n, RowTone tone, auto &&fill) {
    if (n >= kMaxIdRows) return;
    rows[n].text.clear();
    rows[n].tone = tone;
    fill(rows[n].text);
    n++;
}
}  // namespace

void identify_status_text(const pd::IdStatus &st, StrBuf<24> &out) {
    switch (st.state) {
        case pd::IdState::Idle: out.fmt<"OK: identify device">(); break;
        case pd::IdState::Running: out.fmt<"%s...">(pd::id_step_name(st.step)); break;
        case pd::IdState::Done:
            if (!st.ok_mask) out.fmt<"Device didn't answer">();
            else out.fmt<"Done, %u">(__builtin_popcount(st.ok_mask))   // of the steps it asked (PD 2.0 asks 4)
                     .fmt<"/%u answered">(__builtin_popcount(st.ok_mask | st.skipped_mask));
            break;
        case pd::IdState::Aborted: {
            out.fmt<"Aborted: ">();
            switch (st.why) {
                case pd::IdWhy::Detached: out.fmt<"unplugged">(); break;
                case pd::IdWhy::HardReset: out.fmt<"hard reset">(); break;
                case pd::IdWhy::Stopped: out.fmt<"stopped">(); break;
                default: out.fmt<"link dropped">(); break;
            }
            break;
        }
    }
}

void identify_result_text(const pd::IdStatus &st, StrBuf<64> &out) {
    if (!st.skipped_mask) { out.fmt<"Identified">(); return; }
    out.fmt<"No reply:">();
    bool first = true;
    for (unsigned b = 0; b < 6; b++)
        if (st.skipped_mask & (1u << b)) {
            out.fmt<"%s%s">(first ? K2_R(" ") : K2_R(", "), pd::id_step_short(static_cast<pd::IdStep>(b)));
            first = false;
        }
}

int identify_rows(const pd::IdStatus &st, const pd::VdmInfo &vdm, IdRow *rows) {
    int n = 0;
    const pd::Identity &id = vdm.identity;
    if (id.valid) {
        add(rows, n, RowTone::Head, [](StrBufBase &s) { s.fmt<"-- Identity --">(); });
        // "VID xxxx " leaves 13 of the row's 22 cells: a longer name takes a row of its own, never a cut.
        if (pd::real_vid(id.vid)) {
            const std::string_view vendor = pd::vendor_known(id.vendor.view()) ? id.vendor.view() : std::string_view("n/a");
            const bool beside = vendor.size() <= 13;
            add(rows, n, RowTone::Value, [&](StrBufBase &s) { s.fmt<"VID %x4">(id.vid); if (beside) s.fmt<" %s">(vendor); });
            if (!beside) add(rows, n, RowTone::Value, [&](StrBufBase &s) { s.put(vendor); });
            add(rows, n, RowTone::Text, [&](StrBufBase &s) { s.fmt<"PID %x4 bcd %x4">(id.pid, id.bcd); });
        } else {   // 0 / FFFF is no identity: the ids are never printed
            add(rows, n, RowTone::Value, [](StrBufBase &s) { s.fmt<"VID none">(); });
            add(rows, n, RowTone::Text, [&](StrBufBase &s) { s.fmt<"bcd %x4">(id.bcd); });
        }
        if (id.model) add(rows, n, RowTone::Value, [&](StrBufBase &s) { s.put(id.model); });
    } else if (st.state == pd::IdState::Done) {
        add(rows, n, RowTone::Dim, [](StrBufBase &s) { s.fmt<"No identity answer">(); });
    }
    const int svids = std::min<int>(vdm.num_svids, 4);
    for (int i = 0; i < svids; i++) {
        const pd::VendorName nm = pd::svid_name(vdm.svids[i]);
        const bool beside = nm.view().size() <= 12;   // "SVID xxxx " leaves 12 of 22; a longer name takes its own row
        add(rows, n, RowTone::Text, [&](StrBufBase &s) { s.fmt<"SVID %x4">(vdm.svids[i]); if (beside) s.fmt<" %s">(
            nm.c_str()); });
        if (!beside) add(rows, n, RowTone::Text, [&](StrBufBase &s) { s.put(nm.view()); });
    }
    if (st.num_sink_pdos) {
        add(rows, n, RowTone::Head, [](StrBufBase &s) { s.fmt<"-- Sink wants --">(); });
        for (int i = 0; i < st.num_sink_pdos; i++) {
            const pd::Pdo p = pd::decode_pdo(st.sink_pdos[i]);
            add(rows, n, RowTone::Text, [&](StrBufBase &s) {
                s.fmt<"%u %s">(i + 1,
                    p.type == pd::PdoType::Fixed ? K2_R("PD ") : p.type == pd::PdoType::Pps ? K2_R("PPS ") : p.type == pd::PdoType::Avs ? K2_R("AVS ") : K2_R("VAR "));
                if (p.type == pd::PdoType::Pps || p.type == pd::PdoType::Avs) { put_volts(s, p.min_mv); s.put_char('-'); }
                put_volts(s, p.max_mv);
                s.put_char('V');
                if (p.max_ma) { s.put_char(' ').put_fixed(int32_t(p.max_ma), 1, 0).put_char('A'); }
            });
        }
    }
    if (st.revision) {
        add(rows, n, RowTone::Text, [&](StrBufBase &s) {
            s.fmt<"PD %r ver %r">(st.revision >> 24, st.revision >> 16);
        });
    }
    if (st.ok_mask & (1u << unsigned(pd::IdStep::Status))) add(rows, n, RowTone::Text, [](StrBufBase &s) { s.fmt<"Status: answered">(); });
    if (st.skipped_mask) {
        add(rows, n, RowTone::Head, [](StrBufBase &s) { s.fmt<"-- No reply --">(); });
        for (unsigned b = 0; b < 6; b++)
            if (st.skipped_mask & (1u << b))
                add(rows, n, RowTone::Dim, [&](StrBufBase &s) { s.put(pd::id_step_short(static_cast<pd::IdStep>(b))); });
    }
    return n;
}

namespace {
template <size_t N>
void put_cut(StrBuf<N> &s, const char *t, size_t max) {
    size_t i = 0;
    if (t) strpack::for_chars(t, [&](char c) { if (i++ < max) s.put_char(c); });
}
constexpr int kIdSvids = 4;
// Rows for the decoded product type and the USB role, each only when the ID header says something.
int kv_extra(const pd::Identity &id) {
    return (*pd::id_product_type(id.id_header) ? 1 : 0) + (*pd::id_usb_role(id.id_header) ? 1 : 0);
}
}

bool identify_card(const pd::IdStatus &st, const pd::VdmInfo &vdm, IdCard &out) {
    out = IdCard{};
    const pd::Identity &id = vdm.identity;
    if (st.state != pd::IdState::Done || !id.valid) return false;
    put_cut(out.name, id.model ? id.model : !id.vendor.empty() ? id.vendor.c_str() : K2_P("Device"), pd::kVendorMax);
    put_cut(out.vendor, id.vendor.c_str(), pd::kVendorMax);
    if (st.revision) out.pd.fmt<"PD %r">(st.revision >> 24);
    uint32_t best = 0;
    int bi = -1;
    for (int i = 0; i < st.num_sink_pdos; i++) {
        const pd::Pdo p = pd::decode_pdo(st.sink_pdos[i]);
        const uint32_t w = p.max_mv / 100 * (p.max_ma / 10);   // 0.1 V * 10 mA steps, enough to rank
        if (bi < 0 || w > best) { best = w; bi = i; }
    }
    if (bi >= 0) {
        const pd::Pdo p = pd::decode_pdo(st.sink_pdos[bi]);
        out.wants.fmt<"wants ">();
        put_volts(out.wants, p.max_mv);
        out.wants.put_char('V');
        if (p.max_ma) out.wants.put_char(' ').put_fixed(int32_t(p.max_ma), 1, 0).put_char('A');
    }
    return true;
}

int identify_kv_count(const pd::IdStatus &, const pd::VdmInfo &vdm) {
    return 2 + kv_extra(vdm.identity) + std::min<int>(vdm.num_svids, kIdSvids);
}

void identify_kv(const pd::IdStatus &, const pd::VdmInfo &vdm, int i, StrBuf<12> &key, StrBuf<16> &val) {
    const int svids = std::min<int>(vdm.num_svids, kIdSvids);
    const pd::Identity &id = vdm.identity;
    const char *type = pd::id_product_type(id.id_header), *usb = pd::id_usb_role(id.id_header);
    if (i < 2) {
        if (i == 0) key.fmt<"VID">(); else key.fmt<"PID">();
        if (pd::real_vid(id.vid)) val.put_hex(i ? id.pid : id.vid, 4); else val.fmt<"none">();
        return;
    }
    i -= 2;
    if (*type) { if (i-- == 0) { key.fmt<"Type">(); val.put(type); return; } }
    if (*usb) { if (i-- == 0) { key.fmt<"USB">(); val.put(usb); return; } }
    if (i < svids) {
        const uint16_t sv = vdm.svids[i];
        key.fmt<"SVID">();
        val.fmt<"%x4 ">(sv);
        const pd::VendorName nm = pd::svid_name(sv);
        size_t len = 0;
        while (nm.s[len] && nm.s[len] != '/' && len < 6) len++;   // "INTEL/TB" reads as "INTEL"
        put_cut(val, nm.c_str(), len);
    }
}

namespace {
// How the amps are worded: exact (3.25A, 5A; a whole number from 10 A up), rounded to a tenth, or left out.
enum class AmpsForm : uint8_t { Exact, Short, None };
void pdo_text(const pd::Pdo &p, AmpsForm form, StrBuf<24> &out) {
    const char *type = "VAR";
    switch (p.type) {
    case pd::PdoType::Fixed: type = p.max_mv > 20000 ? "EPR" : "PD"; break;   // the kit's kind words, as text
    case pd::PdoType::Pps: type = "PPS"; break;
    case pd::PdoType::Avs: type = "AVS"; break;
    case pd::PdoType::Battery: type = "BAT"; break;
    default: break;
    }
    out.fmt<"%s ">(type);
    if (p.type == pd::PdoType::Pps || p.type == pd::PdoType::Avs) {
        put_volts(out, p.min_mv ? p.min_mv : 15000);
        out.put_char('-');
    }
    put_volts(out, p.max_mv);
    out.put_char('V');
    if (!p.max_ma || form == AmpsForm::None) return;
    out.put_char(' ');
    if (form == AmpsForm::Exact) {
        if (p.max_ma < 10000) put_volts(out, p.max_ma);
        else out.put_u32(round::ma_to_a(p.max_ma));
        out.put_char('A');
    } else {
        StrBuf<8> a;
        put_short(a, p.max_ma, 'A');
        out.put(a.view());
    }
}
}  // namespace

static_assert(kPdoLineCells * static_cast<int>(kSmallAdvPx) <= kit::kTailX - kit::kTextX - 8, "a PDO row's text and tail run into each other");

void pdo_line(const pd::Pdo &p, PdoLine &out) {
    out = PdoLine{};
    out.tail.fmt<"%wW">(p.max_mw);
    for (AmpsForm f : {AmpsForm::Exact, AmpsForm::Short, AmpsForm::None}) {
        out.text.clear();
        pdo_text(p, f, out.text);
        if (static_cast<int>(out.text.view().size() + out.tail.view().size()) <= kPdoLineCells) return;
    }
}

}  // namespace k2
