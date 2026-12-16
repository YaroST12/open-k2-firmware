// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Rd seek: when the K2 puts its own Rd on a line that the passive scan picked (no Rd was on any line then), and nothing
// answers it, the line pick was wrong. Pure timing and budget (host-tested in tests/test_rdseek.cpp).
//
// Why a passive pick can be wrong: with no Rd on either line the comparator reads whatever the nets float to. A source that
// shows its Rp only once it sees an Rd (a sink-detect-first / DRP-toggling source, an Anker splitter fed by a 140 W
// charger) leaves its CC lines open, and a coupled net (the PLUS key shares CC2) can read 1.2 V or more with nothing behind
// it. The scan then reports an attach on that line. The first Rd the K2 presents (a re-read, the charger test START, a PD
// trigger) goes on the same wrong line, reads 0 V, and ended in a "no Rp on the active line" detach after 500 ms without
// the other line ever being tried (hardware 2026-11-09). A real sink presents its Rd on the line, and on
// no answer toggles to the other one: this does the same, one Rd at a time (never Rd on both lines: that pair is the Debug
// Accessory signature, a source that sees it turns its Rp off).
//
// The passive pick itself is not changed: an open Rp reads 3.3 V (rejected as VCONN-level already) and a source over a
// real sink's Rd reads 0.4-1.9 V, the range a coupled net also falls into, so no level alone tells the two apart inline.
#pragma once
#include <cstdint>

#include "k2/pd/pd_ccscan.hpp"

