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
#include "k2/ui/trunc.hpp"

namespace k2 {

namespace {

constexpr int16_t kFrameX = 1;
constexpr int16_t kFrameY = 45;
constexpr int16_t kPlotX = 2;
constexpr int16_t kPlotY = 46;

constexpr int16_t kRow1Y = 4;
constexpr uint8_t kSettingRows = 5;   // Capture, Time / div, Scale, Trigger, Envelope
constexpr int16_t kMarkW = 4;         // the window's extremes: a dash this long at the left edge
constexpr int16_t kRow2Y = 26;
constexpr int16_t kStripH = 16;       // the plot's ground a strip at a time: 3840 px

int16_t plot_w_for(const Surface &S) {
    return std::clamp<int16_t>(static_cast<int16_t>(S.w - 4), 1, RipplePage::kMaxPlotW);
}

int16_t plot_h_for(const Surface &S) {
    return std::clamp<int16_t>(static_cast<int16_t>(S.h - 48), 2, RipplePage::kMaxPlotH);
}

bool budget_ok(PaintBudget *bg, int px, bool fill = false) {
    return !bg || bg->admit(px, true, fill);
}

// What the numbers and the picture can be trusted for, under the row it limits.
constexpr const char *kNotes[] = {K2_P("Sees ripple up to 500kHz"), K2_P("PA1 pin mV, not VBUS mV")};
static_assert(all_fit_p(kNotes, kLabelAdv, kit::kNoteMaxPx), "a note is wider than the row note");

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
        strpack::assign_sv(out.note, kNotes[0]);
        break;
    case 2:
        out.text = K2_PSV("Scale");
        strpack::assign_sv(out.tail, ripple::kScaleMenu[sc]);
        out.tail_color = kDim;
        if constexpr (!ripple::kCalibrated) strpack::assign_sv(out.note, kNotes[1]);
        break;
    case 3:
        out.text = K2_PSV("Trigger");
        out.tail = free_trig ? "Free"sv : "Auto"sv;
        out.tail_color = kDim;
        break;
    case 4:
    default:
        out.text = K2_PSV("Envelope");
        out.tail = cfg.envelope ? "On"sv : "Off"sv;
        out.tail_color = cfg.envelope ? kOk : kDim;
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
        if (!ctx_.blank) gfx_fill(S, 0, 0, S.w, kFrameY, kBg);   // the readout rows; paint_plot() lays the rest
        reset_scope(S, ctx_.blank);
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

// What the plot shows is unknown: every column repaints from the left, full height, on the next pass.
void RipplePage::forget_plot() {
    shown_.fill({ripple::kNoCol, ripple::kNoCol});
    ground_y_ = kGrounded;
    plot_col_ = 0;
    last_trace_ink_ = 0;
    plot_dirty_ = true;
}

// The plot starts from bare ground (`blank`: it is that already): the ground in strips, the grid, then each column's own span and
// nothing round it (full columns were ~40000 px for ~5000 lit).
constexpr ripple::ColSpan kBare{ripple::kNoCol, 0};
void RipplePage::bare_plot(bool blank) {
    forget_plot();
    shown_.fill(kBare);
    ground_y_ = blank ? kGridDue : 0;
}

void RipplePage::clear_env() {
    bool drawn = false;
    for (ripple::ColSpan &c : env_) {
        drawn = drawn || c.lo != ripple::kNoCol;
        c = {ripple::kNoCol, ripple::kNoCol};
    }
    if (drawn) forget_plot();   // its bands go; a trace alone is known column by column
}

// The plot takes the size of screen `S`. A held picture has no next capture to be drawn from, so it is stretched to fit.
void RipplePage::fit_screen(const Surface &S) {
    if (screen_w_ != 0 && screen_w_ != S.w) {
        const Surface was{0, 0, screen_w_, screen_h_};
        const uint16_t w0 = static_cast<uint16_t>(plot_w_for(was)), w1 = static_cast<uint16_t>(plot_w_for(S));
        const uint8_t h0 = static_cast<uint8_t>(plot_h_for(was)), h1 = static_cast<uint8_t>(plot_h_for(S));
        ripple::refit(cols_, w0, w1, h0, h1);
        ripple::refit(env_, env_cells(w0), env_cells(w1), h0, h1);
        ripple::refit({&marks_, 1}, 1, 1, h0, h1);
    }
    if (screen_w_ == 0) clear_env();
    redraw_ = true;
    screen_w_ = S.w;
    screen_h_ = S.h;
    init_fields(S);
}

// The scope view laid out for screen `S` with every paint cache dropped (the caller grounds the screen, the plot too if `blank`).
void RipplePage::reset_scope(const Surface &S, bool blank) {
    fit_screen(S);
    frame_ok_ = false;
    chip_sig_ = 0;
    bare_plot(blank);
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
    reset_scope(S, true);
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
    redraw_ = true;
    ctx_.rows.invalidate();
}

bool RipplePage::can_edit_step(int dir) const {
    const auto &cfg = ctx_.keep.ripple;
    return settings_sel_ == 1 ? kit::edit_can_step(cfg.timebase, ripple::kTimebaseSettingCount, dir)
                              : kit::edit_can_step(cfg.scale, ripple::kScaleCount, dir);
}

void RipplePage::set_marks(uint16_t vref) {
    const ripple::Scale sc(meter_.center_q4, mv_per_div_, vref, static_cast<uint8_t>(plot_h_for(ctx_.screen)));
    const ripple::ColSpan m{sc.row(meter_.hi * 16u), sc.row(meter_.lo * 16u)};
    if (m == marks_) return;
    marks_ = m;
    for (int x = 0; x < kMarkW; x++) shown_[x] = {ripple::kNoCol, ripple::kNoCol};
    plot_dirty_ = true;
}

void RipplePage::take_sample(uint32_t now_ms) {
    last_cap_ms_ = now_ms;
    cap_due_ = false;
    if (scratch::held()) return;
    const auto &cfg = ctx_.keep.ripple;
    const bool auto_tb = cfg.timebase == 0;
    const uint8_t was_tb = time_.tb;
    if (!auto_tb) time_.tb = static_cast<uint8_t>(std::min<int>(cfg.timebase, ripple::kTimebaseCount) - 1);
    const uint8_t tb = time_.tb, code = ripple::kTimebases[tb].sample_code;
    const auto trig = static_cast<ripple::Trigger>(cfg.trigger & 1u);
    const uint16_t vref = ctx_.analog ? ctx_.analog->vref_raw : 0;
    if (tb != was_tb) probe_due_ = redraw_ = true;

    struct Work {
        std::array<uint16_t, adc::kRippleSamples> buf;
        std::array<uint16_t, ripple::kWorkSize> cross;
    };
    const scratch::Lease lease(K2_R("ripple_ui"));
    Work &w = scratch::as<Work>();
    if (code != 0 && probe_due_) {
        const ripple::Shot fast = ripple::analyze(w.buf, adc::capture_ripple(w.buf, 0), tb, ripple::Trigger::Free, w.cross);
        probe_hz_ = fast.pp() * 2 >= meter_.hi - meter_.lo ? fast.freq_hz : 0;
        probe_due_ = false;
    }
    // A 1 or 2 ms/div capture blocks for 8.6 ms: a PD service round either side keeps the gap to the capture itself.
    lcd::pump();
    const uint32_t sample_ns = adc::capture_ripple(w.buf, code);
    lcd::pump();
    const ripple::Shot shot = ripple::analyze(w.buf, sample_ns, tb, trig, w.cross);
    if (!shot.valid) return;
    const uint32_t hz = ripple::trusted_freq(code, shot.freq_hz, probe_hz_);
    const bool closed = meter_.add(shot, hz, vref, now_ms);
    if (closed) probe_due_ = true;
    if (auto_tb && time_.step(closed ? meter_.out.freq_hz : hz, closed ? meter_.out.below_floor : shot.below_floor(), closed)) {
        probe_due_ = redraw_ = cap_due_ = true;   // this capture was taken for the old window
        return;
    }

    const uint16_t was_mv = mv_per_div_;
    if (cfg.scale != 0 && cfg.scale < ripple::kScaleCount) {
        mv_per_div_ = ripple::kScaleMv[cfg.scale];
    } else {
        const int32_t up = (closed ? meter_.hi : shot.hi) * 16 - meter_.center_q4, down = meter_.center_q4 - (closed ? meter_.lo : shot.lo) * 16;
        mv_per_div_ = ripple::auto_mv_per_div(was_mv, ripple::counts_to_mv(std::max(up, down), vref), closed);
    }
    if (mv_per_div_ != was_mv) redraw_ = true;
    if (redraw_) clear_env();
    if (closed || redraw_) set_marks(vref);
    const bool worse = shot.trig < drawn_trig_ || (shot.trig == 0 && trig == ripple::Trigger::Auto);
    if (!redraw_ && worse && now_ms - last_draw_ms_ < (meter_.out.freq_hz ? ripple::kWaitTriggerMs : ripple::kFreeRunMs)) return;
    drawn_trig_ = shot.trig;

    const std::span<ripple::ColSpan> cols(cols_.data(), static_cast<size_t>(plot_w_for(ctx_.screen)));
    ripple::project(w.buf, shot, ripple::Scale(meter_.center_q4, mv_per_div_, vref, static_cast<uint8_t>(plot_h_for(ctx_.screen))), cols);
    if (cfg.envelope)
        for (size_t x = 0; x < cols.size(); x++)
            if (ripple::widen(env_[x / kEnvStep], cols[x])) {
                const auto first = shown_.begin() + static_cast<std::ptrdiff_t>(x - x % kEnvStep);
                std::fill(first, std::min(first + kEnvStep, shown_.end()), ripple::ColSpan{ripple::kNoCol, ripple::kNoCol});
            }
    last_draw_ms_ = now_ms;
    redraw_ = false;
    have_sample_ = true;
    plot_col_ = 0;
    plot_dirty_ = true;
}

// HOLD, time/div and mV/div as drawn; "A" = picked by the K2.
void RipplePage::draw_chips() {
    const auto &cfg = ctx_.keep.ripple;
    const uint32_t sig = 1u + (cfg.hold ? 2u : 0u) + (cfg.timebase ? 4u : 0u) + (cfg.scale ? 8u : 0u) + (uint32_t{time_.tb} << 4) +
                         (uint32_t{mv_per_div_} << 8);
    if (sig == chip_sig_) return;

    const Surface &S = ctx_.screen;
    if (!budget_ok(ctx_.budget, 128 * 16, true)) return;
    constexpr int16_t kClearX = 66;
    gfx_fill(S, kClearX, static_cast<int16_t>(kRow2Y - 1), static_cast<int16_t>(S.w - kClearX), 16, kBg);

    int16_t x = static_cast<int16_t>(S.w - 4);
    const auto place_right = [&](std::string_view txt, uint16_t frame, uint16_t ink) {
        x = static_cast<int16_t>(x - (static_cast<int16_t>(txt.size()) * kLabelFont.adv + 8));
        if (frame == kCaution) kit::draw_chip(S, x, static_cast<int16_t>(kRow2Y - 1), txt, frame, ink);
        else kit::draw_chip_frame(S, x, static_cast<int16_t>(kRow2Y - 1), txt, frame, ink, kBg);
        x = static_cast<int16_t>(x - 2);
    };
    if (cfg.hold) place_right("HOLD", kCaution, kBg);
    StrBuf<12> chip;
    if (cfg.scale == 0) chip.fmt<"A ">();
    if (mv_per_div_ >= 1000) chip.fmt<"1V">();
    else if (mv_per_div_ != 0) chip.fmt<"%umV">(mv_per_div_);
    if (mv_per_div_ != 0) place_right(chip.view(), kRule, kDim);
    chip.clear();
    if (cfg.timebase == 0) chip.fmt<"A ">();
    chip.put(ripple::kTimebases[time_.tb].label);
    place_right(chip.view(), kRule, kAccent);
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
    const auto put = [&](int16_t from, int16_t to, uint16_t ink) {
        for (int16_t y = std::max(y0, from); y <= std::min(y1, to); y++) buf[y - y0] = ink;
    };
    if (const ripple::ColSpan env = env_[static_cast<size_t>(x / kEnvStep)]; ctx_.keep.ripple.envelope && env.lo != ripple::kNoCol) put(env.lo, env.hi, kOkT);
    if (x < kMarkW && have_sample_) {
        put(marks_.lo, marks_.lo, kDim);
        put(marks_.hi, marks_.hi, kDim);
    }
    if (col.lo <= col.hi && col.hi < plot_h) {
        put(col.lo, col.hi, trace_ink);
        // Off the scale: the edge the trace ran into says so.
        if (col.lo == 0 && y0 == 0) buf[0] = kCaution;
        if (col.hi == plot_h - 1 && y1 == col.hi) buf[span_h - 1] = kCaution;
    }

    gfx_stream_box(S, static_cast<int16_t>(kPlotX + x), static_cast<int16_t>(kPlotY + y0), 1, span_h, buf);
}

// The grid on bare ground, as draw_col() has it: three dotted rows, then the three dotted columns whole.
void RipplePage::paint_grid(const Surface &S, int16_t plot_w, int16_t plot_h) {
    for (int16_t q = 1; q <= 3; q++) {
        const int16_t y = static_cast<int16_t>(plot_h * q / 4), step = q == 2 ? 2 : 4;
        uint16_t buf[kMaxPlotW] = {};
        static_assert(kBg == 0);
        for (int16_t x = 0; x < plot_w; x = static_cast<int16_t>(x + step)) buf[x] = kRule;
        gfx_stream_box(S, kPlotX, static_cast<int16_t>(kPlotY + y), plot_w, 1, buf);
    }
    for (int16_t q = 1; q <= 3; q++)
        draw_col(S, static_cast<int16_t>(plot_w * q / 4), plot_w, plot_h, 0, static_cast<int16_t>(plot_h - 1), {ripple::kNoCol, 0}, 0);
}

bool RipplePage::paint_plot() {
    const Surface &S = ctx_.screen;
    const int16_t frame_w = static_cast<int16_t>(S.w - 2);
    const int16_t frame_h = static_cast<int16_t>(S.h - 46);
    const int16_t plot_w = plot_w_for(S);
    const int16_t plot_h = plot_h_for(S);

    // Whole rows, edge to edge and before the frame: cells of the panel's black map that are black stay off the wire.
    for (const int16_t rows = static_cast<int16_t>(S.h - kFrameY); ground_y_ < rows; ground_y_ = static_cast<uint8_t>(ground_y_ + kStripH)) {
        const int16_t h = std::min<int16_t>(kStripH, static_cast<int16_t>(rows - ground_y_));
        if (!budget_ok(ctx_.budget, S.w * h, true)) return false;
        gfx_fill(S, 0, static_cast<int16_t>(kFrameY + ground_y_), S.w, h, kBg);
    }
    if (!frame_ok_) {
        if (!budget_ok(ctx_.budget, frame_w * 2 + frame_h * 2, true)) return false;
        draw_frame(S, kFrameX, kFrameY, frame_w, frame_h, 1, kRule);
        frame_ok_ = true;
    }
    if (!plot_dirty_) return true;

    const bool hold = ctx_.keep.ripple.hold;
    const uint16_t trace_ink = !have_sample_ ? kRule : hold ? kStale : meter_.out.below_floor ? kDim : kOk;
    if (trace_ink != last_trace_ink_) {
        plot_col_ = 0;
        recolor_ = true;
        last_trace_ink_ = trace_ink;
    }
    if (ground_y_ != kGrounded) {
        if (!budget_ok(ctx_.budget, 3 * (plot_w + plot_h), true)) return false;
        paint_grid(S, plot_w, plot_h);
        ground_y_ = kGrounded;
    }
    for (int16_t x = static_cast<int16_t>(plot_col_); x < plot_w; x++) {
        const ripple::ColSpan want = have_sample_ ? cols_[x]
                                                  : ripple::ColSpan{static_cast<uint8_t>((plot_h - 1) / 2),
                                                                    static_cast<uint8_t>((plot_h - 1) / 2)};
        const ripple::ColSpan was = shown_[x];
        if (was == want && !recolor_) continue;
        int16_t y0 = 0;
        int16_t y1 = static_cast<int16_t>(plot_h - 1);
        if (was.lo != ripple::kNoCol || was == kBare) {
            int16_t lo = plot_h;
            int16_t hi = -1;
            auto expand = [&](ripple::ColSpan s) {
                if (s.lo <= s.hi && s.hi < plot_h) {
                    lo = std::min<int16_t>(lo, s.lo);
                    hi = std::max<int16_t>(hi, s.hi);
                }
            };
            expand(was);
            expand(want);
            if (was == kBare) {
                if (ctx_.keep.ripple.envelope) expand(env_[static_cast<size_t>(x / kEnvStep)]);
                if (x < kMarkW && have_sample_) { expand({marks_.lo, marks_.lo}); expand({marks_.hi, marks_.hi}); }
            }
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
    plot_dirty_ = recolor_ = false;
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
        fit_screen(S);
        invalidate();
        if (!cfg.hold) cap_due_ = true;
    }

    // A picture is painted to its last column before the next capture, so two captures never share the screen.
    if (!cfg.hold && (cap_due_ || !have_sample_ || (!plot_dirty_ && now_ms - last_cap_ms_ >= (ripple::kTimebases[time_.tb].sample_code == 7 ? 2 * kRefreshMs : kRefreshMs)))) {
        take_sample(now_ms);
    }

    StrBuf<16> vpp_s, freq_s, vrms_s;
    if (have_sample_) {
        ripple::fmt_vpp(meter_.out, vpp_s);
        ripple::fmt_freq(meter_.out, freq_s);
        ripple::fmt_vrms(meter_.out, vrms_s);
    } else {
        vpp_s.fmt<"n/a">();   // one dim word for the readout, its companions stay blank (never "--")
    }
    const uint16_t vpp_ink = !have_sample_ || meter_.out.below_floor ? kDim : meter_.out.clipped ? kCaution : cfg.hold ? kStale : kText;
    const uint16_t freq_ink = !have_sample_ || meter_.out.freq_hz == 0 ? kDim : cfg.hold ? kStale : kAccent;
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
            else if (settings_sel_ == 4) { cfg.envelope = !cfg.envelope; clear_env(); }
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
        plot_dirty_ = true;   // the trace in the held ink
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
