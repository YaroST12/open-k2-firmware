// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/ui/result_grid_row.hpp"

#include <algorithm>
#include <cstring>

#include "k2/core/strpack.hpp"
#include "k2/ui/result_tone.hpp"

namespace k2 {
namespace {

[[gnu::noinline]] void put_clip_n(char *dst, size_t cap, std::string_view s) {
    const size_t n = std::min<size_t>(s.size(), cap - 1);
    std::memcpy(dst, s.data(), n);
    dst[n] = 0;
}
template <size_t N>
inline void put_clip(char (&dst)[N], std::string_view s) { put_clip_n(dst, N, s); }

bool section_break(const result_layout::CompactGrid &l, std::span<const result_layout::CompactLine> lines, size_t i) {
    if (i == 0 || !lines[i].head()) return false;
    return result_layout::row_section(l, lines[i].row()) != result_layout::row_section(l, lines[i - 1].row());
}

kit::Verdict range_verdict(specsec::RangeTone t) {
    switch (t) {
    case specsec::RangeTone::Pass: return kit::Verdict::Pass;
    case specsec::RangeTone::Caution: return kit::Verdict::Partial;
    case specsec::RangeTone::Fail: return kit::Verdict::Fail;
    case specsec::RangeTone::None: break;
    }
    return kit::Verdict::None;
}

}  // namespace

void build_grid_row(const GridRowArgs &args, int index, GridRowBuf &buf, kit::ResultRowSpec &out) {
    out = {};
    if (index < 0 || index >= int(args.lines.size())) return;
    const auto ln = args.lines[static_cast<size_t>(index)];
    const size_t r_idx = ln.row();
    const auto &row = args.layout.rows[r_idx];
    if (ln.head() || args.header) {
        char dec[sizeof buf.lbl];
        put_clip(buf.lbl, strpack::unpack(result_layout::row_label(args.layout, r_idx), dec));
        out.label = buf.lbl;
    }
    result_layout::RowTokens rt;
    result_layout::row_tokens(args.layout, r_idx, args.steps, args.sweep_view, rt);
    uint8_t range_kind = 0, range_pos = 0;
    int n = 0;
    for (int k = 0; k < ln.count() && n < kit::kResultMaxCells; ++k) {
        const size_t ti = static_cast<size_t>(ln.first() + k);
        const auto &tk = rt.toks[ti];
        if (tk.glue) continue;
        std::string_view volts = tk.text, cur;
        if (tk.chip) {
            const size_t sp = volts.find(' ');
            if (sp != std::string_view::npos) {
                cur = volts.substr(sp + 1);
                volts = volts.substr(0, sp);
            }
        }
        if (tk.kind && args.spec_b) {
            put_clip(buf.txt[n][0], volts);
            range_kind = tk.kind;
            range_pos = static_cast<uint8_t>(tk.mv);
        } else if (tk.kind) {
            StrBuf<14> w;
            w.put(result_layout::kind_word(tk.kind)).put_char(' ').put(volts);
            put_clip(buf.txt[n][0], w.view());
        } else {
            put_clip(buf.txt[n][0], volts);
        }
        out.cells[n].label = buf.txt[n][0];
        if (!cur.empty()) {
            put_clip(buf.txt[n][1], cur);
            out.cells[n].current = buf.txt[n][1];
        }
        out.cells[n].verdict = static_cast<int>(ti) == args.running_token ? kit::Verdict::Running : tone_verdict(tk.tone);
        out.cells[n].sweep = tk.sweep;
        ++n;
    }
    bool range_rule = false;
    if (range_kind && !args.header && index > 0 && args.lines[static_cast<size_t>(index) - 1].row() == r_idx) {
        const auto pl = args.lines[static_cast<size_t>(index) - 1];
        range_rule = true;
        for (int k = pl.first(); k < pl.first() + pl.count(); ++k) range_rule &= rt.toks[static_cast<size_t>(k)].kind == 0;
    }
    if (range_kind && n < kit::kResultMaxCells && args.spec_apdo) {
        strpack::assign_sv(out.label, result_layout::kind_word(range_kind));
        const specsec::Apdo *p = args.spec_apdo->find(range_pos);
        const specsec::RangeSpec rs = p ? specsec::range_spec(*p) : specsec::RangeSpec{};
        out.cells[n++] = {range_verdict(rs.tone), specsec::range_word(rs), {}};
    }
    out.n = static_cast<uint8_t>(n);
    out.focus = args.show_focus && args.selection >= 0 && args.selection < static_cast<int>(args.lines.size()) &&
                (row.kind == result_layout::CompactKind::Pd ? args.selection == index : args.lines[static_cast<size_t>(args.selection)].row() == r_idx);
    out.section = range_rule || (!args.header && section_break(args.layout, args.lines, static_cast<size_t>(index)));
}

}  // namespace k2
