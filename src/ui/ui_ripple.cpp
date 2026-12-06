// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Ripple Meter face (include/k2/ui/ui_ripple.hpp). Cold code (-Oz).
#include "k2/ui/ui_ripple.hpp"

#include <algorithm>
#include "k2/core/scratch.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/value_edit.hpp"
#include "k2/ui/ui_viewport.hpp"

namespace k2 {

namespace {

constexpr int16_t kFrameX = 1;
constexpr int16_t kFrameY = 45;
constexpr int16_t kPlotX = 2;
constexpr int16_t kPlotY = 46;

constexpr int16_t kRow1Y = 4;
constexpr uint8_t kSettingRows = 4;   // Capture, Time / div, Scale, Trigger
constexpr int16_t kRow2Y = 26;

int16_t plot_w_for(const Surface &S) {
    return std::clamp<int16_t>(static_cast<int16_t>(S.w - 4), 1, RipplePage::kMaxPlotW);
}

int16_t plot_h_for(const Surface &S) {
    return std::clamp<int16_t>(static_cast<int16_t>(S.h - 48), 2, RipplePage::kMaxPlotH);
}

bool budget_ok(PaintBudget *bg, int px, bool fill = false) {
    return !bg || bg->admit(px, true, fill);
}

uint32_t hash_chips(uint8_t tb, bool is_auto, uint8_t sc, bool hold) {
    return 1u + (uint32_t{tb} << 9) + (is_auto ? (1u << 8) : 0u) + (uint32_t{sc} << 4) + (hold ? 1u : 0u);
}

}  // namespace

void RipplePage::build_row(void *ctx, int index, bool focused, kit::RowSpec &out) {
    using namespace std::string_view_literals;
    const auto &self = *static_cast<const RipplePage *>(ctx);
    const auto &cfg = self.ctx_.keep.ripple;
    const uint8_t sc = cfg.scale < ripple::kScaleCount ? cfg.scale : 0;
    const bool free_trig = cfg.trigger == static_cast<uint8_t>(ripple::Trigger::Free);

    out.marker = kit::Marker::None;
    out.tail_edit = focused && self.editing_;
    switch (index) {
    case 0:
        out.text = K2_PSV("Capture");
        out.tail = cfg.hold ? "Hold"sv : "Live"sv;
        out.tail_color = cfg.hold ? kCaution : kOk;
        break;
    case 1:
        out.text = K2_PSV("Time / div");
        strpack::assign_sv(out.tail, ripple::timebase_menu_label(cfg.timebase));
        out.tail_color = kDim;
        break;
    case 2:
        out.text = K2_PSV("Scale");
        strpack::assign_sv(out.tail, ripple::kScaleMenu[sc]);
        out.tail_color = kDim;
        break;
    case 3:
    default:
        out.text = K2_PSV("Trigger");
        out.tail = free_trig ? "Free"sv : "Auto"sv;
        out.tail_color = kDim;
        break;
    }
}

void RipplePage::init_fields(const Surface &S) {
    vpp_f_.init(S, kSmall, 4, kRow1Y, 13, Align::Left, kText, kBg);
    freq_f_.init(S, kSmall, static_cast<int16_t>(S.w - 4 - 11 * kSmall.adv), kRow1Y, 11, Align::Right, kAccent, kBg);
    vrms_f_.init(S, kLabelFont, 4, kRow2Y, 10, Align::Left, kDim, kBg);
    vpp_ink_ = kText;
    freq_ink_ = kAccent;
}

void RipplePage::draw_static() {
    title_bar();
    if (settings_open_) {
        const Surface &S = ctx_.content;
        if (!ctx_.blank) gfx_fill(S, 0, kit::kBelowBar, S.w, static_cast<int16_t>(S.h - kit::kBelowBar), kBg);
        settings_rows();
    } else {
        ContentViewport::Pause unscaled;
        const Surface &S = ctx_.screen;
        if (!ctx_.blank) gfx_fill(S, 0, 0, S.w, S.h, kBg);
        reset_scope(S);
    }
    foot_elem_.invalidate();
}

void RipplePage::invalidate() {
    vpp_f_.invalidate();
    freq_f_.invalidate();
    vrms_f_.invalidate();
    frame_ok_ = false;
    chip_sig_ = 0;
    foot_elem_.invalidate();
    forget_plot();
    if (settings_open_) ctx_.rows.invalidate();
}

// Every plot column repaints from the left on the next pass.
void RipplePage::forget_plot() {
    for (ripple::ColSpan &c : shown_) c = {kNoCol, kNoCol};
    plot_col_ = 0;
    last_trace_ink_ = 0;
    plot_dirty_ = true;
}

// The scope view laid out for screen `S` with every paint cache dropped (the caller grounds the screen).
void RipplePage::reset_scope(const Surface &S) {
    screen_w_ = S.w;
    screen_h_ = S.h;
    init_fields(S);
    frame_ok_ = false;
    chip_sig_ = 0;
    forget_plot();
}

void RipplePage::settings_rows() {
    ctx_.rows.init(ctx_.content, kit::kBodyY, &RipplePage::build_row, this);
    ctx_.rows.set_count(kSettingRows);
    ctx_.rows.select(settings_sel_);
    ctx_.rows.invalidate();
}

RipplePage::~RipplePage() {
    if (saved_spi_div_ != 0) {
        lcd::set_spi_div(saved_spi_div_);
        saved_spi_div_ = 0;
    }
}

void RipplePage::leave() {
    if (settings_open_) ctx_.rows.detach();
    if (saved_spi_div_ != 0) {
        lcd::set_spi_div(saved_spi_div_);
        saved_spi_div_ = 0;
    }
}

void RipplePage::enter_settings() {
    settings_open_ = true;
    editing_ = false;
    {
        ContentViewport::Pause unscaled;
        const Surface &S = ctx_.screen;
        gfx_fill(S, 0, 0, S.w, S.h, kBg);
    }
    settings_rows();
    foot_elem_.invalidate();
}

void RipplePage::exit_settings() {
    ctx_.rows.detach();
    settings_open_ = false;
    editing_ = false;
    ContentViewport::Pause unscaled;
    const Surface &S = ctx_.screen;
    gfx_fill(S, 0, 0, S.w, S.h, kBg);
    reset_scope(S);
    vpp_f_.invalidate();
    freq_f_.invalidate();
    vrms_f_.invalidate();
    foot_elem_.invalidate();
}

// The open value row (Time / div or Scale) steps one value, stopping at the ends; it applies at once.
void RipplePage::edit_step(int dir) {
    auto &cfg = ctx_.keep.ripple;
    if (settings_sel_ == 1) cfg.timebase = static_cast<uint8_t>(kit::edit_step(cfg.timebase, ripple::kTimebaseSettingCount, dir));
    else cfg.scale = static_cast<uint8_t>(kit::edit_step(cfg.scale, ripple::kScaleCount, dir));
    if (!cfg.hold) cap_due_ = true;
    ctx_.rows.invalidate();
}

bool RipplePage::can_edit_step(int dir) const {
    const auto &cfg = ctx_.keep.ripple;
    return settings_sel_ == 1 ? kit::edit_can_step(cfg.timebase, ripple::kTimebaseSettingCount, dir)
                              : kit::edit_can_step(cfg.scale, ripple::kScaleCount, dir);
}

void RipplePage::take_sample(uint32_t now_ms) {
    last_cap_ms_ = now_ms;
    cap_due_ = false;
    if (scratch::held()) return;
    auto &cfg = ctx_.keep.ripple;
    const bool is_auto_tb = cfg.timebase == 0;
    const uint8_t tb = is_auto_tb ? (active_tb_ < ripple::kTimebaseCount ? active_tb_ : ripple::kDefaultTimebase)
                                  : (cfg.timebase - 1 < ripple::kTimebaseCount ? static_cast<uint8_t>(cfg.timebase - 1)
                                                                               : ripple::kDefaultTimebase);
    const uint8_t sc = cfg.scale < ripple::kScaleCount ? cfg.scale : 0;
    const auto trig = static_cast<ripple::Trigger>(cfg.trigger & 1u);

    using Buf = std::array<uint16_t, adc::kRippleSamples>;
    scratch::acquire("ripple_ui");   // k2-plain: scratch owner tag
    Buf &buf = scratch::as<Buf>();
    const uint32_t period_ns = adc::capture_ripple(buf, ripple::kTimebases[tb].sample_code);
    if (period_ns == 0) {
        scratch::release();
        return;
    }
    const uint16_t vref = ctx_.analog ? ctx_.analog->vref_raw : 0;
    stats_ = ripple::analyze(buf, period_ns, vref, tb, trig);
    uint8_t used_tb = tb;
    if (is_auto_tb) {
        const uint8_t next_tb = ripple::resolve_auto_timebase(tb, stats_);
        if (next_tb != tb) {
            active_tb_ = next_tb;
            if (ripple::kTimebases[next_tb].sample_code == ripple::kTimebases[tb].sample_code) {
                used_tb = next_tb;
                stats_ = ripple::analyze(buf, period_ns, vref, used_tb, trig);
            } else {
                cap_due_ = true;
            }
        } else {
            active_tb_ = tb;
        }
    } else {
        active_tb_ = tb;
    }
    const int32_t peak_mv = std::max(stats_.max_ac_mv, -stats_.min_ac_mv);
    mv_per_div_ = ripple::resolve_mv_per_div(sc, peak_mv);
    const int16_t pw = plot_w_for(ctx_.screen);
    const int16_t ph = plot_h_for(ctx_.screen);
    ripple::project(buf, period_ns, vref, stats_, used_tb, mv_per_div_, static_cast<uint8_t>(ph),
                    std::span<ripple::ColSpan>(cols_.data(), static_cast<size_t>(pw)));
    scratch::release();
    have_sample_ = true;
    plot_col_ = 0;
    plot_dirty_ = true;
}

void RipplePage::draw_chips() {
    const auto &cfg = ctx_.keep.ripple;
    const bool is_auto_tb = cfg.timebase == 0;
    const uint8_t tb = is_auto_tb ? (active_tb_ < ripple::kTimebaseCount ? active_tb_ : ripple::kDefaultTimebase)
                                  : (cfg.timebase - 1 < ripple::kTimebaseCount ? static_cast<uint8_t>(cfg.timebase - 1)
                                                                               : ripple::kDefaultTimebase);
    const uint8_t sc = cfg.scale < ripple::kScaleCount ? cfg.scale : 0;
    const uint32_t sig = hash_chips(tb, is_auto_tb, sc, cfg.hold);
    if (sig == chip_sig_) return;

    const Surface &S = ctx_.screen;
    if (!budget_ok(ctx_.budget, 128 * 16, true)) return;
    constexpr int16_t kClearX = 66;
    gfx_fill(S, kClearX, static_cast<int16_t>(kRow2Y - 1), static_cast<int16_t>(S.w - kClearX), 16, kBg);

    int16_t x = static_cast<int16_t>(S.w - 4);
    auto place_right = [&](const char *txt, uint16_t fill, uint16_t ink, bool framed) {
        const int16_t w = static_cast<int16_t>(std::string_view(txt).size() * kLabelFont.adv + 8);
        x = static_cast<int16_t>(x - w);
        if (framed) kit::draw_chip_frame(S, x, static_cast<int16_t>(kRow2Y - 1), txt, fill, ink, kBg);
        else kit::draw_chip(S, x, static_cast<int16_t>(kRow2Y - 1), txt, fill, ink);
        x = static_cast<int16_t>(x - 3);
    };
    if (cfg.hold) place_right("HOLD", kCaution, kBg, false);
    place_right(ripple::kScaleLabel[sc], kRule, kDim, true);
    StrBuf<12> tb_chip;
    if (is_auto_tb) tb_chip.put("A ");
    tb_chip.put(ripple::kTimebases[tb].label);
    place_right(tb_chip.c_str(), kRule, kAccent, true);
    chip_sig_ = sig;
}

void RipplePage::draw_col(const Surface &S, int16_t x, int16_t plot_w, int16_t plot_h, int16_t y0, int16_t y1,
                          ripple::ColSpan col, uint16_t trace_ink) {
    if (y0 < 0) y0 = 0;
    if (y1 >= plot_h) y1 = static_cast<int16_t>(plot_h - 1);
    const int16_t span_h = static_cast<int16_t>(y1 - y0 + 1);
    if (span_h <= 0 || span_h > kMaxPlotH) return;

    uint16_t buf[kMaxPlotH];
    for (int16_t i = 0; i < span_h; i++) buf[i] = kBg;

    const int16_t q1x = static_cast<int16_t>(plot_w / 4);
    const int16_t midx = static_cast<int16_t>(plot_w / 2);
    const int16_t q3x = static_cast<int16_t>((plot_w * 3) / 4);
    const int16_t q1y = static_cast<int16_t>(plot_h / 4);
    const int16_t midy = static_cast<int16_t>(plot_h / 2);
    const int16_t q3y = static_cast<int16_t>((plot_h * 3) / 4);

    if (x == q1x || x == midx || x == q3x) {
        const int16_t first_dot = static_cast<int16_t>((y0 + 3) & ~3);
        for (int16_t y = first_dot; y <= y1; y = static_cast<int16_t>(y + 4)) buf[y - y0] = kRule;
    } else {
        if ((x & 1) == 0 && midy >= y0 && midy <= y1) buf[midy - y0] = kRule;
        if ((x & 3) == 0) {
            if (q1y >= y0 && q1y <= y1) buf[q1y - y0] = kRule;
            if (q3y >= y0 && q3y <= y1) buf[q3y - y0] = kRule;
        }
    }
    if (col.lo <= col.hi && col.hi < plot_h) {
        const int16_t t0 = std::max<int16_t>(y0, col.lo);
        const int16_t t1 = std::min<int16_t>(y1, col.hi);
        for (int16_t y = t0; y <= t1; y++) buf[y - y0] = trace_ink;
    }

    const uint16_t px = static_cast<uint16_t>(S.x + kPlotX + x);
    const uint16_t py = static_cast<uint16_t>(S.y + kPlotY + y0);
    uint16_t cy = py;
    uint16_t ch = static_cast<uint16_t>(span_h);
    if (!lcd::clip_to_band(cy, ch)) return;
    const size_t off = static_cast<size_t>(cy - py);
    lcd::stream_begin(px, cy, px, static_cast<uint16_t>(cy + ch - 1));
    lcd::stream_pixels({buf + off, ch});
    lcd::stream_end();
}

bool RipplePage::paint_plot() {
    const Surface &S = ctx_.screen;
    const int16_t frame_w = static_cast<int16_t>(S.w - 2);
    const int16_t frame_h = static_cast<int16_t>(S.h - 46);
    const int16_t plot_w = plot_w_for(S);
    const int16_t plot_h = plot_h_for(S);

    if (!frame_ok_) {
        if (!budget_ok(ctx_.budget, frame_w * 2 + frame_h * 2, true)) return false;
        draw_frame(S, kFrameX, kFrameY, frame_w, frame_h, 1, kRule);
        frame_ok_ = true;
    }
    if (!plot_dirty_) return true;

    const bool hold = ctx_.keep.ripple.hold;
    const uint16_t trace_ink = !have_sample_ ? kRule : hold ? kStale : stats_.below_floor ? kDim : kOk;
    if (trace_ink != last_trace_ink_) {
        forget_plot();
        last_trace_ink_ = trace_ink;
    }
    for (int16_t x = static_cast<int16_t>(plot_col_); x < plot_w; x++) {
        const ripple::ColSpan want = have_sample_ ? cols_[x]
                                                  : ripple::ColSpan{static_cast<uint8_t>(plot_h / 2),
                                                                    static_cast<uint8_t>(plot_h / 2)};
        if (shown_[x].lo == want.lo && shown_[x].hi == want.hi) continue;
        int16_t y0 = 0;
        int16_t y1 = static_cast<int16_t>(plot_h - 1);
        if (shown_[x].lo != kNoCol) {
            int16_t lo = plot_h;
            int16_t hi = -1;
            auto expand = [&](ripple::ColSpan s) {
                if (s.lo <= s.hi && s.hi < plot_h) {
                    lo = std::min<int16_t>(lo, s.lo);
                    hi = std::max<int16_t>(hi, s.hi);
                }
            };
            expand(shown_[x]);
            expand(want);
            if (lo > hi) {
                shown_[x] = want;
                continue;
            }
            y0 = lo;
            y1 = hi;
        }
        const int16_t span_h = static_cast<int16_t>(y1 - y0 + 1);
        if (!budget_ok(ctx_.budget, span_h, true)) {
            plot_col_ = static_cast<uint16_t>(x);
            return false;
        }
        draw_col(S, x, plot_w, plot_h, y0, y1, want, trace_ink);
        shown_[x] = want;
    }
    plot_col_ = 0;
    plot_dirty_ = false;
    return true;
}

void RipplePage::paint_footer() {
    foot_elem_.invalidate();
}

void RipplePage::update(uint32_t now_ms) {
    // Boost SPI3 to max (60 MHz, /2) while Ripple is active; skipped automatically during screenshot streams.
    if (saved_spi_div_ == 0) {
        const unsigned cur = lcd::spi_div();
        if (cur > 2 && lcd::set_spi_div(2)) saved_spi_div_ = static_cast<uint8_t>(cur);
    }
    title_badge(ctx_.stale());
    if (settings_open_) {
        ctx_.rows.set_count(kSettingRows);
        ctx_.rows.select(settings_sel_);
        ctx_.rows.draw(now_ms, ctx_.budget);
        paint_footer();
        return;
    }

    ContentViewport::Pause unscaled;
    const Surface &S = ctx_.screen;
    const auto &cfg = ctx_.keep.ripple;
    if (S.w != screen_w_ || S.h != screen_h_) {
        screen_w_ = S.w;
        screen_h_ = S.h;
        init_fields(S);
        invalidate();
        if (!cfg.hold) cap_due_ = true;
    }

    if (!cfg.hold && (cap_due_ || !have_sample_ || now_ms - last_cap_ms_ >= kRefreshMs)) {
        take_sample(now_ms);
    }

    StrBuf<16> vpp_s, freq_s, vrms_s;
    if (have_sample_) {
        ripple::fmt_vpp(stats_, vpp_s);
        ripple::fmt_freq(stats_, freq_s);
        ripple::fmt_vrms(stats_, vrms_s);
    } else {
        vpp_s.put("n/a");   // one dim word for the readout, its companions stay blank (never "--")
    }
    const uint16_t vpp_ink = !have_sample_ || stats_.below_floor ? kDim : cfg.hold ? kStale : kText;
    const uint16_t freq_ink = !have_sample_ || stats_.below_floor || stats_.freq_hz == 0 ? kDim : cfg.hold ? kStale : kAccent;
    if (vpp_ink != vpp_ink_) { vpp_ink_ = vpp_ink; vpp_f_.set_colors(vpp_ink, kBg); vpp_f_.invalidate(); }
    vpp_f_.draw(vpp_s.c_str());
    if (freq_ink != freq_ink_) { freq_ink_ = freq_ink; freq_f_.set_colors(freq_ink, kBg); freq_f_.invalidate(); }
    freq_f_.draw(freq_s.c_str());
    vrms_f_.draw(vrms_s.c_str());
    draw_chips();
    if (!paint_plot()) return;
    paint_footer();
}

bool RipplePage::on_event(Event e) {
    auto &cfg = ctx_.keep.ripple;
    if (settings_open_) {
        const bool value_row = settings_sel_ == 1 || settings_sel_ == 2;   // Time / div, Scale; the others are two-value toggles
        const kit::EditKey k = kit::edit_key(editing_, value_row, e);
        switch (k.act) {
        case kit::EditAct::Open: editing_ = true; ctx_.rows.invalidate(); return true;
        case kit::EditAct::Step: edit_step(k.dir); return true;
        case kit::EditAct::Close: editing_ = false; ctx_.rows.invalidate(); return true;
        case kit::EditAct::Leave: editing_ = false; return false;   // long Back: the editor closes, the page goes on to the ring
        case kit::EditAct::Swallow: return true;
        case kit::EditAct::None: break;
        }
        if (e.press != Press::Short) return false;
        if (e.button == Button::Back) {
            exit_settings();
            return true;
        }
        if (e.button == Button::Minus) {
            if (settings_sel_ > 0) settings_sel_--;   // the rows stop at their ends
            return true;
        }
        if (e.button == Button::Plus) {
            if (settings_sel_ + 1 < kSettingRows) settings_sel_++;
            return true;
        }
        if (e.button == Button::Ok) {
            if (settings_sel_ == 0) cfg.hold = !cfg.hold;
            else cfg.trigger = static_cast<uint8_t>((cfg.trigger + 1) & 1u);
            if (!cfg.hold) cap_due_ = true;
            ctx_.rows.invalidate();
            return true;
        }
        return false;
    }

    if (e.button == Button::Ok && e.press == Press::Short) {
        enter_settings();
        return true;
    }
    if (e.button == Button::Ok && e.press == Press::Long) {
        cfg.hold = !cfg.hold;
        chip_sig_ = 0;
        foot_elem_.invalidate();
        forget_plot();
        if (!cfg.hold) cap_due_ = true;
        return true;
    }
    return false;
}

Strip RipplePage::labels() const {
    if (settings_open_) {
        if (editing_) return kit::edit_strip(nav_strip(), can_edit_step(-1), can_edit_step(1));
        Strip l = list_strip(nav_strip(), settings_sel_, kSettingRows);
        l[Button::Ok] = settings_sel_ == 1 || settings_sel_ == 2 ? sl::Set : sl::Toggle;
        return l;
    }
    return {{sl::Back, sl::ViewTrends, ctx_.keep.ripple.hold ? sl::SetRun : sl::SetHold, sl::None}};   // - the Trends view (Ui::view_switch)
}

}  // namespace k2
