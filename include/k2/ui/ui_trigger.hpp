// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// FC input: Pick -> Edit -> Review -> Apply. Editing only changes a draft; each HV apply
// needs two short OK presses bound to the exact value and source session. BACK stops first
// while running, including a long BACK. Long +/- makes one coarse draft change, never repeats.
#pragma once
#include <array>
#include <cstdint>

#include "k2/core/strpack.hpp"
#include "k2/core/bss_zero.hpp"
#include "k2/core/math_opt.hpp"
#include "k2/core/round.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/fastcharge/fc_scan.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_events.hpp"
#include "k2/ui/ui_labels.hpp"

namespace k2::trig {

inline constexpr int kEntries = 10;            // SCAN + the nine protocols
inline constexpr uint32_t kArmWindowMs = 3000;
inline constexpr int kSafeMv = 5000;           // no confirmation up to and including this
inline constexpr int kNoCeilingMv = 20000;

enum class Run : uint8_t { Idle, Scan, Live, Negotiating };
enum class Stage : uint8_t { Pick, Edit, Review, Live };

enum class Kind : uint8_t { Scan, Levels, Range, Fixed };

struct Entry {   // 16-bit fields: every value is under 20 V in mV (24 B a row, not 44)
    const char *name;
    fc::Proto proto;
    Kind kind;
    uint8_t n;                        // Levels: number of levels
    std::array<uint16_t, 4> mv;       // Levels: the levels, ascending
    uint16_t lo, hi, step;            // Range: bounds and step
    uint16_t def;                     // default target
};

inline constexpr std::array<Entry, kEntries> kList = {{
    {"Scan",    fc::Proto::Qc2,         Kind::Scan,   0, {0, 0, 0, 0},                 0, 0, 0,         0},
    {"QC2",     fc::Proto::Qc2,         Kind::Levels, 4, {5000, 9000, 12000, 20000},   0, 0, 0,         9000},
    {"QC3",     fc::Proto::Qc3,         Kind::Range,  0, {0, 0, 0, 0},                 3600, 20000, 200, 9000},
    {"QC3+",    fc::Proto::Qc3Plus,     Kind::Range,  0, {0, 0, 0, 0},                 3600, 12000, 200, 9000},
    {"AFC",     fc::Proto::Afc,         Kind::Levels, 2, {9000, 12000, 0, 0},          0, 0, 0,         9000},
    {"FCP",     fc::Proto::Fcp,         Kind::Levels, 3, {5000, 9000, 12000, 0},       0, 0, 0,         9000},
    {"SCP",     fc::Proto::Scp,         Kind::Range,  0, {0, 0, 0, 0},                 3000, 11000, 1000, 5000},
    {"VOOC",    fc::Proto::Vooc,        Kind::Fixed,  0, {0, 0, 0, 0},                 0, 0, 0,         5000},
    {K2_P("SVOOC"),   fc::Proto::SuperVooc,   Kind::Fixed,  0, {0, 0, 0, 0},                 0, 0, 0,         5000},
    {K2_P("SVOOC65"), fc::Proto::SuperVooc65, Kind::Fixed,  0, {0, 0, 0, 0},                 0, 0, 0,         5000},
}};

inline const Entry &entry(int i) { return kList[static_cast<std::size_t>(i < 0 ? 0 : i >= kEntries ? kEntries - 1 : i)]; }

// The merged Trigger list (user 2026-12-05): the charger's PD offers (one blocked NoPd row without them), then Scan and the
// nine FC modes. A pick is its kind and index, never its row: a re-advertised PD list moves the FC rows under the cursor.
struct Pick {
    enum Kind : uint8_t { Pd, NoPd, Fc } kind = Pd;
    uint8_t index = 0;
};
inline int pd_rows(int pdos) { return pdos > 0 ? pdos : 1; }
inline int list_rows(int pdos) { return pd_rows(pdos) + kEntries; }
inline int first_fc_row(int pdos) { return pd_rows(pdos); }
inline Pick pick_at(int row, int pdos) {
    const int last = list_rows(pdos) - 1;
    row = row < 0 ? 0 : row > last ? last : row;
    if (row >= pd_rows(pdos)) return {Pick::Fc, static_cast<uint8_t>(row - pd_rows(pdos))};
    return {pdos > 0 ? Pick::Pd : Pick::NoPd, static_cast<uint8_t>(row)};
}
// Where the pick sits now; a PD offer the list no longer has falls back to the top row.
inline int row_of(Pick p, int pdos) {
    if (p.kind == Pick::Fc) return pd_rows(pdos) + (p.index < kEntries ? p.index : kEntries - 1);
    return p.kind == Pick::Pd && p.index < pdos ? p.index : 0;
}

class Model {
public:
    struct Req {
        enum Kind : uint8_t { None, Start, Scan, Stop, Retarget } kind = None;
        fc::Proto proto = fc::Proto::Qc2;
        int mv = 0;
        bool confirmed = false;
    };

