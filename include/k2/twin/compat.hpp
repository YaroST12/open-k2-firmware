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

enum class PdoVerdict : std::uint8_t { Unused, Pick, Ok, CableCaps };   // Unused = 0: a zeroed row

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

// Fills `res`, which must be default-constructed (the caller's storage: no Result copy on the page's stack).
inline void evaluate_into(Result& res, const twin::Twin& sink, const pd::SourceCaps& caps, std::uint16_t src_pdp_w,
                          std::uint16_t cable_mv, std::uint16_t cable_ma) {
    twin::Facts facts;
    facts.claim_w = src_pdp_w;
    facts.cable_ma = cable_ma;
    facts.cable_mv = cable_mv;

    res.outcome = twin::predict(sink, caps, facts);
    const std::uint32_t caps_w = caps.valid ? rdintent::best_power_w(caps) : 0u;
    res.src_max_w = static_cast<std::uint16_t>(std::min<std::uint32_t>(std::max<std::uint32_t>(caps_w, src_pdp_w), 0xFFFFu));
    if (!caps.valid || caps.num_pdos == 0) return;

    pd::Pdo sink_pdos[twin::kMaxSinkPdos + twin::kMaxEprPdos];   // the SPR words, then the EPR ones
    const std::size_t nspr = std::min<std::size_t>(sink.num_pdos, twin::kMaxSinkPdos);
    std::size_t ns = nspr;
    for (std::size_t j = 0; j < nspr; ++j) sink_pdos[j] = pd::decode_pdo(sink.pdos[j]);
    for (std::size_t j = 0; j < sink.num_epr && j < twin::kMaxEprPdos; ++j) sink_pdos[ns++] = pd::decode_pdo(sink.epr[j]);
    const bool use_list = nspr == 0 || (sink_pdos[0].type == pd::PdoType::Fixed && sink_pdos[0].max_mv == pd::kVsafe5vMv);
    const twin::KindPref pref = sink.pref;

    // A twin with no sink PDO list, made from its sniffed Request: the Request stands in as its one sink PDO (the fixed level, or the PPS
    // voltage it asked for, at the operating current it asked for), so the candidate rules below match it like a listed one.
    // (A Request alone for an AVS level is not stood in: the AVS class and range live in the source PDO it named.)
    if (ns == 0 && sink.has_request()) {
        const pd::Pdo sp = pd::decode_pdo(sink.rdo_pdo);
        const pd::Rdo r = pd::decode_rdo(sink.rdo, &sp);
        if (r.op_ma != 0 && (sp.type == pd::PdoType::Fixed || sp.type == pd::PdoType::Pps)) {
            pd::Pdo& s = sink_pdos[0];
            s = pd::Pdo{};
            s.type = sp.type;
            s.min_mv = s.max_mv = sp.type == pd::PdoType::Fixed ? sp.max_mv : r.mv;
            s.max_ma = r.op_ma;
            ns = 1;
        }
    }

    const twin::Facts uncapped{};
    const std::size_t n = std::min<std::size_t>(caps.num_pdos, caps.pdos.size());
    for (std::size_t i = 0; i < n; ++i) {
        const pd::Pdo& p = caps.pdos[i];
        if (p.raw == 0) continue;   // an EPR list's empty SPR slot (position 7) is no offer: no row; rows keep their position
        PdoRow& row = res.rows[res.n_rows++];
        row.raw = p.raw;
        row.pos = static_cast<std::uint8_t>(i + 1);
        if (p.type == pd::PdoType::Unknown) continue;

        if (res.outcome.kind != twin::Kind::None && row.pos == res.outcome.pos) {
            row.verdict = PdoVerdict::Pick;
            row.got_mv = res.outcome.mv;
            row.got_ma = res.outcome.ma;
            if (cable_ma != 0 && res.outcome.limiter == twin::Limiter::Cable && cable_ma < p.max_ma) row.cap_ma = cable_ma;
            continue;
        }

        twin::detail::Cand raw_best;
        twin::detail::Cand lim_best;
        if (use_list) {
            for (std::size_t j = 0; j < ns; ++j) {
                twin::detail::Cand c;
                if (twin::detail::candidate(p, row.pos, sink_pdos[j], uncapped, c) && twin::detail::better(c, raw_best, pref))
                    raw_best = c;
                // an EPR level on a cable not known to carry it is blocked, as predict() does (rule 3c)
                if (twin::detail::candidate(p, row.pos, sink_pdos[j], facts, c) && !twin::detail::epr_blocked(c.kind, facts) &&
                    twin::detail::better(c, lim_best, pref))
                    lim_best = c;
            }
        }

        if (raw_best.kind == twin::Kind::None) continue;   // Unused
        // The cable blocks the offer (no capped candidate: got stays 0) or clips it; else the sink can use it as is.
        const bool capped = lim_best.kind == twin::Kind::None || lim_best.cable_clip;
        row.verdict = capped ? PdoVerdict::CableCaps : PdoVerdict::Ok;
        row.got_mv = lim_best.mv;
        row.got_ma = lim_best.ma;
        row.cap_ma = capped ? cable_ma : 0;
    }
}

inline Result evaluate(const twin::Twin& sink, const pd::SourceCaps& caps, std::uint16_t src_pdp_w, std::uint16_t cable_mv,
                       std::uint16_t cable_ma) {
    Result res;
    evaluate_into(res, sink, caps, src_pdp_w, cable_mv, cable_ma);
    return res;
}

}  // namespace k2::compat
