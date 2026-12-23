// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Ripple Meter face: live AC-coupled VBUS waveform on PA1 with Vpp / Vrms / frequency readouts
// and an OK settings sheet (Live/Hold, Time/div, Scale, Trigger, Envelope) reusing UiContext::rows.
#pragma once
#include <array>
#include <cstdint>

#include "k2/core/ripple.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

class RipplePage final : public PageBase {
public:
    static constexpr int16_t kMaxPlotW = 238;     // max native panel width (240) - 4 px borders/margins + 2 headroom
    static constexpr int16_t kMaxPlotH = 194;     // max native panel height (240) - 46 px header/margins
    // Capture cadence, and the page tick while this face shows (Ui::tick): not a multiple of a 20, 25, 50 or 100 Hz period, or
    // every look would land on the same phase of it. The slowest rate blocks the loop for 8.6 ms and takes every second one.
    static constexpr uint32_t kRefreshMs = 43;

    explicit RipplePage(UiContext &c) : PageBase(c, Page::Ripple, rail::kRipple, Icon::Meter) {}
    ~RipplePage();

    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void leave() override;

    // For host tests and inspection.
    bool settings_open() const { return settings_open_; }
    const ripple::Readout &readout() const { return meter_.out; }
    uint16_t active_mv_per_div() const { return mv_per_div_; }
    uint8_t active_timebase() const { return time_.tb; }

private:
    static constexpr uint16_t env_cells(uint16_t w) { return static_cast<uint16_t>((w + kEnvStep - 1) / kEnvStep); }
    static void build_row(void *ctx, int index, bool focused, kit::RowSpec &out);

    void init_fields(const Surface &S);
    void forget_plot();
    void bare_plot(bool blank);
    void paint_grid(const Surface &S, int16_t plot_w, int16_t plot_h);
    void clear_env();
    void fit_screen(const Surface &S);
    void reset_scope(const Surface &S, bool blank);
    void set_marks(uint16_t vref);
    void settings_rows();
    void take_sample(uint32_t now_ms);
    void enter_settings();
    void exit_settings();
    void edit_step(int dir);
    bool can_edit_step(int dir) const;
    void draw_chips();
    bool paint_plot();
    void draw_col(const Surface &S, int16_t x, int16_t plot_w, int16_t plot_h, int16_t y0, int16_t y1,
                  ripple::ColSpan col, uint16_t trace_ink);
    void paint_footer();

    static constexpr uint8_t kGridDue = 0xFE, kGrounded = 0xFF;
    // Member order is flash: 1-byte, 2-byte, 4-byte scalars first (Thumb-1 ldrb/ldrh/ldr), arrays last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    uint8_t settings_sel_ K2_BSS_INIT(0);
    uint8_t drawn_trig_ K2_BSS_INIT(0);      // Shot::trig of the drawn trace
    uint8_t saved_spi_div_ K2_BSS_INIT(0);   // non-zero when SPI3 was boosted to /2 (60 MHz) on entry
    bool settings_open_ K2_BSS_INIT(false);
    bool editing_ K2_BSS_INIT(false);   // the focused value row is open (kit value editor)
    bool have_sample_ K2_BSS_INIT(false);
    bool cap_due_ = true;
    bool probe_due_ = true;             // a slow time base looks once per window at the fastest rate for the true frequency
    bool redraw_ = true;                // the next capture is drawn even without a trigger
    bool frame_ok_ K2_BSS_INIT(false);
    bool plot_dirty_ = true;
    uint8_t ground_y_ = kGrounded;      // the ground from the frame down: rows laid, then kGridDue: the plot's grid is next
    bool recolor_ K2_BSS_INIT(false);   // the trace changed its ink: a column that stands is painted too
    int16_t screen_w_ K2_BSS_INIT(0);
    int16_t screen_h_ K2_BSS_INIT(0);
    uint16_t mv_per_div_ K2_BSS_INIT(0);   // of the drawn trace, 0 before the first
    ripple::ColSpan marks_ K2_BSS_ZERO;    // rows of the last window's highest and lowest sample
    uint16_t vpp_ink_ K2_BSS_INIT(0);
    uint16_t freq_ink_ K2_BSS_INIT(0);
    uint16_t last_trace_ink_ K2_BSS_INIT(0);
    uint16_t plot_col_ K2_BSS_INIT(0);
    uint32_t last_cap_ms_ K2_BSS_INIT(0);
    uint32_t last_draw_ms_ K2_BSS_INIT(0);
    uint32_t probe_hz_ K2_BSS_INIT(0);
    uint32_t chip_sig_ K2_BSS_INIT(0);

    K2_BSS_OBJ(SmallField<16>, vpp_f_);
    K2_BSS_OBJ(SmallField<16>, freq_f_);
    K2_BSS_OBJ(SmallField<16>, vrms_f_);
    K2_BSS_OBJ(Elem, foot_elem_);
    ripple::AutoTime time_;
    ripple::Meter meter_ K2_BSS_ZERO;

    using Columns = std::array<ripple::ColSpan, kMaxPlotW>;
    K2_BSS_OBJ(Columns, cols_);
    K2_BSS_OBJ(Columns, shown_);
    // Envelope on: everything the trace covered since the picture last changed scale. One span per kEnvStep columns keeps this page
    // no larger than the charger test's, the largest base of the page arena.
    static constexpr int16_t kEnvStep = 3;
    using Envelope = std::array<ripple::ColSpan, (kMaxPlotW + kEnvStep - 1) / kEnvStep>;
    K2_BSS_OBJ(Envelope, env_);
};

}  // namespace k2
