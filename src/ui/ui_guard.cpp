// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Tools > Bench supply, Fuse, Charge limit: see k2/ui/ui_guard.hpp.
#include "k2/ui/ui_guard.hpp"

#include <algorithm>
#include <cstdlib>

#include "k2/core/strpack.hpp"
#include "k2/guard/guard_hw.hpp"
#include "k2/ui/text/tools.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/ui_widgets.hpp"
#include "k2/ui/value_edit.hpp"

namespace k2 {

namespace {
namespace gd = guard;

constexpr int16_t kTopY = 2, kLowY = 38, kLineY = 76, kListY = 92;   // the landscape map squeezes the pitch to 87 %
constexpr int16_t kHeroX = 124, kWordX = 144;             // the digits end at kHeroX, the unit after it; the state word in S24 behind
constexpr unsigned kHeroChars = 5, kWordChars = 5, kLineChars = 33;
// A five-letter word fills its cell: it stands clear of the unit on the left and of the body's right edge (208 px).
constexpr int kMidAdvPx = 12;                              // advance of kMid (font_24; test_ui_guard checks it)
static_assert(kWordX - (kHeroX + 3 + kMidAdvPx) >= 4 && kWordX + kWordChars * kMidAdvPx <= 204);
constexpr uint32_t kDigitsMs = 250;

enum class Fmt : uint8_t { Mv, Ma, Dw, Mwh, Mah, Ms, Sec, Count, Curve, Inline };
struct Item {
    const char *name;
    Fmt fmt;
    uint16_t min;
    int32_t max;
    uint16_t first, coarse, fine;                         // first: what + gives from Off (0 = the row has no Off)
    const char *note;
};
constexpr uint16_t kMsList[] = {1, 20, 50, 100, 200, 500, 1000, 2000, 5000, 10000};
constexpr uint16_t kBlankList[] = {0, 100, 200, 500, 1000, 2000, 5000};
constexpr uint16_t kTimeList[] = {0, 60, 300, 600, 1800, 3600, 7200, 10800, 14400, 21600, 28800, 43200};
constexpr uint16_t kTailList[] = {10, 30, 60, 120, 300, 600};
struct List { const uint16_t *v; int n; };

// Volts .. StartA, in Id order. The coarse and fine steps of a value with both are named in the open row's note.
constexpr Item kItems[] = {
    {K2_P("Volts"), Fmt::Mv, gd::kSetMinMv, 48000, 0, 1000, 20, nullptr},
    {K2_P("Amps"), Fmt::Ma, gd::kSetMinMa, gd::kSetMaxMa, 0, 500, 50, nullptr},
    {K2_P("Over volts"), Fmt::Mv, 3000, 55000, 9500, 1000, 100, K2_P("trips on the first sample")},
    {K2_P("Under volts"), Fmt::Mv, 2500, 50000, 4500, 1000, 100, K2_P("live once volts were above")},
    {K2_P("Over amps"), Fmt::Ma, 50, 12000, 3000, 500, 50, K2_P("at once from 150% of it")},
    {K2_P("Over watts"), Fmt::Dw, 5, 2400, 300, 100, 5, nullptr},
    {K2_P("Delay"), Fmt::Ms, 0, 0, 0, 0, 0, K2_P("amps, watts. 20ms sampling")},
    {K2_P("Curve"), Fmt::Curve, 0, 1, 0, 1, 1, K2_P("Inverse: Delay is at 2x amps")},
    {K2_P("Inrush wait"), Fmt::Ms, 0, 0, 0, 0, 0, K2_P("after attach or a new level")},
    {K2_P("Retries"), Fmt::Count, 0, 5, 0, 1, 1, K2_P("10s pause. None after volts")},
    {K2_P("Inline"), Fmt::Inline, 0, 1, 0, 1, 1, nullptr},
    {K2_P("Energy"), Fmt::Mwh, 100, 1000000, 10000, 10000, 500, nullptr},
    {K2_P("Charge"), Fmt::Mah, 10, 1000000, 1000, 1000, 100, nullptr},
    {K2_P("Time"), Fmt::Sec, 0, 0, 0, 0, 0, nullptr},
    {K2_P("Tail amps"), Fmt::Ma, 10, 5000, 100, 100, 10, K2_P("ends when amps stay below")},
    {K2_P("Tail time"), Fmt::Sec, 0, 0, 0, 0, 0, nullptr},
    {K2_P("Tail after"), Fmt::Ma, 50, 10000, 0, 500, 50, K2_P("amps seen before tail counts")},
};
// k2-plain-begin: consteval picks over the table
constexpr bool items_fit() {
    for (const Item &i : kItems)
        if (!fits_px_p(kSmallAdvPx, i.name, kit::kTailX - kit::kMarkX - 7 * static_cast<int>(kSmallAdvPx) - kit::kEditPadW - kit::kTailGap) ||
            (i.note && !fits_px_p(kLabelAdv, i.note, kit::kNoteMaxPx))) return false;
    return true;
}
// k2-plain-end
#ifndef __SANITIZE_ADDRESS__   // GCC takes no address of a packed text for a constant under -fsanitize
static_assert(items_fit(), "a guard row or its note is wider than its box");
#endif

constexpr const char *kEndText[] = {K2_P("Output off"), K2_P("Output off"), K2_P("Off. No PD charger"), K2_P("Off. No level fits"),
                                    K2_P("Off. Charger refused"), K2_P("Off. Charger changed its list"), K2_P("Off. Charger reset"),
                                    K2_P("Off. Contract lost"), K2_P("Off. A test took the port"), K2_P("Off. PC went silent"),
                                    K2_P("Off. Fuse tripped"), K2_P("Off. Power meter lost"), K2_P("Off. K2 rebooted"),
                                    K2_P("Off. Charge limit reached"), K2_P("Ended. Device took over")};
static_assert(std::size(kEndText) == static_cast<std::size_t>(gd::End::Inline) + 1);
constexpr auto kStopText = strpack::texts<"Not running", "Energy reached", "Charge reached", "Time is up", "Tail reached",
                                     "Ended by hand", "Ended. K2 rebooted", "Ended. Fuse tripped">;
static_assert(std::size(kStopText) == static_cast<std::size_t>(gd::Stop::Fuse) + 1);
// What a cut could not do, over every other line.
constexpr const char *kCutAt5V = K2_P("Charger stays at 5V. Unplug it"), *kCutAlarm = K2_P("K2 can't cut it. Unplug device"),
                     *kCutGaveUp = K2_P("3 resets failed. Unplug device"), *kCutFailed = K2_P("Volts stay up. Unplug charger"),
                     *kCutPause = K2_P("Link reset. Watching the amps");
constexpr const char *kLines[] = {kCutAt5V, kCutAlarm, kCutGaveUp, kCutFailed, kCutPause};
static_assert(all_fit_p(kLines, kLabelAdv, kLineChars * kLabelAdv) && all_fit_p(kEndText, kLabelAdv, kLineChars * kLabelAdv) &&
              all_fit_p(kStopText, kLabelAdv, 24 * kLabelAdv), "a guard status line is wider than its box");
constexpr auto kTripWord = strpack::texts<"", "OVER V", "UNDER", "OVER A", "OVER A", "OVER W">;

constexpr auto kActs = strpack::texts<"Turn on", "Turn off", "Set", "Arm fuse", "Disarm", "Reset fuse",
                                 "Start", "End">;
constexpr const char *kNoteInline[] = {K2_P("device keeps charging"), K2_P("device may charge again")};
constexpr const char *kNotes[] = {kNoteInline[0], kNoteInline[1], K2_P("NTC is not calibrated"), K2_P("turns on again by itself"),
                                  K2_P("cuts power for a moment"), K2_P("5V, then detach"), K2_P("output stays as it is")};
static_assert(all_fit_p(kNotes, kLabelAdv, kit::kNoteMaxPx), "a guard note is wider than its box");

// Five digits' room: 3 decimals under 10, 2 under 100, 1 under 1000, none above.
void put5(StrBufBase &s, int32_t milli) { s.put_fixed(milli, milli < 9999 ? 3 : milli < 99995 ? 2 : milli < 999950 ? 1 : 0); }

gd::Service &sv() { return gd::hw::service(); }
}  // namespace

GuardPage::GuardPage(UiContext &c, Kind k)
    : PageBase(c, Page::Count, k == Kind::Supply ? rail::kSupply : k == Kind::Fuse ? rail::kFuse : rail::kChgLimit, Icon::Bolt), kind_(k) {}

void GuardPage::enter() {
    edit_ = fine_ = false;
    armed_until_ = 0;
    sel_ = n_ = 0;
    seen_ = live_sig();
    load();
    build();
}

// The settings of this page's kind as the service holds them, folded into a word.
uint32_t GuardPage::live_sig() const {
    const gd::Service &s = sv();
    if (kind_ == Kind::Supply) return s.supply().set_mv() | static_cast<uint32_t>(s.supply().set_ma()) << 16;
    const bool fuse = kind_ == Kind::Fuse;
    const void *c = fuse ? static_cast<const void *>(&s.fuse().cfg()) : &s.limiter().cfg();
    return mix(2166136261u, std::string_view(static_cast<const char *>(c), fuse ? sizeof(gd::FuseCfg) : sizeof(gd::LimitCfg)));
}

void GuardPage::load() {
    const gd::Supply &p = sv().supply();
    mv_ = p.set_mv() ? p.set_mv() : 5000;
    ma_ = p.set_ma() ? p.set_ma() : 1000;
    f_ = sv().fuse().cfg();
    if (!gd::valid(f_)) { f_ = {}; f_.oc_ma = 3000; }
    l_ = sv().limiter().cfg();
    if (!gd::valid(l_)) { l_ = {}; l_.tail_ma = 100; }
}

// The shell and the web write the same service: the page takes their settings when they change, and keeps to them while they are
// armed or running. The value in an open editor stays the user's.
void GuardPage::sync() {
    const uint32_t sig = live_sig();
    if (sig != seen_) armed_until_ = 0;   // a pending confirm was for the old values
    else if (!locked()) return;
    seen_ = sig;
    const int32_t mine = edit_ ? value(cur()) : 0;
    load();
    if (edit_) put(cur(), mine);
}

bool GuardPage::locked() const {
    return kind_ == Kind::Fuse ? sv().fuse().state() != gd::Fuse::State::Off : kind_ == Kind::Limit && sv().limiter().on();
}

void GuardPage::build() {
    const uint8_t was = n_ ? ids_[sel_] : uint8_t(kIds);
    n_ = 0;
    const auto add = [this](Id a) { ids_[n_++] = a; };
    const auto range = [this](Id a, Id b) { for (int i = a; i <= b; i++) ids_[n_++] = static_cast<uint8_t>(i); };
    const gd::Service &s = sv();
    switch (kind_) {
    case Kind::Supply:
        if (s.latched()) add(Reset);
        else if (s.supply().on()) {
            add(Off);
            if (mv_ != s.supply().set_mv() || ma_ != s.supply().set_ma()) add(Apply);
        } else add(On);
        range(Volts, Amps);
        break;
    case Kind::Fuse:
        if (s.latched()) add(Reset);
        add(s.fuse().state() == gd::Fuse::State::Off ? Arm : Disarm);
        range(Ov, Inline);
        add(Temp);
        break;
    case Kind::Limit:
        add(s.limiter().on() || s.cut().resetting() ? EndRun : Start);   // End: no more resets
        range(Wh, StartA);
        add(Inline);
        break;
    }
    int at = -1;
    for (int i = 0; i < n_; i++)
        if (ids_[i] == was) at = i;
    if (at < 0) { at = std::min(sel_, was < Volts ? 0 : n_ - 1); armed_until_ = 0; edit_ = false; }
    sel_ = at;
}

// ---- values -----------------------------------------------------------------------------------------------------------------

int32_t GuardPage::value(Id id) const {
    switch (id) {
    case Volts: return mv_;
    case Amps: return ma_;
    case Ov: return f_.ov_mv;
    case Uv: return f_.uv_mv;
    case Oc: return f_.oc_ma;
    case Op: return f_.op_dw;
    case Delay: return f_.delay_ms;
    case Curve: return f_.flags & gd::kFuseInverse ? 1 : 0;
    case Blank: return f_.blank_ms;
    case Retries: return f_.retries;
    case Inline: return (kind_ == Kind::Fuse ? f_.flags : l_.flags) & gd::kFuseResetInline ? 1 : 0;
    case Wh: return static_cast<int32_t>(l_.mwh);
    case Mah: return static_cast<int32_t>(l_.mah);
    case Time: return static_cast<int32_t>(l_.secs);
    case Tail: return l_.tail_ma;
    case TailS: return l_.tail_s;
    case StartA: return l_.start_ma;
    default: return 0;
    }
}

void GuardPage::put(Id id, int32_t v) {
    const uint16_t w = static_cast<uint16_t>(v);
    const auto flag = [v](uint8_t &f, uint8_t bit) { f = static_cast<uint8_t>(v ? f | bit : f & ~bit); };
    switch (id) {
    case Volts: mv_ = w; break;
    case Amps: ma_ = w; break;
    case Ov: f_.ov_mv = w; break;
    case Uv: f_.uv_mv = w; break;
    case Oc: f_.oc_ma = w; break;
    case Op: f_.op_dw = w; break;
    case Delay: f_.delay_ms = w; break;
    case Curve: flag(f_.flags, gd::kFuseInverse); break;
    case Blank: f_.blank_ms = w; break;
    case Retries: f_.retries = static_cast<uint8_t>(v); break;
    case Inline: flag(kind_ == Kind::Fuse ? f_.flags : l_.flags, gd::kFuseResetInline); break;
    case Wh: l_.mwh = static_cast<uint32_t>(v); break;
    case Mah: l_.mah = static_cast<uint32_t>(v); break;
    case Time: l_.secs = static_cast<uint32_t>(v); break;
    case Tail: l_.tail_ma = w; break;
    case TailS: l_.tail_s = w; break;
    case StartA: l_.start_ma = w; break;
    default: break;
    }
}

static List list_of(int id, int delay, int blank, int time) {
    if (id == delay) return {kMsList, int(std::size(kMsList))};
    if (id == blank) return {kBlankList, int(std::size(kBlankList))};
    if (id == time) return {kTimeList, int(std::size(kTimeList))};
    return {kTailList, int(std::size(kTailList))};
}

void GuardPage::step(int dir) {
    const Id id = cur();
    const Item &it = kItems[id - Volts];
    int32_t v = value(id);
    if (!it.coarse) {                                    // a list: the neighbour of the value, on the list or between two
        const List l = list_of(id, Delay, Blank, Time);
        int i = 0;
        while (i < l.n && l.v[i] < v) i++;
        if (dir > 0) { if (i < l.n && l.v[i] == v) i++; }
        else i--;
        put(id, l.v[std::clamp(i, 0, l.n - 1)]);
        return;
    }
    const int32_t st = fine_ ? it.fine : it.coarse;
    int32_t hi = it.max;
    if (id == Volts) hi = std::min<int32_t>(hi, static_cast<int32_t>(sv().facts().cap_mv));
    if (it.first && v == 0) v = dir > 0 ? it.first : 0;
    else if (it.first && dir < 0 && v <= it.min) v = 0;
    else v = std::clamp<int32_t>(dir > 0 ? (v / st + 1) * st : (v - 1) / st * st, it.min, hi);   // on the step's grid
    put(id, v);
}

void GuardPage::value_text(Id id) {
    const int32_t v = value(id);
    const Item &it = kItems[id - Volts];
    if (!v && (it.first || id == Time || id == Blank)) { tail_.fmt<"Off">(); return; }
    switch (it.fmt) {
    case Fmt::Mv: tail_.fmt<"%2V">(v); break;
    case Fmt::Ma: tail_.fmt<"%2A">(v); break;
    case Fmt::Dw: tail_.fmt<"%1W">(v * 100); break;
    case Fmt::Mwh: tail_.put_fixed(v, v >= 100000 ? 0 : 1).fmt<"Wh">(); break;
    case Fmt::Mah: tail_.put_fixed(v, v >= 100000 ? 0 : 1).fmt<"Ah">(); break;
    case Fmt::Ms:
        if (v < 1000) tail_.fmt<"%ums">(static_cast<uint32_t>(v));
        else tail_.fmt<"%us">(static_cast<uint32_t>(v) / 1000u);
        break;
    case Fmt::Sec:
        if (v < 60 || v % 60) tail_.fmt<"%us">(static_cast<uint32_t>(v));
        else if (v < 3600 || v % 3600) tail_.fmt<"%umin">(static_cast<uint32_t>(v) / 60u);
        else tail_.fmt<"%uh">(static_cast<uint32_t>(v) / 3600u);
        break;
    case Fmt::Count: tail_.put_u32(static_cast<uint32_t>(v)); break;
    case Fmt::Curve: tail_.put(v ? K2_R("Inverse") : K2_R("Fixed")); break;
    case Fmt::Inline: tail_.put(v ? K2_R("Reset") : K2_R("Alarm")); break;
    }
}

// ---- rows -------------------------------------------------------------------------------------------------------------------

void GuardPage::row_fn(void *self, int index, bool focused, kit::RowSpec &out) {
    auto *p = static_cast<GuardPage *>(self);
    kit::reset(out);
    p->text_.clear();
    p->tail_.clear();
    p->note_.clear();
    if (index < 0 || index >= p->n_) return;
    const Id id = static_cast<Id>(p->ids_[index]);
    if (id == Temp) {
        out.text = K2_PSV("Over temp");
        out.text_color = out.tail_color = kInk3;
        out.tail = "n/a";
        if (focused) strpack::assign_sv(out.note, kNotes[2]);
        return;
    }
    if (id < Volts) {
        const bool ask = focused && p->armed_until_;
        p->text_.put(kActs[id]);
        if (id == On || id == Apply) { p->text_.fmt<" %2V %2A">(p->mv_, p->ma_); }
        if (ask) { p->text_.put_char('?'); out.text_color = kCaution; }
        out.text = p->text_.view();
        if (!focused) return;
        if (id == Off) p->note_.put(kNotes[5]);
        else if (id == EndRun || id == Disarm) p->note_.put(kNotes[6]);
        else if (ask && p->kind_ == Kind::Supply) { p->note_.fmt<"The load must stand %2V">(p->mv_); }
        else if (ask) p->note_.put(kNotes[p->value(Inline) ? 4 : 3]);
        out.note = p->note_.view();
        return;
    }
    const Item &it = kItems[id - Volts];
    strpack::assign_sv(out.text, it.name);
    p->value_text(id);
    out.tail = p->tail_.view();
    if (p->locked()) out.text_color = out.tail_color = kInk3;
    else out.tail_color = kInk2;
    if (!focused) return;
    out.tail_edit = p->edit_;
    if (p->edit_ && it.coarse != it.fine) {
        const int32_t st = p->fine_ ? it.fine : it.coarse;
        p->note_.fmt<"steps of ">();
        if (it.fmt == Fmt::Dw) p->note_.fmt<"%1W">(st * 100);
        else p->note_.fmt<"%2%s">(st,
            it.fmt == Fmt::Mv ? K2_R("V") : it.fmt == Fmt::Ma ? K2_R("A") : it.fmt == Fmt::Mwh ? K2_R("Wh") : K2_R("Ah"));
    } else if (id == Inline) p->note_.put(kNoteInline[p->value(Inline)]);
    else if (it.note) p->note_.put(it.note);
    out.note = p->note_.view();
}

// ---- paint -----------------------------------------------------------------------------------------------------------------

void GuardPage::draw_static() {
    title_bar();
    ctx_.rows.init(ctx_.content, kListY, &GuardPage::row_fn, this);
    kit::fill_list_gap(ctx_.content, kListY);
    invalidate();
}

void GuardPage::invalidate() {
    full_ = true;
    ctx_.rows.invalidate();
}

void GuardPage::compose() {
    const gd::Service &s = sv();
    const gd::Facts &x = s.facts();
    const gd::Supply &p = s.supply();
    const gd::Limiter &l = s.limiter();
    top_.clear(); low_.clear(); word_.clear(); line_.clear();
    ink_ = kDim;
    uint16_t &ink = ink_;
    if (kind_ == Kind::Limit) put5(top_, static_cast<int32_t>(l.uwh() / 1000u));
    else top_.put_fixed(x.mv, 2);
    if (x.ma < 9995) low_.put_fixed(x.ma, 3);
    else low_.put_fixed(x.ma, 2);

    const gd::Fuse &tripped = s.supply_latched() ? s.supply_fuse() : s.fuse();
    const char *cut = nullptr;
    const bool flows = x.ma >= gd::Cut::kFlowMa;                 // "Unplug" only while it is true
    switch (s.cut().state()) {
    case gd::CutState::At5V: cut = kCutAt5V; break;
    case gd::CutState::Alarm: cut = flows ? kCutAlarm : nullptr; break;
    case gd::CutState::GaveUp: cut = flows ? kCutGaveUp : nullptr; break;
    case gd::CutState::Failed: cut = kCutFailed; break;
    case gd::CutState::Pause: cut = kCutPause; break;
    default: break;
    }
    if (cut) { line_.put(cut); ink = kError; }
    switch (kind_) {
    case Kind::Supply:
        if (p.on()) word_.put(p.mode() == gd::Mode::Cc ? "CC" : p.mode() == gd::Mode::Cv ? "CV" : "WAIT");
        else word_.put(s.latched() ? "TRIP" : "OFF");
        if (cut) break;
        if (!p.on()) {
            line_.put(kEndText[static_cast<int>(p.why())]);
            if (p.why() > gd::End::User) ink = kCaution;
        } else if (p.state() != gd::SupplyState::On) {
            line_.fmt<"Asking the charger">();
        } else {
            line_.fmt<"%s%2V">(
                p.level().step == 0 ? K2_R("Fixed ") : p.level().type == pd::PdoType::Pps ? K2_R("PPS ") : K2_R("AVS "),
                p.req_mv());
            if (p.level().step == 0) line_.put(p.goal_mv() == p.set_mv() ? K2_R(". Fuse limits amps") : K2_R(". Nearest below"));
            else if (p.mode() == gd::Mode::Cc) line_.fmt<" held at ">(), line_.fmt<"%2A">(p.set_ma());
        }
        break;
    case Kind::Fuse:
        if (s.latched()) {
            word_.fmt<"TRIP">();
            if (cut) break;
            line_.fmt<"%s: %2V %2A%s">(kTripWord[static_cast<int>(tripped.why())], tripped.trip_mv(),
                tripped.trip_ma(),
                s.retry_waiting() ? K2_R(". Retrying") : s.cut().state() == gd::CutState::Off ? K2_R(". Off") : K2_R(""));
            ink = kError;
        } else if (s.fuse().armed()) {
            word_.fmt<"ARMED">();
            if (cut) break;
            line_.fmt<"Reacts in %ums at best">(std::max<uint32_t>(gd::kSampleMs, s.fuse().gap_ms()));
        } else {
            word_.fmt<"OFF">();
            if (cut) break;
            line_.put(s.rebooted_fuse() ? K2_R("Off. K2 rebooted") : K2_R("Not armed"));
            if (s.rebooted_fuse()) ink = kCaution;
        }
        break;
    case Kind::Limit:
        word_.put(l.on() ? "ON" : l.why() == gd::Stop::None ? "OFF" : "END");
        if (cut) break;
        if (l.on()) {
            line_.fmt<"%umAh ">(l.uah() / 1000u).put_hms(l.secs());
            if (l.tail_ms() >= 1000) line_.fmt<", low %us">(l.tail_ms() / 1000u);
        } else {
            line_.put(kStopText[static_cast<int>(l.why())]);
            if (l.why() != gd::Stop::None) line_.put_char(' ').put_hms(l.secs());
            if (l.why() >= gd::Stop::Reboot) ink = kCaution;
        }
        break;
    }
}

void GuardPage::update(uint32_t now_ms) {
    if (armed_until_ && static_cast<int32_t>(armed_until_ - now_ms) <= 0) armed_until_ = 0;
    sync();
    build();
    if (full_ || now_ms - drawn_at_ >= kDigitsMs) {
        drawn_at_ = now_ms;
        compose();
        const Surface &s = ctx_.content;
        const bool lim = kind_ == Kind::Limit;
        kit::draw_hero(s, hero_[0], {&kBig, kHeroX, kTopY, kHeroChars, lim ? kEnergy : kVolt, lim ? "Wh" : "V"}, top_.view(), full_);
        kit::draw_hero(s, hero_[1], {&kBig, kHeroX, kLowY, kHeroChars, kAmp, "A"}, low_.view(), full_);
        uint32_t sig = 2166136261u ^ ink_;
        for (const std::string_view t : {word_.view(), line_.view()}) {
            for (const char c : t) sig = (sig ^ static_cast<uint8_t>(c)) * 16777619u;
            sig = (sig ^ 0xFF) * 16777619u;
        }
        if (full_ || sig != sig_) {
            sig_ = sig;
            const bool bad = word_.view() == "TRIP";
            kit::text_cell(s, kMid, kWordX, kLowY + 6, kWordChars, kit::CellAlign::Right, false, word_.view(), bad ? kError : kText);
            kit::text_cell(s, kLabelFont, kit::kInfoTagX, kLineY, kLineChars, kit::CellAlign::Left, false, line_.view(), ink_);
        }
        full_ = false;
    }
    ctx_.rows.set_count(n_);
    ctx_.rows.select(sel_);
    ctx_.rows.draw(now_ms, ctx_.budget);
}

// ---- keys -------------------------------------------------------------------------------------------------------------------

void GuardPage::say(gd::Res r) {
    std::string_view t;
    switch (r) {
    case gd::Res::Ok: case gd::Res::NotOn: case gd::Res::NeedConfirm: return;
    case gd::Res::Busy: t = text::tools::kLimToastBusy; break;
    case gd::Res::BadArg: t = kind_ == Kind::Supply ? text::tools::kLimToastBadLimit : K2_PSV("Check the limits"); break;
    case gd::Res::Tripped: t = K2_PSV("Fuse tripped. Reset it"); break;
    case gd::Res::NoMeter: strpack::assign_sv(t, text::tools::kNoPm); break;
    case gd::Res::Inline: strpack::assign_sv(t, text::tools::kLiveSink); break;
    }
    ctx_.toast.show(FooterTone::Caution, t, ctx_.now);
}

void GuardPage::act(bool confirm) {
    gd::Service &s = sv();
    gd::Res r = gd::Res::Ok;
    switch (cur()) {
    case On: case Apply: r = s.supply_set(mv_, ma_, confirm); break;
    case Off: s.supply_off(); break;
    case Arm: r = s.fuse_arm(f_, confirm); break;
    case Disarm: s.fuse_off(); break;
    case Reset: s.fuse_reset(); break;
    case Start: r = s.limit_arm(l_, confirm); break;
    case EndRun: s.limit_off(); break;
    default: return;
    }
    if (r == gd::Res::NeedConfirm) {
        armed_until_ = ctx_.now + Ui::kConfirmWindowMs;
        if (armed_until_ == 0) armed_until_ = 1;
        return;
    }
    armed_until_ = 0;
    say(r);
}

bool GuardPage::on_event(Event e) {
    if (e.press != Press::Short) return false;
    sync();                                              // act on what the service holds now
    const bool item = cur() >= Volts && cur() != Temp;
    // Locked under an open editor (armed from the shell or the web): a key that would change the value says so.
    const auto locked_note = [this] {
        ctx_.toast.show(FooterTone::Caution, kind_ == Kind::Fuse ? K2_PSV("Armed. Disarm to edit") : K2_PSV("Running. End it to edit"), ctx_.now);
    };
    switch (e.button) {
    case Button::Back:
        if (armed_until_ || edit_) { armed_until_ = 0; edit_ = false; break; }
        if (kind_ != Kind::Supply || !sv().supply().on()) return false;
        sv().supply_off();
        break;
    case Button::Ok: {
        if (!item) {
            if (cur() != Temp) act(armed_until_ != 0);
            break;
        }
        if (locked()) { locked_note(); break; }
        const Item &it = kItems[cur() - Volts];
        if (it.fmt == Fmt::Curve || it.fmt == Fmt::Inline) put(cur(), !value(cur()));   // two values: a plain toggle
        else if (!edit_) { edit_ = true; fine_ = false; }
        else if (it.coarse != it.fine && !fine_) fine_ = true;
        else edit_ = false;
        break;
    }
    default:
        armed_until_ = 0;
        if (edit_ && locked()) locked_note();
        else if (edit_) step(e.button == Button::Plus ? 1 : -1);
        else sel_ = std::clamp(sel_ + (e.button == Button::Plus ? 1 : -1), 0, n_ - 1);
        break;
    }
    drawn_at_ = ctx_.now - kDigitsMs;                     // the word and the line follow the key at once
    update(ctx_.now);
    return true;
}

Strip GuardPage::labels() const {
    Strip s = list_strip(base_labels());
    const Id id = cur();
    if (kind_ == Kind::Supply && sv().supply().on()) s[Button::Back] = sl::Stop;
    if (edit_) {
        const Item &it = kItems[id - Volts];
        s = kit::edit_strip(s, true, true);
        s[Button::Back] = sl::Back;
        if (it.coarse != it.fine && !fine_) s[Button::Ok] = sl::Next;
        return s;
    }
    if (armed_until_) s[Button::Ok] = sl::Confirm;
    else if (id == Temp) s[Button::Ok] = sl::None;
    else if (id >= Volts) s[Button::Ok] = sl::dim_if(id == Curve || id == Inline ? sl::Toggle : sl::Change, locked());
    else
        switch (id) {
        case On: case Start: s[Button::Ok] = sl::Start; break;
        case Apply: s[Button::Ok] = sl::Set; break;
        case Arm: s[Button::Ok] = sl::Arm; break;
        case Disarm: s[Button::Ok] = sl::Disarm; break;
        case Reset: s[Button::Ok] = sl::Reset; break;
        default: s[Button::Ok] = sl::Off; break;
        }
    return s;
}

}  // namespace k2
