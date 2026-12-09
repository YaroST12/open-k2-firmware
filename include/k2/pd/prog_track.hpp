// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The voltage fold / track break finding on an UPWARD sweep of a programmable (PPS or AVS) range, pure rules shared by the
// charger-test deep sweeps and the PD Spec SPT.6 sweeps (host-tested in tests/test_prog_track.cpp).
//
// Input: the ordered (requested, settled) points of one APDO's upward sweep, in mV, the settled value being the same one the
// step verdict uses (a tail mean, not a single sample). The finding is extra to the per-step verdicts: a source that tracks
// 60-95 mV low passes every row of a +-5 % band and still shows the shape the FH22 has, where every request at or above 20.0 V
// folds to its fixed 20 V setpoint at 19.40-19.43 V (a -481 mV step between the 19.98 V and 20.00 V requests of a 20 mV run).
//
//   Fold  = the settled level is MORE than kTrackFoldMv BELOW the previous step's settled level while the request rose.
//           The margin comes from the meter and the spec: the monitor scatters by sd ~3.5 mV and up to +-13 mV per sample (the
//           tail mean far less), two settled values differ by 26 mV at the very worst, and the programming DNL is -1 LSB
//           (-20 mV: a 20 mV request may give 0 mV, so "equal or a little lower" is the spec, never a finding). 50 mV is above
//           both together with room. Equal or a tiny fall is not a fold; a fall of exactly 50 mV is not one either.
//   Break = no fold, but the offset (request - settled) GREW by more than kTrackBreakMv between neighbouring steps: the
//           output fell behind the request without falling (a plateau at a 500 mV step). Offsets of real sources move by under
//           ~100 mV between neighbours (FH22 tracks within 95 mV, the others within 70 mV), so 150 mV clears them. At steps of
//           100 mV or less a fall-behind of that size is already a fold, so a break only shows at 500 mV and up. An offset that
//           SHRINKS is the output catching up (a first point still settling, a low edge) - not a source that stopped following.
//   Base  = a step is judged from the previous settled level, or from the previous REQUEST when the output sat above it: a point
//           read above its request (an overshoot not yet settled, the UGREEN 65W at 10.02 V and 16.04 V, 2026-12-09) is no
//           level the output fell from, and coming back to the request is tracking. A source tracking below its request (the
//           FH22) is judged as before.
//   Hold  = (TrackScan, the sweep-level finding) a finding stands only while the output stays behind: a later point whose
//           offset is back within kTrackFoldMv of the offset before the finding (an overshoot counted as 0) withdraws it, and
//           the scan goes on. A fold is the output staying down (the FH22 stays at 19.4 V for every request above 20 V); a
//           one-point dip the sweep climbs back from is not one. A finding at the last point stands. PD Spec judges each
//           step on its own (track_behind, a scored per-step check) and does not hold.
//   Dip   = a withdrawn FOLD whose level sat MORE than kTrackDipMv below its base: the charger test's own caution ("dips to",
//           user decision 2026-12-10), never "folds back"; a fold that stands wins over it. Deeper than the fold margin: a dip
//           is one point with no later point to confirm it, so the 46 mV worst case of meter scatter plus DNL gets twice the
//           room rather than 4 mV, and the dip point then always sits more than 100 mV under its own request (the base is at or
//           under the previous request), outside the sweep's pass window (result_layout::kSweepPassMv): the saved card, which
//           keeps no sweep reason, shows the same point as its deviation caution. The UGREEN overshoot is no finding at all.
//   Only the first finding that stands is kept (after a fold every later point sits on the plateau). A request that did not
//   rise (a downward step, a repeat) is not judged: the rules are for the upward sweep.
#pragma once
#include <cstdint>

namespace k2::pd {

enum class Track : uint8_t { None = 0, Fold, Break };

inline constexpr int kTrackFoldMv = 50;    // the settled level fell by more than this while the request rose
inline constexpr int kTrackBreakMv = 150;  // the offset (request - settled) grew by more than this without a fold
inline constexpr int kTrackDipMv = 100;    // a withdrawn fold whose level fell more than this below its base is a dip

// The level a step is judged from: the previous settled level, capped at its request (an overshoot is no baseline).
constexpr int track_base(int prev_req, int prev_settled) { return prev_settled < prev_req ? prev_settled : prev_req; }
// How far the offset (request - settled) grew over one upward step: the request step minus what the output moved from the base
// (negative: the output caught up). A measurement for a scored check: it is a finding when it exceeds track_limit(step).
constexpr int track_behind(int prev_req, int prev_settled, int req, int settled) {
    return (req - prev_req) - (settled - track_base(prev_req, prev_settled));
}
// The most the offset may grow over a request step of step_mv: a fold is a fall of kTrackFoldMv + the step (the settled level
// fell by more than the margin), a break is kTrackBreakMv, whichever comes first (min(step + 50, 150)).
constexpr int track_limit(int step_mv) { return step_mv + kTrackFoldMv < kTrackBreakMv ? step_mv + kTrackFoldMv : kTrackBreakMv; }

// One step: the point before (prev_req, prev_settled) and the point now. Stateless.
constexpr Track track_step(int prev_req, int prev_settled, int req, int settled) {
    if (req <= prev_req) return Track::None;
    if (track_behind(prev_req, prev_settled, req, settled) <= track_limit(req - prev_req)) return Track::None;
    return settled - track_base(prev_req, prev_settled) < -kTrackFoldMv ? Track::Fold : Track::Break;
}

// A sweep in progress: feed() the points in order, read the finding that stands (Hold above). The first point only primes the scan.
class TrackScan {
public:
    void clear() { *this = TrackScan{}; }
    void feed(int req_mv, int settled_mv) {
        dipped_ = false;
        if (kind_ != Track::None && req_mv - settled_mv <= held_offset() + kTrackFoldMv) {   // recovered: withdrawn
            dipped_ = kind_ == Track::Fold && to_ < track_base(req_ - step_, from_) - kTrackDipMv;
            kind_ = Track::None;
        }
        if (primed_ && kind_ == Track::None) {
            const Track k = track_step(prev_req_, prev_settled_, req_mv, settled_mv);
            if (k != Track::None) { kind_ = k; req_ = req_mv; step_ = req_mv - prev_req_; from_ = prev_settled_; to_ = settled_mv; }
        }
        prev_req_ = req_mv;
        prev_settled_ = settled_mv;
        primed_ = true;
    }
    bool found() const { return kind_ != Track::None; }   // a finding that stands (so far)
    // The last feed() withdrew a dip (Dip above): req_mv() / to_mv() name it until the next finding.
    bool dipped() const { return dipped_; }
    Track kind() const { return kind_; }
    int req_mv() const { return req_; }        // the request that folded / broke
    int from_mv() const { return from_; }      // the settled level of the step before
    int to_mv() const { return to_; }          // the settled level of the step itself
    int step_mv() const { return step_; }      // the request step (this request minus the previous one)

private:
    // The offset before the finding (request - settled of the step before), an overshoot counted as 0.
    int held_offset() const { const int o = req_ - step_ - from_; return o > 0 ? o : 0; }
    int prev_req_ = 0, prev_settled_ = 0;
    int req_ = 0, from_ = 0, to_ = 0, step_ = 0;
    Track kind_ = Track::None;
    bool primed_ = false;
    bool dipped_ = false;
};

}  // namespace k2::pd
