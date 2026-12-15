// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Per-step block of a report card: a lossless bit-packed copy of a run's charger_test::Step list, so a stored card can
// draw the run's own ResultGrid (result_layout::build_compact) and step drill-in. Pure logic over spans, no heap, no .bss.
//
// Blob: u16 LE bit count, then LSB-first bits:
//   head  ver u3 (2; 1 = no SCP word; 3 = a QC3 word; 4 = + dropped) | n u7 (steps, <= kMaxSteps 112) | nw u4 (distinct non-zero pdo
//         words, <= 15) | ver 4: dropped u7 (rows the plan wanted past kMaxSteps, Evidence::plan_dropped) | ver 5: the Deep-only checks
//         (Evidence::deep): divider u3 | switching u4 | sw_unit u4 | 3 x cable read (st u4 | epr u1 | top u8 (50 mA) | fp u16) |
//         nw x u32 words
//   step  k u1: 1 = same key (algorithm, group, pos, continuous, avs, hunt, pdo) as previous step, else:
//           alg u5 | g u1 [group u4 when != group_of(alg)] |
//           Pd group: pos u4, cont u1, avs u1, hunt u1 | Pd, UFCS or (ver 2) SCP group (when nw > 0): widx (ceil(log2(nw + 1)) bits;
//           the SCP sweep row's word is hi << 16 | lo mV)
//         verdict: 00 Pass, 01 Fail, 10 Skip, 11 + u3 verdict
//         m u2   mv: 0 word_mv(pdo) if non-zero else prev.mv (or 5000 on step 0), 1 i6*20 mV off prev.mv, 2 u9*100 mV, 3 u16 mV
//         q u2   measured_mv: 0 none, 1 i7 off mv, 2 i11 off mv, 3 u16 mV
//         a u2   ma: 0 none, 1 word_ma(pdo), 2 prev.ma, 3 u10*10 mA
//         x u1   [reason u6 | detail u8 | tries u3]
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/charger_test.hpp"

namespace k2::report_card::steps {

namespace ct = k2::charger_test;

inline constexpr unsigned kVer = 5, kMaxWords = 15;   // 2: the SCP group carries a word (the SCP sweep's range); 3: the QC3 group too;
                                                      // 4: + the dropped count; 5: + the Deep checks. Each written only when needed; older ones still decode
inline constexpr unsigned kDeepBits = 3 + 4 + 4 + ct::kCableIds * (4 + 1 + 8 + 16);                              // 98
inline constexpr unsigned kStepMaxBits = 1 + 5 + 1 + 4 + 4 + 3 + 4 + 5 + 2 + 16 + 2 + 16 + 2 + 10 + 1 + 6 + 8 + 3;   // 93
inline constexpr unsigned kHeadMaxBits = 3 + 7 + 4 + 7 + kDeepBits + kMaxWords * 32;                             // 599
inline constexpr unsigned kMaxBits = kHeadMaxBits + ct::kMaxSteps * kStepMaxBits;                                // 10910
inline constexpr std::size_t kMaxBlob = 2 + (kMaxBits + 7) / 8;                                                  // 1366

constexpr unsigned blob_bits(std::span<const std::uint8_t> blob) {
    return blob.size() < 2 ? 0u : unsigned(blob[0]) | unsigned(blob[1]) << 8;
}
constexpr bool blob_valid(std::span<const std::uint8_t> blob) {
    const unsigned n = blob_bits(blob);
    return n != 0 && n <= kMaxBits && blob.size() == 2 + (n + 7) / 8;
}

// Encodes `steps` into `out` (returns byte length: 2 + ceil(nbits/8)). Returns 0 when `steps` cannot be encoded
// losslessly (> 15 distinct words, ma not in 10 mA units, ma > 10230, tries > 7, pos > 15, non-Pd with pos/flags)
// or `out` is too small.
// deep: the run's Deep-only checks (format 5 when any ran).
std::size_t encode(std::span<const ct::Step> steps, std::span<std::uint8_t> out, std::uint8_t dropped = 0, const ct::DeepChecks* deep = nullptr);

// Decodes `blob` into `out`. Returns the number of steps decoded, or 0 on a malformed/empty blob or short `out`.
// deep: the Deep-only checks (all not-run before format 5).
std::size_t decode(std::span<const std::uint8_t> blob, std::span<ct::Step> out, std::uint8_t* dropped = nullptr, ct::DeepChecks* deep = nullptr);

bool same(const ct::Step& a, const ct::Step& b);

}  // namespace k2::report_card::steps