    Model() { target_ = entry(sel_).def; }

    int sel() const { return sel_; }
    int target_mv() const { return scan_selected() ? 0 : target_; }
    int held_mv() const { return held_; }
    Stage stage() const { return stage_; }
    bool retargeting() const { return retarget_; }
    bool scan_selected() const { return sel_ == 0; }
    bool armed() const { return armed_; }
    uint32_t arm_left_s(uint32_t now) const {
        return armed_ && now - armed_ms_ < kArmWindowMs ? (kArmWindowMs - (now - armed_ms_) + 999) / 1000 : 0;
    }
    // The share of the confirm window still left, 1000 (just armed) .. 0: drives the draining bar.
    uint32_t arm_left_permille(uint32_t now) const {
        return armed_ && now - armed_ms_ < kArmWindowMs ? (kArmWindowMs - (now - armed_ms_)) * 1000u / kArmWindowMs : 0;
    }
    bool needs_confirm() const { return scan_selected() || target_ > kSafeMv; }
    bool can_step() const { const Entry &e = entry(sel_); return (e.kind == Kind::Levels && e.n > 1) || e.kind == Kind::Range; }
    bool available() const { return available_at(sel_); }
    // Entry i has something to apply under the ceiling (a Levels entry with every level above it does not).
    bool available_at(int i) const {
        const auto &e = entry(i);
        if (e.kind == Kind::Levels) {
            const int c = ceil_ < kSafeMv ? kSafeMv : ceil_;
            for (int k = 0; k < e.n; ++k) if (e.mv[static_cast<std::size_t>(k)] <= c) return true;
            return false;
        }
        return true;
    }
    // The merged list picks the entry directly (Pick only): its default target, clamped; any arm is dropped.
    void select(int i) {
        if (stage_ != Stage::Pick) return;
        sel_ = i < 0 ? 0 : i >= kEntries ? kEntries - 1 : i;
        target_ = entry(sel_).def;
        clamp();
        disarm();
    }

    // Clamp drafts to the monitor ceiling. Never rewrite an already-applied target; protocols
    // with no offered level under the ceiling remain visible but cannot apply.
    void set_ceiling(int mv) {
        if (ceil_ != mv) disarm();
        ceil_ = mv;
        if (stage_ != Stage::Live) clamp();
    }

    void tick(uint32_t now) {
        if (armed_ && now - armed_ms_ >= kArmWindowMs) disarm();
    }
    void session(uint32_t id) {
        if (id != session_) { disarm(); session_ = id; }
    }
    void cancel() { disarm(); retarget_ = false; held_ = 0; stage_ = Stage::Pick; }
    void applied() {
        held_ = target_;
        stage_ = Stage::Live;
        retarget_ = false;
        disarm();
    }
    void observe_live(fc::Proto proto, int mv) {
        if (stage_ != Stage::Pick) {
            if ((stage_ == Stage::Live || retarget_) && held_ != mv) {
                held_ = mv;
                if (stage_ == Stage::Live) target_ = mv;
                disarm();
            }
            return;
        }
        for (int i = 1; i < kEntries; ++i) if (entry(i).proto == proto) { sel_ = i; break; }
        target_ = held_ = mv;
        stage_ = Stage::Live;
    }
    void invalidate_confirmation() { disarm(); }

