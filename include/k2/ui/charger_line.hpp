// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The source list in one line, for the tool pages' Review ("PD 20V5A PPS 21V"): the highest fixed level with its current, then the widest
// PPS range's top. Shared by PD Stress and PD Spec.
#pragma once
#include <cstddef>

#include "k2/core/strpack.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/home_model.hpp"

namespace k2 {

// `max_chars`: the value cell's width; a 3.25 A level plus a PPS range that would not fit drops the current.
template <std::size_t N>
void put_charger_line(StrBuf<N> &s, const pd::SourceCaps &caps, std::size_t max_chars) {
    const pd::Pdo *fixed = nullptr, *pps = nullptr;
    for (std::size_t i = 0; i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type == pd::PdoType::Fixed && (!fixed || p.max_mv > fixed->max_mv)) fixed = &p;
        if (p.type == pd::PdoType::Pps && (!pps || p.max_mv > pps->max_mv)) pps = &p;
    }
    char t[12];
    StrBuf<24> line;
    if (fixed) {
        line.put("PD ").put({t, static_cast<std::size_t>(home::fmt_level(t, fixed->max_mv))}).put_char('V');
        line.put({t, static_cast<std::size_t>(home::fmt_level(t, fixed->max_ma))}).put_char('A');
    }
    if (pps) {
        if (fixed) line.put_char(' ');
        line.put("PPS ").put({t, static_cast<std::size_t>(home::fmt_level(t, pps->max_mv))}).put_char('V');
    }
    if (line.view().size() > max_chars && fixed) {
        line.clear();
        line.put("PD ").put({t, static_cast<std::size_t>(home::fmt_level(t, fixed->max_mv))}).put_char('V');
        if (pps) line.put(K2_P(" PPS ")).put({t, static_cast<std::size_t>(home::fmt_level(t, pps->max_mv))}).put_char('V');
    }
    s.put(line.view());
}

}  // namespace k2
