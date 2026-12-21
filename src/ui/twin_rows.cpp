// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/twin_rows.hpp"

#include "k2/core/round.hpp"
#include "k2/core/strpack.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/pd/pd_vdm.hpp"
#include <algorithm>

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
    void put(const char *key, const char *v, std::uint8_t flags = 0) {   // a C string: no strlen per call site
        if (next(key, flags) && v) out.val.put(v);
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
    if (p.type == pd::PdoType::Battery || p.type == pd::PdoType::Avs) b.put_u32(round::mw_to_w(p.max_mw)).put_char('W');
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

void put_skedb_pdp(StrBufBase &b, const std::uint8_t *s, std::size_t n) {
    if (n < 21) return;
    const std::uint8_t modes = s[17], spr_min = s[18], spr_op = s[19], spr_max = s[20], epr_max = n >= 24 ? s[23] : 0;
    const std::size_t at = b.view().size();
    auto sep = [&] { if (b.view().size() != at) b.put_char(' '); };
    if (spr_max) {
        b.put("SPR ");
        if (spr_op && spr_op != spr_max && !epr_max) b.put_u32(spr_op).put_char('/');
        b.put_u32(spr_max).put_char('W');
    }
    if (epr_max) { sep(); b.put("EPR ").put_u32(epr_max).put_char('W'); }
    if (modes & 0x01) { sep(); b.put("PPS"); }
    if (modes & 0x20) { sep(); b.put("AVS"); }
    if (spr_max && spr_min && spr_min != spr_max && !spr_op && !epr_max) { sep(); b.put("min ").put_u32(spr_min); }
    if (b.view().size() == at) b.put(K2_P("Present"));
}

std::size_t wrap(std::string_view text, std::size_t max) {
    if (text.size() <= max) return text.size();
    for (std::size_t i = max; i > 0; i--)
        if (text[i] == ' ') return i;
    return max;
}

int grid_row(const twin::Twin &t, int index, kit::ResultRowSpec &out, GridText &txt) {
    struct Kind { pd::PdoType type; const char *label; std::uint8_t per_line; };
    static constexpr Kind kKinds[] = {{pd::PdoType::Fixed, "PD", kit::kResultMaxCells}, {pd::PdoType::Pps, "PPS", 2},
                                      {pd::PdoType::Avs, "AVS", 2}, {pd::PdoType::Variable, "Var", 2},
                                      {pd::PdoType::Battery, "Bat", 2}};
    const std::size_t np = std::min<std::size_t>(t.num_pdos, t.pdos.size());
    int line = 0;
    for (const Kind &k : kKinds) {
        int in_kind = 0;   // PDOs of this kind so far
        for (std::size_t i = 0; i < np; i++) {
            const pd::Pdo p = pd::decode_pdo(t.pdos[i]);
            if (p.type != k.type) continue;
            const int cell = in_kind % k.per_line;
            if (cell == 0) line++;
            const bool mine = line - 1 == index;
            if (mine) {
                if (cell == 0) {
                    out = {};
                    if (in_kind == 0) {
                        out.label = k.label;
                        out.section = line > 1;
                    }
                }
                StrBuf<12> &v = txt.v[static_cast<std::size_t>(cell)], &a = txt.a[static_cast<std::size_t>(cell)];
                v.clear();
                a.clear();
                if (p.type == pd::PdoType::Fixed) home::put_level(v, p.max_mv, 'V');
                else range_v(v, p);
                if (p.type == pd::PdoType::Battery || p.type == pd::PdoType::Avs) a.put_u32(round::mw_to_w(p.max_mw)).put_char('W');
                else home::put_level(a, p.max_ma, 'A');
                out.cells[cell] = {kit::Verdict::Noted, v.view(), a.view()};
                out.n = static_cast<uint8_t>(cell + 1);
            }
            in_kind++;
        }
    }
    // The EPR objects (positions 8..): one "EPR" line, fixed levels as "28V" over "5A", the EPR AVS APDO as "15-36V" over "140W".
    const std::size_t ne = std::min<std::size_t>(t.num_epr, t.epr.size());
    if (ne != 0) {
        line++;
        if (line - 1 == index) {
            out = {};
            out.label = "EPR";
            out.section = line > 1;
            for (std::size_t i = 0; i < ne && i < kit::kResultMaxCells; i++) {
                const pd::Pdo p = pd::decode_pdo(t.epr[i]);
                StrBuf<12> &v = txt.v[i], &a = txt.a[i];
                v.clear();
                a.clear();
                if (p.type == pd::PdoType::Fixed) home::put_level(v, p.max_mv, 'V');
                else range_v(v, p);
                if (p.type == pd::PdoType::Avs) a.put_u32(round::mw_to_w(p.max_mw)).put_char('W');
                else home::put_level(a, p.max_ma, 'A');
                out.cells[i] = {kit::Verdict::Noted, v.view(), a.view()};
                out.n = static_cast<uint8_t>(i + 1);
            }
        }
    }
    return line;
}

int row(const twin::Twin &t, int index, Row &out) {
    Emit e{index, 0, out};
    if (e.next("", kFText)) out.val.put(std::string_view(t.name.data()));

    // How it was learned, as the learner stored it; an old record says so instead of guessing.
    e.section();
    switch (t.method) {
    case twin::Method::Alone: e.put(K2_P("Learned"), K2_P("device alone")); break;
    case twin::Method::Sniff: e.put(K2_P("Learned"), K2_P("inline sniff")); break;
    case twin::Method::Asked: e.put(K2_P("Learned"), K2_P("inline asked")); break;
    default: e.put(K2_P("Learned"), K2_P("not recorded"), kFDim); break;
    }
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

    e.section();   // the sink PDOs themselves are the grid's (grid_row)
    if (t.num_pdos == 0) e.put(K2_P("Sink caps"), K2_P("not asked"), kFDim);
    else if (pd::decode_pdo(t.pdos[0]).type == pd::PdoType::Fixed && (t.pdos[0] & twin::kPdoHigherCapability))
        e.put(K2_P("Needs"), K2_P("more than 5V"), kFUnits);
    if (t.sink_ext_len >= 21) {   // the Sink tab's PDP row, from the twin's Sink_Capabilities_Extended
        v.clear();
        put_skedb_pdp(v, t.sink_ext.data(), t.sink_ext_len);
        e.lines("PDP", v.view());
    }

    if (t.has_request()) {
        e.section();
        const pd::Pdo src = pd::decode_pdo(t.rdo_pdo);
        const pd::Rdo r = pd::decode_rdo(t.rdo, &src);
        const bool bat = src.type == pd::PdoType::Battery;   // 19:10 operating, 9:0 maximum power in 250 mW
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

    if (t.decl.n_svids || t.decl.n_modes) {
        e.section();
        StrBuf<32> sv;   // by name; the numbers and the mode words are the shell's (k2_remote twin get)
        const std::size_t n = std::min<std::size_t>(t.decl.n_svids, t.decl.svids.size());
        std::size_t named = 0;
        for (std::size_t i = 0; i < n; i++)
            if (const pd::VendorName nm = pd::svid_find(t.decl.svids[i]); !nm.empty()) {
                if (named++) sv.put_char(' ');
                sv.put(nm.view());
            }
        if (named < n && named) sv.put(" +").put_u32(static_cast<uint32_t>(n - named));
        else if (named < n) sv.put_u32(static_cast<uint32_t>(n)).put(K2_P(" unnamed"));
        if (!sv.view().empty()) e.lines(K2_P("SVIDs"), sv.view());
    }
    return e.n;
}

}  // namespace k2::twin_rows