namespace k2::pd {

inline constexpr std::uint32_t kRdSeekDwellMs = 200;   // Rd on, no Rp this long: the line is wrong (a sink's tCCDebounce is 100-200 ms; the pin path's Rp came ~20 ms after the Rd)
inline constexpr std::uint8_t kRdSeekMoves = 3;        // A -> B -> A -> B; then the ordinary 500 ms no-Rp detach on the last line
// pattern slow-rp-wake (2026-11-09, Anker 2-way splitter behind a Baseus 140 W): a source that is
// there but asleep reads ~3.0-3.3 V OPEN (its standby sink-detect pull-up, high impedance) and collapses below 200 mV
// (BC_LVL=0) under our Rd - a real Rp never does that (even the default-USB Rp holds ~0.4 V against 5.1 kOhm). Its 3 A Rp
// showed 1072 ms after the Rd landed on its line (bb-pin2b.txt). So a line that read the standby signature open gets
// kSlowWakeDwellMs before the seek moves off it; a line without the signature keeps kRdSeekDwellMs (the wrong-line case
// of d615f3e), and if only the OTHER line had the signature the seek goes there first (moves at once).
inline constexpr std::uint32_t kSlowWakeDwellMs = 2000;   // the measured wake was 1072 ms
inline constexpr std::uint32_t kDarkAttachMs = 3000;       // an attach with no VBUS and no PD this long is a dark port (IdleWake::dark_attach)
inline constexpr std::int32_t kDarkVbusMv = 3000;          // VBUS below this is dark (the detach rule's 3 V)
inline constexpr std::int32_t kStandbyOpenMv = 2800;      // the open standby reading is ~3.0-3.3 V; a coupled net reads less
inline constexpr std::int32_t kStandbyOpenHiMv = 3150;   // at/above this an open Rp or VCONN reads the 3.3 V rail, not a standby pull-up
// The standby-signature WINDOW of an open (no-Rd-of-ours) reading: [kStandbyOpenMv, kStandbyOpenHiMv). Below the
// bottom a coupled net (the CC2 bias net reads 1.69 V) or an Ra; at/above the top a real open Rp / VCONN. The idle
// "Source asleep" hint (ui_connection) decides from this window; the seek's own standby() keeps its open-ended
// bound, the one it was hardware-verified with.
constexpr bool standby_signature(std::int32_t open_mv) { return open_mv >= kStandbyOpenMv && open_mv < kStandbyOpenHiMv; }
// idle-wake-2 (bench 2026-11-10): the open levels the idle wake decides from. The UI feeds
// the ADC levels one tick late (a ~15 ms average, refreshed every ~20 ms), so the first samples after our Rd went on or came
// off carry the old Rd's tail (cc1 = 6 mV under the old Rd, noted as "open"), and CC2 spikes to 3.28 V for a tick during a
// FUSB302 measurement pulse. An open level is noted only after the Rd has been in its present state for kOpenSettleMs, and
// only when two samples of distinct ADC refreshes (>= kOpenGapMs apart) agree within kOpenStableMv.
inline constexpr std::uint32_t kOpenSettleMs = 150;
inline constexpr std::uint32_t kOpenGapMs = 20;
inline constexpr std::int32_t kOpenStableMv = 250;
// A hold that no Rp answers for kIdleUnansweredDwells dwells is on the wrong line (a spike noted as the standby signature) or
// on a source that never wakes: Rd comes off for kIdleReadMs (settle + a stable pair, with room) and the open levels are read
// again, instead of re-arming the same line for ever.
inline constexpr std::uint8_t kIdleUnansweredDwells = 2;
inline constexpr std::uint32_t kIdleReadMs = 600;

class RdSeek {
public:
    // A fresh attach picked by a scan (or a detach): the whole budget again. With `keep_open` the open readings STAY:
    // they were taken while no Rd of ours was on any line and are the only standby-signature evidence a later Rd
    // presentation has (the sleeping-port row, 2026-11-10: reset() used to wipe them on attach, so an idle K2 never held
    // a steady Rd long enough to wake a sleeping source). The driver passes the Wake sleeping port setting: off, the
    // readings are wiped exactly as before that feature (the seek's slow-dwell evidence then lives only until the next
    // attach, as it always did).
    void reset(bool keep_open = true) {
        silent_ = false; since_ = 0; moves_ = 0;
        if (!keep_open) open_mv_[0] = open_mv_[1] = -1;
    }
    void clear() { *this = RdSeek{}; }   // a boot: nothing is known about any line yet
    // The open (no Rd of ours on any line) ADC reading of a line, noted by the scan while no Rd is presented and kept for
    // when our Rd sits on a line: "high open, collapses under Rd" is the standby signature of a sleeping source.
    void note_open(std::uint8_t line, std::int32_t mv) { if (line >= 1 && line <= 2) open_mv_[line - 1] = mv; }
    std::int32_t open_mv(std::uint8_t line) const { return line >= 1 && line <= 2 ? open_mv_[line - 1] : -1; }
    // The Rd state on the lines changed (any PDWN bit written on or off): the ADC levels fed in the next kOpenSettleMs are the
    // old state's tail (one tick late) and say nothing about the open lines.
    void rd_changed(std::uint32_t now) { settle_until_ = now + kOpenSettleMs; have_prev_ = false; }
    // One feed per UI tick: the ADC levels of both nets. `rd_on`: any Rd of ours is on a line now. Notes a line's open level
    // only with no Rd on, after the settle, and when it agrees with the previous distinct-refresh sample (a spike does not).
    void feed_open(std::uint32_t now, bool rd_on, std::int32_t mv1, std::int32_t mv2) {
        if (rd_on || static_cast<std::int32_t>(now - settle_until_) < 0) { have_prev_ = false; return; }
        if (have_prev_) {
            if (now - prev_ts_ < kOpenGapMs) return;   // the same ADC refresh again: not a second sample
            if (mv1 >= 0 && absdiff(mv1, prev_[0]) <= kOpenStableMv) note_open(1, mv1);
            if (mv2 >= 0 && absdiff(mv2, prev_[1]) <= kOpenStableMv) note_open(2, mv2);
        }
        prev_[0] = mv1; prev_[1] = mv2; prev_ts_ = now; have_prev_ = true;
    }
    // The readings are doubtful (an unanswered hold): forget them, the next stable pair writes fresh ones.
    void invalidate_open() { open_mv_[0] = open_mv_[1] = -1; have_prev_ = false; }
    bool standby(std::uint8_t line) const { return line >= 1 && line <= 2 && open_mv_[line - 1] >= kStandbyOpenMv; }
    // One call per poll while attached. `line`: the active CC line. `eligible`: the Rd on the active line is the K2's own,
    // put there by an active feature after the line was picked (never inline, never a key mode's pin, never the Ra mode,
    // never a forced line, never once PD traffic or VBUS has shown the line alive). `rp_seen`: the comparator sees an Rp on
    // the active line. Returns true once when the Rd should move to the other line; the caller then attaches there (the
    // next update starts a new dwell).
    bool update(std::uint32_t now, std::uint8_t line, bool eligible, bool rp_seen) {
        if (!eligible || rp_seen) { silent_ = false; return false; }
        if (moves_ >= kRdSeekMoves) return false;
        // pattern slow-rp-wake: the active line read the standby signature open and is now collapsing under our Rd (no
        // Rp) - the source is there but asleep, its Rp measured 1072 ms after the Rd: stay kSlowWakeDwellMs before
        // moving. If only the OTHER line had the signature, go there first: move at the first silent poll.
        if (!standby(line) && standby(line == 1 ? 2 : 1)) { ++moves_; silent_ = false; return true; }
        const std::uint32_t dwell = standby(line) ? kSlowWakeDwellMs : kRdSeekDwellMs;
        if (!silent_) { silent_ = true; since_ = now; return false; }
        if (now - since_ < dwell) return false;
        ++moves_;
        silent_ = false;
        return true;
    }
    // True while the seek is dwelling on a standby-signature line: the ordinary 500 ms no-Rp detach on the active line
    // must not fire inside that window (the sleeping source has not answered yet; that is not a detach).
    bool holding_slow(std::uint32_t now, std::uint8_t line) const {
        return silent_ && moves_ < kRdSeekMoves && standby(line) && now - since_ < kSlowWakeDwellMs;
    }
    std::uint8_t moves() const { return moves_; }
private:
    bool silent_ = false;
    std::uint32_t since_ = 0;
    std::uint8_t moves_ = 0;
    static constexpr std::int32_t absdiff(std::int32_t a, std::int32_t b) { return a < b ? b - a : a - b; }
    std::int32_t open_mv_[2] = {-1, -1};
    std::uint32_t settle_until_ = 0;   // levels fed before this are the previous Rd state's tail
    std::int32_t prev_[2] = {-1, -1};  // the previous settled sample (a stable pair is needed)
    std::uint32_t prev_ts_ = 0;
    bool have_prev_ = false;
};

// The direct-plug line fallback (pattern direct-plug-one-line-wake, 2026-11-11, a 100 W charger plugged straight into the K2's
// top port): with the source's receptacle against ours BOTH CC lines carry its Rp, the
// scan picks one of them, and a charger that wakes only with the Rd on the other line stayed dark for ever (Rd on CC1: the Rp
// divider read 1.64 V, no VBUS for 7.5 s; Rd on CC2: Source_Capabilities 210 ms later). The old seek moves only off a line
// with no Rp, and the key-mode move "a direct plug stays". So when our single Rd sits on a line that shows the Rp, the other
// line (no Rd of ours on it) also reads high, and VBUS has not come up, the Rd moves to the other line, one line at a time
// (never both: the Debug Accessory signature). Schedule: first line 1.5 s, other line 1.5 s, first line 5 s, other line 5 s,
// then stay: a slow waker (pattern slow-rp-wake, 3.86 s on the right line) needs the longer pass. Never for a line somebody
// pinned or forced (the caller's `eligible`), never once VBUS or PD traffic has shown a line alive.
inline constexpr std::uint32_t kLineTrialMs[4] = {1500, 1500, 5000, 5000};   // the dwell on the line the Rd is on, per try
inline constexpr std::uint8_t kLineTrialMoves = 3;                            // A -> B -> A -> B, the fourth dwell stays
inline constexpr std::uint32_t kOtherRpStableMs = 60;   // the other line reads high this long before it counts (CC2 spikes for a tick during a chip measurement)

class LineFallback {
public:
    void reset() { *this = LineFallback{}; }   // a fresh attach or a detach: the whole schedule again
    // One call per poll while attached. `eligible`: the Rd on the line is the K2's own and free to move (an active feature,
    // never inline, never a pinned / forced line, never the Ra mode, no PD traffic yet). `rp_seen`: the comparator sees the
    // Rp over our Rd on the line. `vbus_dark`: VBUS is below 3 V. `other_rp`: the line without our Rd reads high (>= the
    // standby level). Returns true once when the Rd should move to the other line; the next update starts the next dwell.
    bool update(std::uint32_t now, bool eligible, bool rp_seen, bool vbus_dark, bool other_rp) {
        if (!eligible) { armed_ = false; high_ = false; return false; }
        if (!vbus_dark) { done_ = true; armed_ = false; high_ = false; return false; }   // a line is alive: it is the source's
        if (done_) return false;
        if (other_rp) { if (!high_) { high_ = true; high_since_ = now; } } else high_ = false;
        if (!rp_seen) { armed_ = false; return false; }   // no Rp over our Rd: the old seek's business, the clock restarts
        if (!armed_) { armed_ = true; since_ = now; return false; }
        if (high_ && now - high_since_ >= kOtherRpStableMs) direct_ = true;
        if (moves_ >= kLineTrialMoves) return false;
        if (!direct_ || now - since_ < kLineTrialMs[moves_]) return false;
        ran_ms_ = now - since_;
        ++moves_;
        since_ = now;
        high_ = false;    // the readings of the move's own tick are the old Rd's tail
        direct_ = false;  // proven again on the new line (our old one, now without Rd, must read high again)
        return true;
    }
    std::uint8_t moves() const { return moves_; }
    // How long the dwell that just ended ran (for the log line), valid after update() returned true.
    std::uint32_t ran_ms() const { return ran_ms_; }
    // A direct plug is being tried: the schedule has a move left or its last dwell is still running.
    bool live(std::uint32_t now) const {
        if (!armed_ || done_ || !(direct_ || moves_ > 0)) return false;
        return moves_ < kLineTrialMoves || now - since_ < kLineTrialMs[kLineTrialMoves];
    }
private:
    bool armed_ = false;     // the dwell clock runs (Rp seen over our Rd, eligible, VBUS dark)
    bool done_ = false;      // VBUS came up in this attach: no more moves
    bool direct_ = false;    // the other line has read high for kOtherRpStableMs: a direct plug
    bool high_ = false;
    std::uint32_t high_since_ = 0;
    std::uint32_t since_ = 0;
    std::uint32_t ran_ms_ = 0;
    std::uint8_t moves_ = 0;
};

// pattern vbus-cut-rp-stays (NOVOO 100W C2 on the top plug with a phone on its USB-A port, 2026-12-16): the port gives plain 5 V
// (no PD) under our Rd, then cuts VBUS itself ~8.1 s later while its Rp stays on the line. The VBUS-low detach re-attaches on a
// dark line, and the line trial above then moved the Rd at 1.5 s: the charger saw its sink leave, restarted, and cut again (the
// A port with it) every ~14.4 s. A line whose Rp outlived the cut is the source's, proven: the re-attach after that detach keeps
// it and runs no line trial, like a phone's fixed Rd. Only for our own Rd and an attach with no PD at all; the proof is consumed
// by the next attach within kCutReattachMs (the scan re-latches ~0.5 s after the detach) and ends with any other detach.
inline constexpr std::uint32_t kCutReattachMs = 2000;

class CutHold {
public:
    void clear() { *this = CutHold{}; }
    // The VBUS-low detach fired on `line`: `rp_kept` the comparator still sees the Rp there, `own` the Rd is ours (not inline),
    // `pd_seen` a PD frame decoded on this attach. Returns true when the next attach should keep the line.
    bool on_vbus_detach(std::uint32_t now, std::uint8_t line, bool rp_kept, bool own, bool pd_seen) {
        clear();
        if (!rp_kept || !own || pd_seen || (line != 1 && line != 2)) return false;
        line_ = line;
        at_ = now;
        return true;
    }
    // The line the scan should prefer now (0: none).
    std::uint8_t pending(std::uint32_t now) const { return line_ != 0 && now - at_ <= kCutReattachMs ? line_ : 0; }
    // A fresh attach on `line`: true when it is the cut line, which is then held for this attach. Any attach consumes the proof.
    bool on_attach(std::uint32_t now, std::uint8_t line) {
        held_ = pending(now) == line && line != 0 ? line : 0;
        line_ = 0;
        return held_ != 0;
    }
    std::uint8_t held() const { return held_; }   // 1 / 2: the attach keeps its line after a cut; 0: no hold
    void vbus_back() { held_ = 0; }                 // the port is up again: an ordinary attach (the next cut proves it again)
private:
    std::uint8_t line_ = 0, held_ = 0;
    std::uint32_t at_ = 0;
};

// The passive listen hunt (inline, 2026-11-24: one plug orientation decoded nothing until the cable was flipped). The attach
// scan names the line from DC levels alone, and inline both nets can look like CC (a source's Rp on both pins of a plug, an Ra
// or the board's CC2 bias net on the unused one); nothing tested the pick against BMC. So while the K2 presents nothing of its
// own, VBUS is up and no frame has decoded on the line for the dwell, the receiver (MEAS_CC only) tries the other line. Above
// vSafe5V a contract was made, so traffic will come (a PPS sink asks every <= 10 s): it keeps alternating; at 5 V it stops.
// The first dwell outlasts a correct line's first frame (tFirstSourceCap 250 ms after vSafe5V, slow chargers later): the hunt must
// never pull a right pick off before the caps arrive. It also stays where the other net cannot be a CC line: no Rp there, the
// Ra rule names our net (other < own / 2), or the other reads open Rp / VCONN while ours sits in the Rd window.
inline constexpr std::uint32_t kRxHuntDwellMs[4] = {1000, 1000, 3000, 11000};   // the last one repeats
inline constexpr std::uint8_t kRxHuntMoves5V = 4;
inline constexpr std::int32_t kRxHuntVbusMv = 4400, kRxHuntContractMv = 5500;
inline constexpr std::int32_t kRxHuntDeadMv = 200;   // the other net known below this: no Rp there, so no BMC either

class RxHunt {
public:
    void reset() { *this = RxHunt{}; }
    // One call per poll while attached. `eligible`: passive (no Rd, VCONN or Auto-CRC of ours, no pinned or forced line).
    // `heard`: a PD frame decoded on this line since the attach. `other_mv` / `own_mv`: ADC levels of the nets, -1 unknown.
    // Returns true once when the receiver should move to the other line.
    bool update(std::uint32_t now, bool eligible, bool heard, std::int32_t vbus_mv, std::int32_t other_mv, std::int32_t own_mv = -1) {
        if (heard) done_ = true;   // latched: a unit reset that clears the driver's traffic flag does not restart the hunt
        if (!eligible || done_ || vbus_mv < kRxHuntVbusMv) { armed_ = false; return false; }
        if (!armed_) { armed_ = true; since_ = now; return false; }
        if (now - since_ < kRxHuntDwellMs[moves_ < 3 ? moves_ : 3]) return false;
        if (vbus_mv < kRxHuntContractMv && moves_ >= kRxHuntMoves5V) return false;
        since_ = now;
        if (other_mv >= 0 && other_mv < kRxHuntDeadMv) return false;
        if (ra_rule_line(own_mv, other_mv) == 1) return false;
        if (own_mv >= kRdWindowLoMv && own_mv <= kRdWindowHiMv && other_mv > kRdWindowHiMv) return false;
        if (moves_ < 0xFF) ++moves_;
        return true;
    }
    std::uint8_t moves() const { return moves_; }
private:
    bool armed_ = false;
    bool done_ = false;      // a frame decoded on the line in this attach
    std::uint8_t moves_ = 0;
    std::uint32_t since_ = 0;
};

// The idle wake (pattern slow-rp-wake, idle path, 2026-11-10): an idle K2 with no source detected and no Rd of its
// own presents none, so a sleeping source - the splitter's port with nothing attached, one CC line reading the
// standby signature open, VBUS 78 mV, "No source" - is never asked and never wakes; only a pinned re-read woke it
// (be3f589). So the idle/no-source path treats a line that read the standby signature open (>= kStandbyOpenMv) as a
// sleeping source and holds our Rd on that ONE line for kSlowWakeDwellMs at a time: a sleeping source's Rp measured
// 1072 ms after the Rd, an awake source's Rp answers within tCCDebounce, and the ~2 Hz scan attaches on the line
// once it does (the PD list on screen without any pin). When both lines read the signature the hold alternates line
// by line every dwell - never Rd on both lines (the Debug Accessory signature). The caller gates this to the plain
// passive idle: never with a sink downstream, a boot pin, a run start, an active operation, a forced line or a live
// VBUS - nobody else owns the idle Rd.
// It is an opt-in (Settings > Wake sleeping port, default off): an idle Rd breaks the passive-idle invariants (a plain
// boot and a waiting charger present no Rd), so disabled it picks no line, whatever the open readings say.
class IdleWake {
public:
    void reset() {   // the setting itself stays
        holding_ = false; line_ = 0; attached_ = 0; last_ = 0; since_ = 0;
        unanswered_[0] = unanswered_[1] = 0; reading_ = false; reread_ = false;
    }
    void set_enabled(bool on) { enabled_ = on; if (!on) reset(); }
    bool enabled() const { return enabled_; }
    // One call per idle poll. `open1`/`open2`: the open (no-Rd) readings kept by the scan (RdSeek::open_mv, noted
    // while no Rd is presented, so they stay put while the hold has our Rd on). Returns the line to hold Rd on
    // (1/2), or 0 when no line reads the signature. A dwell that ran out re-arms in the same call, so the Rd is
    // held steadily (the sleeping source must see one steady Rd, not a blinking one).
    std::uint8_t update(std::uint32_t now, std::int32_t open1, std::int32_t open2) {
        attached_ = 0;   // an idle poll means no attach is holding the window open any more
        if (!enabled_) return 0;
        if (reading_) {   // Rd is off while the open levels are read again
            if (now - read_since_ < kIdleReadMs) return 0;
            reading_ = false;
        }
        if (holding_ && now - since_ >= kSlowWakeDwellMs) {   // the dwell ran out, no Rp answered: release, re-decide now
            const std::uint8_t ended = line_;
            holding_ = false; line_ = 0;
            if (++unanswered_[ended - 1] >= kIdleUnansweredDwells) {   // this line, twice without an answer: the pick is doubtful
                unanswered_[0] = unanswered_[1] = 0; reading_ = true; read_since_ = now; reread_ = true;
                return 0;
            }
        }
        if (!holding_) {
            const bool s1 = open1 >= kStandbyOpenMv, s2 = open2 >= kStandbyOpenMv;
            std::uint8_t pick = 0;
            if (s1 && s2) pick = last_ == 1 ? 2 : last_ == 2 ? 1 : (open1 >= open2 ? 1 : 2);
            else if (s1) pick = 1;
            else if (s2) pick = 2;
            if (pick != 0) { holding_ = true; line_ = pick; last_ = pick; since_ = now; }
        }
        return line_;
    }
    // An attach took the line while the hold was on it: the 500 ms no-Rp detach must stay off for the rest of the
    // dwell window, same as the seek's holding_slow (the sleeping source may still be waking when the scan picks
    // its line - that is not a detach).
    void on_attach(std::uint8_t line) { if (holding_) { attached_ = line; holding_ = false; line_ = 0; } }
    // The Rp answered on the active line: the window is over, exactly like the seek's rp_seen clearing silent_.
    void on_rp_seen() { attached_ = 0; }
    bool holding_slow(std::uint32_t now, std::uint8_t line, std::int32_t open_mv_line) const {
        return attached_ != 0 && attached_ == line && open_mv_line >= kStandbyOpenMv && now - since_ < kSlowWakeDwellMs;
    }
    std::uint8_t line() const { return holding_ ? line_ : 0; }
    // The Rd-release window of an unanswered hold is open: nothing is held, the open levels are being read again.
    bool reading(std::uint32_t now) const { return reading_ && now - read_since_ < kIdleReadMs; }
    // True once per window, at its start: the caller wipes the stale open levels (RdSeek::invalidate_open) and drops Rd.
    bool take_reread() { const bool r = reread_; reread_ = false; return r; }
    // When the current hold started (a re-arm after the dwell moves it): the caller logs each dwell, not only a line change.
    std::uint32_t since() const { return since_; }
    // A dark attach: the passive scan latched a line (the sleeping port's Rp shows on it) but VBUS never came (< 3 V) and no
    // PD message was decoded for kDarkAttachMs. Nothing detaches that on its own (the comparator keeps seeing the Rp, and the
    // VBUS rule needs VBUS to have been up first), and an attach holds the idle path off, so with the setting on the wake
    // would never run again (bench rig 2026-11-10). It is the sleeping-port case itself: release the attach, hold Rd.
    // Disabled: never (the attach stays as it always did).
    bool dark_attach(std::uint32_t now, std::uint32_t attach_ms, std::int32_t vbus_mv, bool pd_traffic) const {
        return enabled_ && !pd_traffic && vbus_mv < kDarkVbusMv && now - attach_ms >= kDarkAttachMs;
    }
private:
    bool enabled_ = false;       // Settings > Wake sleeping port
    bool holding_ = false;
    std::uint8_t line_ = 0;      // the held line
    std::uint8_t attached_ = 0;  // the line an attach took over during the hold (the detach hold-off window)
    std::uint8_t last_ = 0;      // the line held last (alternate when both lines read the signature)
    std::uint32_t since_ = 0;    // when the current hold started
    std::uint8_t unanswered_[2] = {0, 0};   // per line: dwells that ran out with no attach and no Rp since the last reset / re-read (alternating lines do not add up)
    bool reading_ = false;            // the Rd-release window (re-reading the open levels) is open
    bool reread_ = false;             // the window just opened: the caller still has to wipe the stale readings
    std::uint32_t read_since_ = 0;    // when the window opened
};

}  // namespace k2::pd