    // True when the event was consumed. `req` says what the page must do (cleared first).
    bool on_event(Event e, Run run, uint32_t now, Req &req) {
        req = Req{};
        tick(now);
        if (e.press == Press::Hold) { disarm(); return false; }
        if (e.button == Button::Back) {
            disarm();
            if (run != Run::Idle || retarget_) { stop(req); return true; }
            if (e.press != Press::Short) return false;
            if (stage_ == Stage::Pick) return false;
            if (stage_ == Stage::Review && can_step()) stage_ = Stage::Edit;
            else stage_ = Stage::Pick;
            return true;
        }
        const bool volt = e.button == Button::Plus || e.button == Button::Minus;
        const int dir = e.button == Button::Plus ? 1 : -1;
        if (run == Run::Scan || run == Run::Negotiating) {
            disarm();
            return true;   // BACK reads Stop (UI_SYSTEM.md 7.13.1); OK is free
        }
        if (stage_ == Stage::Live) {
            if (e.button == Button::Ok) return true;   // BACK reads Stop; OK is free
            if (run == Run::Live && volt && e.press == Press::Short && can_step()) {
                retarget_ = true;
                stage_ = Stage::Edit;
                target_ = held_;
                step(dir, false);
            }
            return true;
        }
        if (volt) {
            disarm();
            if (stage_ == Stage::Pick && e.press == Press::Short) cycle(dir);
            else if (stage_ == Stage::Edit) step(dir, e.press == Press::Long);
            return true;
        }
        if (e.button != Button::Ok || e.press != Press::Short) { disarm(); return false; }
        if (stage_ == Stage::Pick) {
            stage_ = can_step() ? Stage::Edit : Stage::Review;
            return true;
        }
        if (stage_ == Stage::Edit) { disarm(); stage_ = Stage::Review; return true; }
        if (!available()) { disarm(); return true; }
        if (needs_confirm() && !armed_) {
            armed_ = true;
            armed_ms_ = now;
            armed_session_ = session_;
            armed_target_ = target_;
            armed_sel_ = sel_;
            return true;
        }
        const bool confirmed = armed_ && armed_session_ == session_ &&
                               armed_target_ == target_ && armed_sel_ == sel_;
        if (needs_confirm() && !confirmed) { disarm(); return true; }
        disarm();
        if (scan_selected()) {
            req.kind = Req::Scan;
        } else {
            req.kind = retarget_ ? Req::Retarget : Req::Start;
            req.proto = entry(sel_).proto;
            req.mv = target_;
        }
        req.confirmed = confirmed;
        return true;
    }

private:
    void disarm() { armed_ = false; }
    void stop(Req &req) { req.kind = Req::Stop; cancel(); }
    int top() const {   // highest allowed target of the selected protocol
        const Entry &e = entry(sel_);
        const int c = ceil_ < kSafeMv ? kSafeMv : ceil_;
        if (e.kind == Kind::Range) { const int h = e.hi < c ? e.hi : c; return h < e.lo ? e.lo : h; }
        return c;
    }
    void clamp() {
        const Entry &e = entry(sel_);
        if (e.kind == Kind::Levels) {
            int best = e.mv[0];
            for (int i = 0; i < e.n; i++) if (e.mv[static_cast<std::size_t>(i)] <= top() && e.mv[static_cast<std::size_t>(i)] <= target_) best = e.mv[static_cast<std::size_t>(i)];
            target_ = best;
        } else if (e.kind == Kind::Range) {
            if (target_ < e.lo) target_ = e.lo;
            else if (target_ > top()) target_ = e.lo + (top() - e.lo) / e.step * e.step;   // stay on the step grid
        } else if (e.kind == Kind::Fixed) {
            target_ = e.def;
        }
    }
    void step(int d, bool coarse) {
        const Entry &e = entry(sel_);
        if (e.kind == Kind::Range) {
            target_ += d * (coarse && e.step < 1000 ? 1000 : e.step);
        } else if (e.kind == Kind::Levels) {
            int best = target_;
            for (int i = 0; i < e.n; i++) {
                const int v = e.mv[static_cast<std::size_t>(i)];
                if (v > top()) continue;
                if (d > 0 && v > target_ && (best == target_ || v < best)) best = v;
                if (d < 0 && v < target_ && (best == target_ || v > best)) best = v;
            }
            target_ = best;
            return;
        } else {
            return;
        }
        clamp();
    }
    void cycle(int d) {
        sel_ += d;
        if (sel_ < 0) sel_ = 0;
        if (sel_ >= kEntries) sel_ = kEntries - 1;
        target_ = entry(sel_).def;
        clamp();
    }

