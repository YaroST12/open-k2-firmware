// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Ripple Meter face: live AC-coupled VBUS waveform on PA1 with Vpp / Vrms / frequency readouts
// and an OK settings sheet (Live/Hold, Time/div, Scale, Trigger) reusing UiContext::rows.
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
    static constexpr uint32_t kRefreshMs = 50;    // ~20 Hz capture cadence at boosted CPU/SPI
    static constexpr uint8_t kNoCol = 0xFF;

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
    const ripple::Stats &stats() const { return stats_; }
    uint16_t active_mv_per_div() const { return mv_per_div_; }
    uint8_t active_timebase() const { return active_tb_; }

private:
    static void build_row(void *ctx, int index, bool focused, kit::RowSpec &out);

    void init_fields(const Surface &S);
    void forget_plot();
    void reset_scope(const Surface &S);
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

    // Member order is flash: 1-byte, 2-byte, 4-byte scalars first (Thumb-1 ldrb/ldrh/ldr), arrays last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    uint8_t settings_sel_ K2_BSS_INIT(0);
    uint8_t active_tb_ = ripple::kDefaultTimebase;
    uint8_t saved_spi_div_ K2_BSS_INIT(0);   // non-zero when SPI3 was boosted to /2 (60 MHz) on entry
    bool settings_open_ K2_BSS_INIT(false);
    bool editing_ K2_BSS_INIT(false);   // the focused value row is open (kit value editor)
    bool have_sample_ K2_BSS_INIT(false);
    bool cap_due_ = true;
    bool frame_ok_ K2_BSS_INIT(false);
    bool plot_dirty_ = true;
    int16_t screen_w_ K2_BSS_INIT(0);
    int16_t screen_h_ K2_BSS_INIT(0);
    uint16_t mv_per_div_ = 50;
    uint16_t vpp_ink_ K2_BSS_INIT(0);
    uint16_t freq_ink_ K2_BSS_INIT(0);
    uint16_t last_trace_ink_ K2_BSS_INIT(0);
    uint16_t plot_col_ K2_BSS_INIT(0);
    uint32_t last_cap_ms_ K2_BSS_INIT(0);
    uint32_t chip_sig_ K2_BSS_INIT(0);

    K2_BSS_OBJ(SmallField<16>, vpp_f_);
    K2_BSS_OBJ(SmallField<16>, freq_f_);
    K2_BSS_OBJ(SmallField<16>, vrms_f_);
    K2_BSS_OBJ(Elem, foot_elem_);
    ripple::Stats stats_ K2_BSS_ZERO;

    std::array<ripple::ColSpan, kMaxPlotW> cols_ K2_BSS_ZERO;
    std::array<ripple::ColSpan, kMaxPlotW> shown_ K2_BSS_ZERO;
};

}  // namespace k2
