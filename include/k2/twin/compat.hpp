// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Offline charger x cable x sink compatibility engine, pure logic (host-tested in tests/test_compat.cpp).
// Wraps twin::predict() to produce the predicted contract Outcome, the source's peak power, and a per-PDO
// verdict row for every PDO in the charger's Source_Capabilities.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/core/rd_intent.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/pd/pd.hpp"
#include "k2/twin/predict.hpp"
#include "k2/twin/twin.hpp"

namespace k2::compat {

// Built-in cable ratings always available in Compat, independent of the saved e-marker library.
enum class BuiltinCable : std::uint8_t { Plain3A = 0, FiveA20V = 1, FiveA50VEpr = 2, Count = 3 };

struct CableSpec {
    std::uint16_t max_mv = 20000;
    std::uint16_t max_ma = 3000;
    const char* label = nullptr;
};

inline constexpr std::array<CableSpec, static_cast<std::size_t>(BuiltinCable::Count)> kBuiltinCables{{
    {20000, 3000, K2_P("Plain 3A")},
    {20000, 5000, K2_P("5A 20V")},
    {50000, 5000, K2_P("5A 50V EPR")},
}};

constexpr CableSpec builtin_cable(BuiltinCable c) {
    const auto idx = static_cast<std::size_t>(c);
    return idx < kBuiltinCables.size() ? kBuiltinCables[idx] : kBuiltinCables[0];
}

// Extracts (max_mv, max_ma) from a saved e-marker library record using pd::parse_emarker.
// Invalid records fall back to Plain 3A (20 V / 3 A).
inline CableSpec cable_from_record(const emrec::Record& rec) {
    if (!emrec::valid(rec)) return kBuiltinCables[0];
    const pd::Emarker em = pd::parse_emarker(std::span<const std::uint8_t>(rec.data() + 0x15, 20), 5);
    const std::uint16_t ma = em.max_current_a == 5 ? 5000u : 3000u;
    const std::uint16_t mv = (rec[0x14] == 2 && em.epr_capable && em.max_voltage_v == 50 && ma == 5000u) ? 50000u : 20000u;
    return {mv, ma, nullptr};
}

enum class PdoVerdict : std::uint8_t { Pick, Ok, CableCaps, Unused };

struct PdoRow {
    std::uint32_t raw = 0;
    std::uint16_t got_mv = 0;
    std::uint16_t got_ma = 0;
    std::uint16_t cap_ma = 0;
    PdoVerdict verdict = PdoVerdict::Unused;
    std::uint8_t pos = 0;
};
static_assert(sizeof(PdoRow) == 12, "PdoRow fits the CompatPage arena budget");

struct Result {
    twin::Outcome outcome{};
    std::uint16_t src_max_w = 0;
    std::uint8_t n_rows = 0;
    std::array<PdoRow, pd::kMaxPdos> rows{};
};

inline Result evaluate(const twin::Twin& sink, const pd::SourceCaps& caps, std::uint16_t src_pdp_w,
                       std::uint16_t cable_mv, std::uint16_t cable_ma) {
    Result res;
    twin::Facts facts;
    facts.claim_w = src_pdp_w;
    facts.cable_ma = cable_ma;
    facts.cable_mv = cable_mv;

    res.outcome = twin::predict(sink, caps, facts);
    const std::uint32_t caps_w = caps.valid ? rdintent::best_power_w(caps) : 0u;
    res.src_max_w = static_cast<std::uint16_t>(std::min<std::uint32_t>(std::max<std::uint32_t>(caps_w, src_pdp_w), 0xFFFFu));
    if (!caps.valid || caps.num_pdos == 0) return res;

    pd::Pdo sink_pdos[twin::kMaxSinkPdos];
    const std::size_t ns = std::min<std::size_t>(sink.num_pdos, twin::kMaxSinkPdos);
    for (std::size_t j = 0; j < ns; ++j) sink_pdos[j] = pd::decode_pdo(sink.pdos[j]);
    const bool valid_sink_list = ns != 0 && sink_pdos[0].type == pd::PdoType::Fixed && sink_pdos[0].max_mv == pd::kVsafe5vMv;
    const bool fixed_first = sink.pref == twin::KindPref::Fixed;

    // Request-only twin support: decode its sniffed Request once if it has no sink PDO list.
    pd::Pdo req_sp{};
    pd::Rdo req_r{};
    bool req_only = false;
    if (ns == 0 && sink.has_request()) {
        req_sp = pd::decode_pdo(sink.rdo_pdo);
        req_r = pd::decode_rdo(sink.rdo, &req_sp);
        req_only = req_r.op_ma != 0 && (req_sp.type == pd::PdoType::Fixed || req_sp.type == pd::PdoType::Pps);
    }

    const twin::Facts uncapped{};
    const std::size_t n = std::min<std::size_t>(caps.num_pdos, caps.pdos.size());
    res.n_rows = static_cast<std::uint8_t>(n);
    for (std::size_t i = 0; i < n; ++i) {
        PdoRow& row = res.rows[i];
        const pd::Pdo& p = caps.pdos[i];
        row.raw = p.raw;
        row.pos = static_cast<std::uint8_t>(i + 1);
        if (p.raw == 0 || p.type == pd::PdoType::Unknown) continue;

        if (res.outcome.kind != twin::Kind::None && row.pos == res.outcome.pos) {
            row.verdict = PdoVerdict::Pick;
            row.got_mv = res.outcome.mv;
            row.got_ma = res.outcome.ma;
            if (cable_ma != 0 && res.outcome.limiter == twin::Limiter::Cable && cable_ma < p.max_ma) row.cap_ma = cable_ma;
            continue;
        }

        twin::detail::Cand raw_best;
        twin::detail::Cand lim_best;
        if (valid_sink_list) {
            for (std::size_t j = 0; j < ns; ++j) {
                twin::detail::Cand c;
                if (twin::detail::candidate(p, row.pos, sink_pdos[j], uncapped, c) && twin::detail::better(c, raw_best, fixed_first))
                    raw_best = c;
                if (twin::detail::candidate(p, row.pos, sink_pdos[j], facts, c) && twin::detail::better(c, lim_best, fixed_first))
                    lim_best = c;
            }
        } else if (req_only && p.type == req_sp.type) {
            const bool match = req_sp.type == pd::PdoType::Fixed ? (p.max_mv == req_sp.max_mv)
                                                                 : (req_r.mv >= p.min_mv && req_r.mv <= p.max_mv);
            if (match) {
                const std::uint16_t mv = req_sp.type == pd::PdoType::Fixed ? p.max_mv : req_r.mv;
                raw_best.kind = twin::detail::kind_at(p, mv);
                raw_best.mv = mv;
                raw_best.ma = std::min(p.max_ma, req_r.op_ma);
                if (cable_mv == 0 || mv <= cable_mv) {
                    const std::uint16_t lim_ma = twin::detail::clip_ma(p.max_ma, facts);
                    lim_best.kind = raw_best.kind;
                    lim_best.mv = mv;
                    lim_best.ma = std::min(lim_ma, req_r.op_ma);
                    lim_best.cable_clip = lim_ma < std::min(p.max_ma, req_r.op_ma);
                }
            }
        }

        if (raw_best.kind == twin::Kind::None) {
            row.verdict = PdoVerdict::Unused;
        } else if (lim_best.kind == twin::Kind::None) {
            row.verdict = PdoVerdict::CableCaps;
            row.got_mv = 0;
            row.got_ma = 0;
            row.cap_ma = cable_ma;
        } else if (lim_best.cable_clip) {
            row.verdict = PdoVerdict::CableCaps;
            row.got_mv = lim_best.mv;
            row.got_ma = lim_best.ma;
            row.cap_ma = cable_ma;
        } else {
            row.verdict = PdoVerdict::Ok;
            row.got_mv = lim_best.mv;
            row.got_ma = lim_best.ma;
            row.cap_ma = 0;
        }
    }
    return res;
}

}  // namespace k2::compat
