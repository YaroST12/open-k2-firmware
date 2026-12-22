// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2 screen's compact form of a Black Box diagnosis (k2/pd/diag.hpp): the full lines are up to 79 characters, the
// panel's rows are 16 (Home row 1), 23 and 31. Every text here fits its row by construction (no cut, no wrap; the
// host tests feed worst-case numbers): a fixed label per finding, its evidence in a 12 px note, a short verdict.
// Units follow the screen's copy rules (no space: "20V3.25A"). Pure, no I/O.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/pd/diag.hpp"

namespace k2::pd::diag::screen {

inline constexpr std::size_t kLabelChars = 16;     // a RowList label (font 16 from x28, beside a 6-char tail) and Home row 1
inline constexpr std::size_t kTailChars = 6;       // the tail: the finding's time, m:ss, "1h05m", "12h05m", "1111h"
inline constexpr std::size_t kNoteChars = 29;      // the focused row's note (font 12 from x28, 174 px on the 208 px canvas)
inline constexpr std::size_t kVerdictChars = 27;   // a footer or a full-width 16 px line
inline constexpr std::size_t kCountChars = 6;      // a finding's count beside its label: "3x" .. "65535x"

// One row of the screen list: the findings in rank order, then the healthy lines, then the data lanes.
struct Row {
    Sev sev = Sev::Ok;                              // Ok for a healthy line and the lanes
    bool lanes = false;                             // the data-lane row (no verdict about it: they are not observed)
    std::array<char, 24> label{};                   // <= kLabelChars
    std::array<char, 12> tail{};                    // <= kTailChars, empty for no time
    std::array<char, 40> note{};                    // <= kNoteChars
    std::array<char, 8> count{};                    // "3x" (<= kCountChars), empty when the finding counts nothing
};
unsigned row_count(const Report& r);                // 0 before any session
bool row(const Report& r, unsigned idx, Row& out);
// A row's count and note as one line ("3x, could not be decoded"; <= kNoteChars): the Log stamp's sub-line.
void evidence(const Row& w, std::span<char> out);

// "Link OK, power short" (<= kVerdictChars); "No PD session yet" for an empty report.
void verdict(const Report& r, std::span<char> out);
// Home row 1: the top finding's label when it is a Fail or a Warn, else the state ("Healthy", "Contract unseen", ...);
// "No PD session" for an empty report. <= kLabelChars. `sev` gets the colour's severity (Ok = dim, no alarm).
// `hide` skips findings by index (bit i = r.f[i]): the first Fail or Warn not hidden names the row, else the state.
void word(const Report& r, std::span<char> out, Sev& sev, std::uint16_t hide = 0);
// An event finding reports something that happened (a reset, a refused request, a VBUS dip, a garbled frame); a condition
// describes the session as it stands (power short, pinned at the limit, a 5 V contract, a 3 A cable). Home row 1 shows an
// event's word for one dwell after it first appears (home::DiagDwell); a condition's word stays while it holds. The Diag
// page lists both, always.
bool is_event(Code c);
// True when word() is the top finding's label (a Fail or a Warn leads a session that saw PD, or the state's own info finding: K2 is the
// sink, no contract made, contract missed), so a page that shows the word
// as a stamp must not list that finding again.
bool names_top_finding(const Report& r);
// The worst severity of the findings (Ok when none).
Sev worst(const Report& r);

}  // namespace k2::pd::diag::screen
