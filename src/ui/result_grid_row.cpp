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

}  // namespace

void build_grid_row(const GridRowArgs &args, int index, GridRowBuf &buf, kit::ResultRowSpec &out) {
    kit::reset(out);
    if (index < 0 || index >= int(args.lines.size())) return;
    const auto ln = args.lines[static_cast<size_t>(index)];
    const size_t r_idx = ln.row();
    const auto &row = args.layout.rows[r_idx];
    // Every line wears its row's label, a wrapped one too (user 2026-12-23); the sweep's "S" mark only the first.
    const bool label_mark_pending = ln.head() || args.header;
    {
        char dec[sizeof buf.lbl];
        put_clip(buf.lbl, strpack::unpack(result_layout::row_label(args.layout, r_idx), dec));
        out.label = buf.lbl;
        out.label_kind = static_cast<uint8_t>(kit::kind_of_word(out.label));
    }
    // A "Skipped" line keeps that label: its family is the first cell, so a kind stays on the cells.
    const bool unrun = row.part == result_layout::Part::Unrun;
    const bool kind_in_cell = args.kind_in_cell || unrun;
    static_assert(kit::kind_badge_w(2) <= kit::kResultLabelW - 6, "the MI badge fits the label strip");
    if (row.kind == result_layout::CompactKind::Probe && !kind_in_cell) {   // the Xiaomi row: the blue MI badge (Running's chip keeps the word)
        put_clip(buf.lbl, "MI");
        out.label = buf.lbl;
        out.label_kind = static_cast<uint8_t>(kit::OfferKind::Fc);
    }
    result_layout::RowTokens rt;
    result_layout::row_tokens(args.layout, r_idx, args.steps, args.sweep_view, rt);
    if (label_mark_pending && rt.label_sweep) out.label_mark = tone_verdict(rt.label_tone);   // the SCP sweep: the label's "S" in its tone
    // A line of one kind's chips: the kind word is the line's label (the kit badge), not a prefix of every cell.
    uint8_t line_kind = 0;
    for (int k = 0; k < ln.count() && !kind_in_cell; ++k) {
        const auto &tk = rt.toks[static_cast<size_t>(ln.first() + k)];
        if (tk.glue) continue;
        if (!tk.kind || (line_kind && result_layout::kind_word(tk.kind)[0] != result_layout::kind_word(line_kind)[0])) { line_kind = 0; break; }
        line_kind = tk.kind;
    }
    bool line_epr = !kind_in_cell && ln.count() > 0;   // a line of EPR levels: the EPR badge, as the Offers grid (user 2026-12-08)
    for (int k = 0; k < ln.count() && line_epr; ++k) {
        const auto &tk = rt.toks[static_cast<size_t>(ln.first() + k)];
        line_epr = tk.glue || tk.epr;
    }
    if (line_epr) {
        put_clip(buf.lbl, "EPR");
        out.label = buf.lbl;
        out.label_kind = static_cast<uint8_t>(kit::OfferKind::Epr);
    }
    if (line_kind) {
        put_clip(buf.lbl, result_layout::kind_word(line_kind));
        out.label = buf.lbl;
        out.label_kind = static_cast<uint8_t>(kit::kind_of_word(out.label));
        // the deep sweeps of the line's APDOs: the badge wears the "S" in their worst tone, as the SCP label (user 2026-12-08)
        if (result_layout::Tone t{}; result_layout::line_sweep(rt, ln, t)) out.label_mark = tone_verdict(t);
    }
    // The 5-cell cap is the row's capacity, never a wrap rule: at 153 px six equal cells fit only labels of 2 characters, so the width
    // breaks a line first (test_result_layout: test_the_cell_cap_never_wraps_early).
    static_assert(result_layout::kGridMetrics.max_groups == kit::kResultMaxCells, "the grid wraps at the row's cell capacity");
    int n = 0;
    if (unrun && !ln.head()) {   // a wrapped "Skipped" line names its family again (the wrap left it the cell)
        put_clip(buf.txt[0][0], rt.toks[0].text);
        out.cells[0].label = buf.txt[0][0];
        out.cells[0].verdict = tone_verdict(rt.toks[0].tone);
        n = 1;
    }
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
        if (unrun && tk.kind == result_layout::kKindEprAvs) {   // SPR AVS may have passed: a bare AVS badge would deny it
            StrBuf<14> w;   // the line holds two cells: the range is 6 cells wide at least, a third would not fit
            w.fmt<"EAVS %s">(volts);
            put_clip(buf.txt[n][0], w.view());
        } else if (tk.kind && !line_kind) {
            StrBuf<14> w;   // no label strip (Running's cells, the Step row): the cell wears the badge on its leading cells
            w.fmt<"    %s">(volts);
            static_assert(kit::kKindCells == 4);
            put_clip(buf.txt[n][0], w.view());
            out.cells[n].kind = static_cast<uint8_t>(tk.kind == result_layout::kKindPps ? kit::OfferKind::Pps : kit::OfferKind::Avs);
        } else {
            put_clip(buf.txt[n][0], volts);
        }
        out.cells[n].label = buf.txt[n][0];
        if (!cur.empty()) {
            put_clip(buf.txt[n][1], cur);
            out.cells[n].current = buf.txt[n][1];
        }
        out.cells[n].verdict = static_cast<int>(ti) == args.running_token ? kit::Verdict::Running : tone_verdict(tk.tone);
        ++n;
    }
    out.n = static_cast<uint8_t>(n);
    out.focus = args.show_focus && args.selection >= 0 && args.selection < static_cast<int>(args.lines.size()) &&
                (row.kind == result_layout::CompactKind::Pd ? args.selection == index : args.lines[static_cast<size_t>(args.selection)].row() == r_idx);
    out.section = !args.header && section_break(args.layout, args.lines, static_cast<size_t>(index));
}

}  // namespace k2
