// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/twin_rows.hpp"

#include "k2/core/strpack.hpp"
#include "k2/twin/wire.hpp"
#include "k2/ui/home_model.hpp"

namespace k2::twin_rows {

namespace {

void range_v(StrBufBase &b, const pd::Pdo &p) {
    home::put_level(b, p.min_mv, '-');
    home::put_level(b, p.max_mv, 'V');
}

// Walks the rows in order and fills the one asked for; the rest only count.
struct Emit {
    int want, n = 0;
    Row &out;
    bool rule = false;
    // The next row: true when it is the one to fill (`out` then holds the key and the flags, the caller writes the value).
    bool next(const char *key, std::uint8_t flags = 0) {
        if (rule) flags |= kFRule;
        rule = false;
        if (n++ != want) return false;
        out.key = key;
        out.flags = flags;
        out.val.clear();
        return true;
    }
    void put(const char *key, std::string_view v, std::uint8_t flags = 0) {
        if (next(key, flags)) out.val.put(v);
    }
    void section() { rule = true; }
    // A value of any length: one row per line, the key on the first. Key and value share 20 cells of font 16 (kit tail rule).
    void lines(const char *key, std::string_view text, std::uint8_t flags = 0) {
        char kb[16];
        const std::size_t room = std::min<std::size_t>(kValMax, 20 - strpack::unpack(key, kb).size());
        while (!text.empty()) {
            const std::size_t k = wrap(text, room);
            put(key, text.substr(0, k), flags);
            key = "";
            text.remove_prefix(k);
            while (!text.empty() && text.front() == ' ') text.remove_prefix(1);
        }
    }
};

const char *ufp_word(unsigned t) {
    switch (t) {
    case 1: return "hub";
    case 2: return K2_P("peripheral");
    case 3: return K2_P("power bank");
    default: return nullptr;
    }
}
const char *dfp_word(unsigned t) {
    switch (t) {
    case 1: return "hub";
    case 2: return "host";
    case 3: return K2_P("charger");
    default: return nullptr;
    }
}

}  // namespace

const char *tag(pd::PdoType t) {
    switch (t) {
    case pd::PdoType::Fixed: return K2_P("Fixed");
    case pd::PdoType::Variable: return "Var";
    case pd::PdoType::Battery: return K2_P("Battery");
    case pd::PdoType::Pps: return "PPS";
    case pd::PdoType::Avs: return "AVS";
    default: return "?";
    }
}

void put_pdo(StrBufBase &b, const pd::Pdo &p) {
    if (p.type == pd::PdoType::Fixed) home::put_level(b, p.max_mv, 'V');
    else range_v(b, p);
    b.put_char(' ');
    if (p.type == pd::PdoType::Battery || p.type == pd::PdoType::Avs) b.put_u32((p.max_mw + 500) / 1000).put_char('W');
    else home::put_level(b, p.max_ma, 'A');
}

void put_range(StrBufBase &b, const pd::Pdo &p, std::size_t max_cells) {
    const std::size_t at = b.view().size();
    b.put(p.type == pd::PdoType::Variable ? "var " : p.type == pd::PdoType::Battery ? "bat " : tag(p.type));
    if (p.type == pd::PdoType::Pps || p.type == pd::PdoType::Avs) b.put_char(' ');
    StrBuf<20> n;
    put_pdo(n, p);
    const std::string_view v = n.view();
    if (b.view().size() - at + v.size() <= max_cells) b.put(v);
    else b.put(v.substr(0, v.find(' ')));   // the range alone
}

std::size_t wrap(std::string_view text, std::size_t max) {
    if (text.size() <= max) return text.size();
    for (std::size_t i = max; i > 0; i--)
        if (text[i] == ' ') return i;
    return max;
}

int row(const twin::Twin &t, int index, Row &out) {
    Emit e{index, 0, out};
    if (e.next("", kFText)) out.val.put(std::string_view(t.name.data()));

    // How it was learned, by the evidence the record holds: interrogation answers, a sniffed Request, else the device alone.
    e.section();
    e.put(K2_P("Learned"), t.revision || t.sink_ext_len ? K2_P("inline asked") : t.has_request() ? K2_P("inline sniff") : K2_P("device alone"));
    StrBuf<32> v;
    if (t.revision) {   // Revision data object: 31:28 revision major, 27:24 minor, 23:20 version major, 19:16 minor
        v.put("rev ").put_u32(t.revision >> 28).put_char('.').put_u32((t.revision >> 24) & 15u);
        v.put(" v").put_u32((t.revision >> 20) & 15u).put_char('.').put_u32((t.revision >> 16) & 15u);
        e.lines("PD", v.view());
    } else {
        e.put("PD", t.pd_rev == 2 ? K2_P("rev 3.x") : t.pd_rev == 1 ? K2_P("rev 2.0") : K2_P("not read"), t.pd_rev ? 0 : kFDim);
    }

    e.section();
    if (t.vid || t.pid) {
        if (e.next(K2_P("VID:PID"))) out.val.put_hex(t.vid, 4).put_char(':').put_hex(t.pid, 4);
        if (const pd::VendorName v = pd::vendor_find(t.vid); t.vid && !v.empty()) e.put("", v.c_str(), kFText);
    } else {
        e.put(K2_P("VID:PID"), K2_P("not asked"), kFDim);
    }
    if (const char *w = ufp_word(t.ufp_type())) e.put("UFP", w);
    if (const char *w = dfp_word(t.dfp_type())) e.put("DFP", w);

    e.section();
    for (std::size_t i = 0; i < t.num_pdos && i < t.pdos.size(); i++) {
        const pd::Pdo p = pd::decode_pdo(t.pdos[i]);
        v.clear();
        put_pdo(v, p);
        e.lines(tag(p.type), v.view(), kFUnits);   // an odd range ("4.75-21.5V 3.25A") takes a second row
    }
    if (t.num_pdos == 0) e.put(K2_P("Sink caps"), K2_P("not asked"), kFDim);
    else if (pd::decode_pdo(t.pdos[0]).type == pd::PdoType::Fixed && (t.pdos[0] & twin::kPdoHigherCapability))
        e.put(K2_P("Needs"), K2_P("more than 5V"), kFUnits);

    if (t.has_request()) {
        e.section();
        const pd::Pdo src = pd::decode_pdo(t.rdo_pdo);
        const pd::Rdo r = pd::decode_rdo(t.rdo, &src);
        const bool bat = src.type == pd::PdoType::Battery;   // 19:10 operating, 9:0 maximum power in 250 mW
        if (e.next(K2_P("Position"))) out.val.put_u32(r.pos).put(", ").put(tag(src.type));
        if (e.next(K2_P("Asked"), kFUnits)) {
            if (bat) {
                out.val.put_u32(((t.rdo >> 10) & 0x3FFu) / 4u).put_char('W');
            } else {
                home::put_level(out.val, src.type == pd::PdoType::Fixed ? src.max_mv : r.mv, 'V');
                out.val.put_char(' ');
                home::put_level(out.val, r.op_ma, 'A');
            }
        }
        if (bat ? ((t.rdo >> 10) & 0x3FFu) != (t.rdo & 0x3FFu) : r.max_ma != r.op_ma) {
            if (e.next(K2_P("Max"), kFUnits)) {
                if (bat) out.val.put_u32((t.rdo & 0x3FFu) / 4u).put_char('W');
                else home::put_level(out.val, r.max_ma, 'A');
            }
        }
        v.clear();
        put_pdo(v, src);
        e.lines(K2_P("Against"), v.view(), kFUnits);
    }

    e.section();
    char u[twin::wire::kUsbText + 1];
    twin::wire::usb_text(t, twin::wire::kUsbDeclared, u);
    if (*u) e.lines(K2_P("Declared"), u);
    else e.put(K2_P("Declared"), K2_P("not asked"), kFDim);
    twin::wire::usb_text(t, twin::wire::kUsbObserved, u);
    if (*u) e.lines(K2_P("Observed"), u);
    else e.put(K2_P("Observed"), K2_P("not seen"), kFDim);

    if (t.decl.n_svids || t.decl.n_modes) {
        e.section();
        StrBuf<32> sv;
        for (std::size_t i = 0; i < t.decl.n_svids && i < t.decl.svids.size(); i++) {
            if (i) sv.put_char(' ');
            sv.put_hex(t.decl.svids[i], 4);
        }
        if (!sv.view().empty()) e.lines(K2_P("SVIDs"), sv.view());
        for (std::size_t i = 0; i < t.decl.n_modes && i < t.decl.mode_svid.size(); i++)
            if (e.next(K2_P("Mode"))) out.val.put_hex(t.decl.mode_svid[i], 4).put_char(' ').put_hex(t.decl.mode_vdo[i], 8);
    }
    return e.n;
}

}  // namespace k2::twin_rows