    int sel_ = 1;
    int target_ = 9000;
    int ceil_ = kNoCeilingMv;
    // The one instance is UiContext::Remembered::trigger in the .bss global Ui: the zero defaults are elided on ARM,
    // the three non-zero ones above stay. Stage::Pick is 0.
    int held_ K2_BSS_ZERO, armed_target_ K2_BSS_ZERO, armed_sel_ K2_BSS_ZERO;
    Stage stage_ K2_BSS_ZERO;
    bool armed_ K2_BSS_ZERO, retarget_ K2_BSS_ZERO;
    uint32_t armed_ms_ K2_BSS_ZERO, session_ K2_BSS_ZERO, armed_session_ K2_BSS_ZERO;
};

// Panel labels. Minus holds 6 characters, Plus 8, OK 6 (the slot lengths follow the physical buttons).
inline sl::Id plus_label(const Model &m) {
    if (m.stage() == Stage::Pick) return m.sel() == kEntries - 1 ? sl::DnDim : sl::Dn;
    if (m.stage() == Stage::Edit) return sl::IncBig;
    if (m.stage() == Stage::Live && m.can_step()) return sl::Inc;
    return sl::None;
}
inline sl::Id minus_label(const Model &m) {
    if (m.stage() == Stage::Pick) return m.sel() == 0 ? sl::UpDim : sl::Up;
    if (m.stage() == Stage::Edit) return sl::DecBig;
    if (m.stage() == Stage::Live && m.can_step()) return sl::Dec;
    return sl::None;
}
// OK advances the staged editor; only Review sends. While a scan, handshake or level runs, BACK reads Stop and OK is blank.
inline sl::Id ok_label(const Model &m, Run run) {
    if (run == Run::Scan || run == Run::Negotiating || m.stage() == Stage::Live) return sl::None;   // BACK reads Stop
    if (m.armed()) return sl::Confirm;
    if (m.stage() == Stage::Review) return m.available() ? sl::Send : sl::SendDim;
    return m.available() ? sl::Next : sl::NextDim;
}

inline const char *fail_short(fc::Fail f) {
    switch (f) {
    case fc::Fail::None: return "";
    case fc::Fail::NeedConfirm: return K2_P("confirm");
    case fc::Fail::OverLimit: return K2_P("limit");
    case fc::Fail::NoMonitor: return K2_P("no mon");
    case fc::Fail::Busy: return "busy";
    case fc::Fail::Unsupported: return K2_P("unsupp");
    case fc::Fail::NoHandshake: return K2_P("no hs");
    case fc::Fail::NoResponse: return K2_P("no resp");
    case fc::Fail::NoBand: return K2_P("no volt");
    case fc::Fail::Overvoltage: return K2_P("overV");
    case fc::Fail::SourceLost: return "lost";
    case fc::Fail::Aborted: return K2_P("abort");
    case fc::Fail::Inline: return "load";
    case fc::Fail::NoAnswer: return K2_P("no answer");
    case fc::Fail::NoVoltage: return K2_P("handshake ok");
    case fc::Fail::Detected: return K2_P("detected");
    case fc::Fail::NoChange: return K2_P("no move");
    case fc::Fail::SetIgnored: return K2_P("not taken");
    }
    return "?";
}

inline void put_volts(StrBuf<24> &s, int mv) { s.put_fixed(mv, 1).put("V"); }

// "IDLE", "QC2 WAIT 9.0V", "QC2 ACTIVE 9.0V", "QC2 FAIL no hs"; "Confirm: 12.0V" /
// "Confirm: SCAN" while armed (target 0 = scan).
inline void state_text(fc::State st, fc::Proto p, fc::Fail f, int target_mv, bool armed, StrBuf<24> &s,
                       bool override_load = false) {
    if (armed && override_load) { s.put(K2_P("OVERRIDE LOAD?")); return; }
    if (armed) {
        s.put(K2_P("Confirm: "));
        if (target_mv <= 0) s.put("SCAN"); else put_volts(s, target_mv);
        return;
    }
    if (st == fc::State::Idle) { s.put("IDLE"); return; }
    s.put(fc::name(p));
    switch (st) {
    case fc::State::Negotiating: s.put(K2_P(" WAIT ")); put_volts(s, target_mv); break;
    case fc::State::Active:      s.put(K2_P(" ACTIVE ")); put_volts(s, target_mv); break;
    default:                     s.put((f == fc::Fail::Detected || f == fc::Fail::NoVoltage || f == fc::Fail::NoAnswer) ? " " : K2_P(" FAIL ")).put(fail_short(f)); break;
    }
}

inline void meter_text(int vbus_mv, int current_ma, StrBuf<24> &s) {
    s.put_fixed(vbus_mv, 2).put("V ").put_abs_fixed(current_ma, 2).put("A");
}

inline void scan_row_text(const fc::ScanResult &r, StrBuf<24> &s) {
    s.put(fc::name(r.proto)).put_char(' ');
    switch (r.outcome) {
    case fc::Outcome::Accepted: s.put("OK "); put_volts(s, static_cast<int32_t>(round::snap_u32(static_cast<uint32_t>(r.mv), 100u))); break;
    case fc::Outcome::Rejected: s.put("no"); break;
    case fc::Outcome::Skipped:  s.put(K2_P("skipped")); break;
    default:                    s.put("-"); break;
    }
}

inline const char *fail_long(fc::Fail f) {
    switch (f) {
    case fc::Fail::Inline: return K2_P("Refused: load or PD active");
    case fc::Fail::NeedConfirm: return K2_P("Press again to confirm");
    case fc::Fail::OverLimit: return K2_P("Above the 20 V limit");
    case fc::Fail::Unsupported: return K2_P("Not supported here");
    case fc::Fail::NoHandshake: return K2_P("Charger did not answer");
    case fc::Fail::NoResponse: return K2_P("No response to request");
    case fc::Fail::NoBand: return K2_P("Voltage not offered");
    case fc::Fail::Overvoltage: return K2_P("Aborted. VBUS too high");
    case fc::Fail::SourceLost: return K2_P("Charger lost");
    case fc::Fail::Aborted: return K2_P("Aborted");
    case fc::Fail::NoAnswer: return K2_P("No answer to either wake");
    case fc::Fail::NoVoltage: return K2_P("Handshake ok (no voltage)");
    case fc::Fail::Detected: return K2_P("Adapter detected (no load)");
    case fc::Fail::NoChange: return K2_P("Acked, voltage did not move");
    case fc::Fail::SetIgnored: return K2_P("Charger ignored the set");
    default: return K2_P("Refused");
    }
}

// ---- design v2 widgets: the gauges, the 10 s trace and the scan summary (pure) ----------------------
inline constexpr int kScaleMv = 20000;   // cover QC2 and Class-B QC3 targets without saturation

// Fill width of a gauge `w` px wide for a voltage on the 0..20 V scale.
inline int volt_fill_px(int mv, int w) {
    if (mv <= 0) return 0;
    if (mv >= kScaleMv) return w;
    return static_cast<int>(math::mul_div_i32(mv, w, kScaleMv));
}

// Trace sample height 0..h-1 for a voltage on the same scale.
inline int trace_level(int mv, int h) { return volt_fill_px(mv, h - 1); }

// Protocols that took the handshake, and the highest voltage reached (rounded to 100 mV like the rows).
inline int scan_accepted(const fc::ScanResult *r, std::size_t n) {
    int k = 0;
    for (std::size_t i = 0; i < n; i++) k += r[i].outcome == fc::Outcome::Accepted;
    return k;
}
inline int scan_max_mv(const fc::ScanResult *r, std::size_t n) {
    int m = 0;
    for (std::size_t i = 0; i < n; i++) {
        if (r[i].outcome != fc::Outcome::Accepted) continue;
        const int mv = static_cast<int>(round::snap_u32(static_cast<uint32_t>(r[i].mv), 100u));
        if (mv > m) m = mv;
    }
    return m;
}

// Refused start: the requirement checklist and the footer reason (UI design v2, fc_refused). A row
// text is the requirement; met rows get a check, open rows a cross.
struct RefusalView {
    const char *row[2];
    bool met[2];
    int n;
    const char *hint;     // S12 line under the rows
    const char *footer;
};
inline RefusalView refusal_view(fc::Fail f, bool vbus_ok) {
    switch (f) {
    case fc::Fail::Inline:    return {{K2_P("Other port empty"), K2_P("D+/D- free")}, {false, true}, 2, K2_P("Disconnect the load"), K2_P("Refused: load or PD active")};
    case fc::Fail::NoMonitor: return {{K2_P("Power monitor"), K2_P("D+/D- free")}, {false, true}, 2, K2_P("needed to watch VBUS"), K2_P("No power monitor found")};
    case fc::Fail::Busy:      return {{K2_P("VBUS present"), K2_P("D+/D- free")}, {vbus_ok, false}, 2, K2_P("another trigger runs"), K2_P("D+/D- busy. Stop it first")};
    default:
        if (!vbus_ok) return {{K2_P("VBUS present"), K2_P("D+/D- free")}, {false, true}, 2, K2_P("top or bottom port"), K2_P("No VBUS on either port")};
        return {{K2_P("VBUS present"), K2_P("D+/D- free")}, {true, true}, 2, K2_P("see the footer"), fail_long(f)};
    }
}

}  // namespace k2::trig
