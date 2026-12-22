// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The source list in one line, for the tool pages' Review ("PD 20V 5A PPS 21V"): the highest fixed level with its current, then the widest
// PPS range's top. Shared by PD Stress and PD Spec.
#pragma once
#include <cstddef>

#include "k2/core/strpack.hpp"
#include "k2/pd/pd.hpp"
#include "k2/ui/home_model.hpp"

namespace k2 {

// `max_chars`: the value cell's width; a 3.25 A level plus a PPS range that would not fit drops the current.
inline void put_charger_line(StrBufBase &s, const pd::SourceCaps &caps, std::size_t max_chars) {
    const pd::Pdo *fixed = nullptr, *pps = nullptr;
    for (std::size_t i = 0; i < caps.num_pdos && i < caps.pdos.size(); i++) {
        const pd::Pdo &p = caps.pdos[i];
        if (p.type == pd::PdoType::Fixed && (!fixed || p.max_mv > fixed->max_mv)) fixed = &p;
        if (p.type == pd::PdoType::Pps && (!pps || p.max_mv > pps->max_mv)) pps = &p;
    }
    StrBuf<24> line;
    if (fixed) line.fmt<"PD %lV %lA">(fixed->max_mv, fixed->max_ma);
    if (pps) line.fmt<"%sPPS %lV">(fixed ? K2_R(" ") : K2_R(""), pps->max_mv);
    if (line.view().size() > max_chars && fixed) {
        line.set<"PD %lV">(fixed->max_mv);
        if (pps) line.fmt<" PPS %lV">(pps->max_mv);
    }
    s.put(line.view());
}

}  // namespace k2
