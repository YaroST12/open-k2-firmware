// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for pure VBUS ripple analysis (k2::ripple) and the Ripple Meter face (RipplePage).
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <span>
#include <string_view>

#include "k2/core/ripple.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "fake_lcd.h"
#include "test_util.h"
#include "ui_stubs.h"

namespace {

using namespace k2;

void fill_sine(std::array<uint16_t, adc::kRippleSamples> &buf, double freq_hz, uint32_t period_ns,
               double amp_counts, double phase = 0.0) {
    const double dt = static_cast<double>(period_ns) * 1e-9;
    for (size_t i = 0; i < buf.size(); i++) {
        const double v = 2056.0 + amp_counts * std::sin(2.0 * 3.14159265358979323846 * freq_hz * (i * dt) + phase);
        buf[i] = static_cast<uint16_t>(v < 0 ? 0 : (v > 4095 ? 4095 : v + 0.5));
    }
}

using Buf = std::array<uint16_t, adc::kRippleSamples>;
std::array<uint16_t, ripple::kWorkSize> g_work{};
uint32_t period_of(uint8_t code) { return adc::sample_period_ns(code, adc::kAdcClockHz); }
ripple::Shot look(const Buf &b, uint8_t tb, ripple::Trigger trig = ripple::Trigger::Auto) {
    return ripple::analyze(b, period_of(ripple::kTimebases[tb].sample_code), tb, trig, g_work);
}
ripple::Readout read_of(const ripple::Shot &s, uint32_t hz, uint16_t vref = 1489) {
    ripple::Meter m;
    CHECK_COND(m.add(s, hz, vref, 1000));   // the first capture publishes at once
    return m.out;
}

void test_below_floor_noise() {
    Buf buf{};
    for (size_t i = 0; i < buf.size(); i++) buf[i] = static_cast<uint16_t>(2056 + ((i & 1) ? 4 : -4));
    buf[0] = 1600;   // the mux settling is not signal
    buf[1] = 2600;
    const ripple::Shot st = look(buf, 4);
    CHECK_COND(st.valid);
    CHECK_COND(st.below_floor());
    CHECK_COND(st.trig == 0);
    CHECK_EQ(st.pp(), 8);
    CHECK_EQ(st.freq_hz, 0u);
    const ripple::Readout r = read_of(st, 0);
    StrBuf<16> s;
    ripple::fmt_vpp(r, s);
    CHECK_STR(s.c_str(), "PA1 < floor");
    ripple::fmt_freq(r, s);
    CHECK_STR(s.c_str(), "n/a");
}

void test_sine_vpp_rms_freq_and_trigger() {
    // 100 kHz, 24 counts p-p = 19 mV at VDD 3.3 V.
    Buf buf{};
    fill_sine(buf, 100000.0, period_of(0), 12.0, 1.2);
    buf[0] = 1900;
    const ripple::Shot st = look(buf, 1);
    CHECK_COND(st.freq_hz >= 99500u && st.freq_hz <= 100500u);
    CHECK_COND(st.trig != 0);
    const ripple::Readout r = read_of(st, st.freq_hz);
    CHECK_COND(r.vpp_mv >= 18 && r.vpp_mv <= 20);
    CHECK_COND(r.vrms_mv >= 6 && r.vrms_mv <= 7);
    const ripple::Shot free = look(buf, 1, ripple::Trigger::Free);
    CHECK_COND(free.trig == 0);
    CHECK_EQ(free.start_q4, 0);
    CHECK_EQ(free.freq_hz, st.freq_hz);
}

// The trigger point is the mean crossing between two samples: whatever the phase, the drawn line stands still.
void test_trigger_does_not_jitter() {
    std::array<ripple::ColSpan, 204> first{}, cols{};
    int worst = 0;
    for (int k = 0; k < 40; k++) {
        Buf buf{};
        fill_sine(buf, 65000.0, period_of(0), 60.0, k * 0.157);
        const ripple::Shot st = look(buf, 0);
        CHECK_COND(st.trig != 0);
        ripple::project(buf, st, ripple::Scale(2056 * 16, 50, 1489, 192), k ? cols : first);
        if (k) for (size_t x = 0; x < cols.size(); x++) {
            worst = std::max(worst, std::abs(cols[x].lo - first[x].lo));
            worst = std::max(worst, std::abs(cols[x].hi - first[x].hi));
        }
    }
    CHECK_COND(worst <= 3);   // of 192 rows; a one-sample error is 18 on the slope
    // The crossing sits a quarter in from the left: column 51 crosses the middle row upwards.
    CHECK_COND(first[51].lo <= 96 && first[51].hi >= 94);
    CHECK_COND(first[45].lo > first[57].hi);
}

// Whatever Auto shows from 700 Hz to 300 kHz, every capture holds a trigger, at any phase.
void test_every_capture_triggers() {
    for (const double hz : {700.0, 1200.0, 2600.0, 3200.0, 5000.0, 7000.0, 12000.0, 26000.0, 100000.0, 300000.0}) {
        const uint8_t tb = ripple::resolve_auto_timebase(ripple::kTimebaseCount - 1, static_cast<uint32_t>(hz));
        for (int k = 0; k < 24; k++) {
            Buf buf{};
            fill_sine(buf, hz, period_of(ripple::kTimebases[tb].sample_code), 80.0, k * 0.262);
            CHECK_EQ(look(buf, tb).trig, 1);
        }
    }
}

// Bursts: the frequency is the carrier's, not the carrier averaged with the pause, and the picture starts at a burst.
void test_burst_holdoff_and_frequency() {
    for (int shift = 0; shift < 200; shift += 13) {
        Buf buf{};
        for (size_t i = 0; i < buf.size(); i++) {
            const size_t p = (i + static_cast<size_t>(shift)) % 200;   // 6 cycles of 10 samples, 140 quiet
            const double v = p < 60 ? 60 * std::sin(2 * 3.14159265358979 * static_cast<double>(p) / 10.0) : 0;
            buf[i] = static_cast<uint16_t>(2056.5 + v);
        }
        const ripple::Shot st = look(buf, 0);
        CHECK_COND(st.freq_hz >= 105000u && st.freq_hz <= 109000u);   // 1.0718 MS/s / 10
        CHECK_COND(st.trig != 0);
        // The quiet level lies a hair above the mean, so the first rise that crosses it is the second cycle's.
        const int trig = (st.start_q4 + st.win_q4 / 4 + 8) / 16 + static_cast<int>(ripple::kSkipSamples) + shift;
        CHECK_COND(trig % 200 >= 9 && trig % 200 <= 11);
    }
}

// Noise well above the floor has no frequency; a spike does not desensitise the detector, nor do narrow pulses escape it.
void test_frequency_judgement() {
    uint32_t r = 12345;
    int named = 0;
    for (int k = 0; k < 20; k++) {
        Buf buf{};
        for (auto &v : buf) { r = r * 1664525u + 1013904223u; v = static_cast<uint16_t>(2056 - 30 + (r >> 16) % 61); }
        named += look(buf, 0).freq_hz != 0;
    }
    CHECK_COND(named <= 6);
    Buf buf{};
    fill_sine(buf, 20000.0, period_of(0), 30.0);
    buf[200] = 2400;
    CHECK_COND(look(buf, 1).freq_hz > 19700u && look(buf, 1).freq_hz < 20300u);
    for (const int sign : {1, -1}) {
        for (size_t i = 0; i < buf.size(); i++) buf[i] = static_cast<uint16_t>(2056 + (i % 50 == 0 ? sign * 200 : 0));
        CHECK_COND(look(buf, 0).freq_hz > 21000u && look(buf, 0).freq_hz < 21800u);   // 1.0718 MS/s / 50
    }
    // A fast ripple seen at a slow rate folds down: only the code 0 look is believed above kSlowFreqMaxHz.
    CHECK_EQ(ripple::trusted_freq(7, 19000, 0), 0u);
    CHECK_EQ(ripple::trusted_freq(7, 19000, 100000), 100000u);
    CHECK_EQ(ripple::trusted_freq(7, 300, 0), 300u);
    CHECK_EQ(ripple::trusted_freq(0, 19000, 0), 19000u);
}

// Every column holds the line's exact extent: neighbours touch, a one-sample spike shows, sparse samples are joined.
void test_project_is_exact() {
    constexpr uint8_t kH = 192;
    for (const uint8_t tb : {0, 1, 3, 4, 6}) {
        for (const int w : {204, 236}) {
            Buf buf{};
            fill_sine(buf, tb >= 4 ? 700.0 : 40000.0, period_of(ripple::kTimebases[tb].sample_code), 120.0, 0.4);
            const ripple::Scale sc(2056 * 16, 100, 1489, kH);
            ripple::Shot st = look(buf, tb);
            const size_t at = ripple::kSkipSamples + st.start_q4 / 16 + st.win_q4 / 32;
            buf[at] = 2056 + 230;
            std::array<ripple::ColSpan, 236> cols{};
            ripple::project(buf, st, sc, std::span(cols).first(static_cast<size_t>(w)));
            uint8_t top = 255;
            for (int x = 0; x < w; x++) {
                CHECK_COND(cols[x].lo <= cols[x].hi && cols[x].hi < kH);
                if (x) CHECK_COND(cols[x].lo <= cols[x - 1].hi && cols[x - 1].lo <= cols[x].hi);
                top = std::min(top, cols[x].lo);
            }
            CHECK_EQ(top, sc.row((2056 + 230) * 16));
        }
    }
    // Four samples per eight columns: a ramp of 0 .. 100 counts has one slope, no steps.
    Buf ramp{};
    for (size_t i = 0; i < ramp.size(); i++) ramp[i] = static_cast<uint16_t>(2000 + 4 * i);
    ripple::Shot st;
    st.valid = true; st.win_q4 = 16 * 20;
    std::array<ripple::ColSpan, 204> cols{};
    ripple::project(ramp, st, ripple::Scale(2056 * 16, 50, 1489, kH), cols);
    for (size_t x = 1; x < cols.size(); x++) CHECK_COND(cols[x].hi - cols[x].lo <= 1 && cols[x - 1].lo >= cols[x].lo);
}

void test_scale_rows_and_auto_steps() {
    const ripple::Scale sc(2056 * 16, 50, 1489, 193);
    CHECK_EQ(sc.row(2056 * 16), 96);
    CHECK_EQ(sc.row((2056 + 124) * 16), 0);      // 124 counts = 99.9 mV: two divisions
    CHECK_EQ(sc.row((2056 - 124) * 16), 192);
    CHECK_EQ(sc.row(4095 * 16), 0);
    CHECK_EQ(sc.row(0), 192);
    CHECK_EQ(ripple::counts_to_mv(1241 * 16, 1489), 1000);
    CHECK_EQ(ripple::counts_to_mv(-1241 * 16, 0), -1000);   // no reading: nominal
    using ripple::auto_mv_per_div;
    CHECK_EQ(auto_mv_per_div(0, 10, false), 10u);
    CHECK_EQ(auto_mv_per_div(0, 85, false), 50u);
    CHECK_EQ(auto_mv_per_div(50, 86, false), 100u);   // grows at once
    CHECK_EQ(auto_mv_per_div(100, 80, true), 100u);   // 80 mV would fit 50, but not with a fifth to spare
    CHECK_EQ(auto_mv_per_div(100, 68, false), 100u);  // and only a closed window shrinks
    CHECK_EQ(auto_mv_per_div(100, 68, true), 50u);
    CHECK_EQ(auto_mv_per_div(100, 3, true), 10u);
    CHECK_EQ(auto_mv_per_div(10, 1650, false), 1000u);
}

// The readouts cover a window of captures: a burst only one of them saw is in the p-p, and the bias drift between them is in
// the RMS.
void test_meter_window() {
    Buf quiet{}, loud{};
    quiet.fill(2056);
    fill_sine(loud, 100000.0, period_of(0), 100.0);
    ripple::Meter m;
    CHECK_COND(m.add(look(quiet, 0), 0, 1489, 1000));
    CHECK_COND(m.out.below_floor);
    for (uint32_t i = 1; i <= 10; i++) CHECK_COND(!m.add(look(i == 4 ? loud : quiet, 0), i == 4 ? 100000 : 0, 1489, 1000 + 50 * i));
    CHECK_COND(m.add(look(quiet, 0), 0, 1489, 1550));   // 500 ms after the window's first capture
    CHECK_COND(m.out.vpp_mv >= 158 && m.out.vpp_mv <= 162);
    CHECK_EQ(m.out.freq_hz, 100000u);
    CHECK_COND(m.out.vrms_mv >= 16 && m.out.vrms_mv <= 18);   // 57 mV RMS in one capture of eleven
    // Two levels 100 counts apart, each capture flat: 50 counts RMS = 40 mV.
    Buf high{};
    high.fill(2156);
    ripple::Meter d;
    d.add(look(quiet, 0), 0, 1489, 0);
    for (uint32_t i = 0; i < 12 && !d.add(look(i & 1 ? high : quiet, 0), 0, 1489, 1000 + 50 * i); i++) {}
    CHECK_COND(d.out.vrms_mv >= 38 && d.out.vrms_mv <= 42);
    CHECK_COND(d.center_q4 > 2090 * 16 && d.center_q4 < 2120 * 16);
    // The largest signal the ADC can give stays inside 32 bits, capture after capture, and says it is clipped.
    Buf rail{};
    for (size_t i = 0; i < rail.size(); i++) rail[i] = (i / 8) & 1 ? 4095 : 0;
    ripple::Meter c;
    c.add(look(rail, 0), 0, 1489, 0);
    for (int i = 0; i < ripple::kWindowMaxShots; i++) c.add(look(rail, 0), 0, 1489, 1);
    CHECK_COND(c.out.clipped);
    CHECK_COND(c.out.vrms_mv >= 1640 && c.out.vrms_mv <= 1660);
    // A change under 3 % leaves the digits alone, a larger one does not.
    ripple::Meter q;
    q.add(look(loud, 0), 100000, 1489, 0);
    const int32_t was = q.out.vpp_mv;
    fill_sine(loud, 100000.0, period_of(0), 102.0);
    q.add(look(loud, 0), 100400, 1489, 1); q.add(look(loud, 0), 100400, 1489, 600);
    CHECK_EQ(q.out.vpp_mv, was);
    CHECK_EQ(q.out.freq_hz, 100000u);
    fill_sine(loud, 100000.0, period_of(0), 120.0);
    q.add(look(loud, 0), 102000, 1489, 700); q.add(look(loud, 0), 102000, 1489, 1300);
    CHECK_COND(q.out.vpp_mv > was + 25);
    CHECK_EQ(q.out.freq_hz, 102000u);
}

void test_auto_timebase_resolution() {
    CHECK_STR(ripple::timebase_menu_label(0), "Auto");
    for (uint8_t i = 1; i < ripple::kTimebaseSettingCount; i++) {
        CHECK_STR(ripple::timebase_menu_label(i), ripple::kTimebases[i - 1].menu_label);
    }
    using ripple::resolve_auto_timebase;
    CHECK_EQ(resolve_auto_timebase(4, 60000), 0u);   // 25us (6.0 cycles)
    CHECK_EQ(resolve_auto_timebase(4, 24000), 1u);   // 25us has 2.4 cycles (< 2.5) -> 50us (4.8 cycles)
    CHECK_EQ(resolve_auto_timebase(1, 5400), 3u);    // 200us (4.3 cycles)
    CHECK_EQ(resolve_auto_timebase(1, 1200), 5u);    // 1ms (4.8 cycles)
    CHECK_EQ(resolve_auto_timebase(1, 100), 6u);     // 2ms (clamped at slowest)
    CHECK_EQ(resolve_auto_timebase(1, 10000), 1u);   // 1.5 .. 8 cycles stay put
    CHECK_EQ(resolve_auto_timebase(1, 35000), 1u);

    ripple::AutoTime a;
    CHECK_COND(!a.step(0, true, true));      // the floor never hunts
    CHECK_COND(a.step(0, false, false));     // nothing regular yet: slower on every capture
    CHECK_EQ(a.tb, 2);
    CHECK_COND(a.step(1200, false, false));  // the first frequency settles it
    CHECK_EQ(a.tb, 5);
    CHECK_COND(!a.step(0, false, false));    // a capture between two bursts changes nothing
    CHECK_COND(!a.step(60000, false, false));
    CHECK_COND(a.step(60000, false, true));  // a closed window does
    CHECK_EQ(a.tb, 0);
    CHECK_COND(a.step(0, false, true));      // a whole window without one looks slower
    ripple::AutoTime b;
    for (int i = 0; i < 20; i++) b.step(0, false, false);
    CHECK_EQ(b.tb, ripple::kTimebaseCount - 1);
}

void test_envelope_and_refit() {
    ripple::ColSpan e{ripple::kNoCol, ripple::kNoCol};
    CHECK_COND(ripple::widen(e, {50, 60}));
    CHECK_COND(!ripple::widen(e, {52, 60}));
    CHECK_COND(ripple::widen(e, {10, 12}));
    CHECK_EQ(e.lo, 10); CHECK_EQ(e.hi, 60);
    std::array<ripple::ColSpan, 236> c{};
    for (int x = 0; x < 204; x++) c[x] = {static_cast<uint8_t>(x / 2), static_cast<uint8_t>(x / 2 + 1)};
    ripple::refit(c, 204, 236, 192, 160);
    CHECK_EQ(c[0].lo, 0); CHECK_EQ(c[235].lo, 101 * 160 / 192); CHECK_EQ(c[118].lo, 51 * 160 / 192);
    ripple::refit(c, 236, 204, 160, 192);
    CHECK_COND(std::abs(c[203].lo - 101) <= 2);
    c[0] = {ripple::kNoCol, ripple::kNoCol};
    ripple::refit(c, 204, 236, 192, 160);
    CHECK_EQ(c[0].lo, ripple::kNoCol);
}

void test_formatters() {
    ripple::Readout s;
    StrBuf<16> out;
    ripple::fmt_vpp(s, out);
    CHECK_STR(out.c_str(), "n/a");
    s.valid = true;
    s.vpp_mv = 1240;
    s.vrms_mv = 438;
    s.freq_hz = 62500;
    ripple::fmt_vpp(s, out);
    CHECK_STR(out.c_str(), "PA1 1.24Vpp");
    s.vpp_mv = 42;
    ripple::fmt_vpp(s, out);
    CHECK_STR(out.c_str(), "PA1 42mVpp");
    s.clipped = true;
    ripple::fmt_vpp(s, out);
    CHECK_STR(out.c_str(), "PA1 clipped");
    ripple::fmt_vrms(s, out);
    CHECK_STR(out.c_str(), "438mVrms");
    ripple::fmt_freq(s, out);
    CHECK_STR(out.c_str(), "62.5kHz");
    s.freq_hz = 125400;
    ripple::fmt_freq(s, out);
    CHECK_STR(out.c_str(), "125kHz");
    s.freq_hz = 420;
    ripple::fmt_freq(s, out);
    CHECK_STR(out.c_str(), "420Hz");
}

static uint8_t g_last_sample_code = 0xFF;
static int g_capture_calls = 0;
static uint32_t fake_sine_capture(std::span<uint16_t, adc::kRippleSamples> out, uint8_t sample_code) {
    g_last_sample_code = sample_code;
    g_capture_calls++;
    const uint32_t period_ns = adc::sample_period_ns(sample_code, adc::kAdcClockHz);
    std::array<uint16_t, adc::kRippleSamples> tmp{};
    fill_sine(tmp, 5000.0, period_ns, 100.0);
    for (size_t i = 0; i < out.size(); i++) out[i] = tmp[i];
    return period_ns;
}

void test_ripple_page_navigation_and_settings() {
    g_stub = {};
    g_stub.ripple_fn = &fake_sine_capture;
    g_capture_calls = 0;
    g_last_sample_code = 0xFF;
    adc::Reading ar{};
    ar.vref_raw = 1489;
    g_stub.adc = ar;

    Ui ui;
    uint32_t t = 1000;
    lcd::set_spi_div(4);
    ui.init(t);
    ui.goto_page(static_cast<uint8_t>(Page::Ripple), t);
    CHECK_COND(ui.page() == Page::Ripple);
    // Default is Auto (0), which starts at kDefaultTimebase (code 0) and auto-switches 5 kHz -> 200us (tb 3, code 3).
    for (int i = 0; i < 6; i++) { t += 100; ui.tick(t); }
    CHECK_COND(g_capture_calls >= 2);
    CHECK_EQ(g_last_sample_code, ripple::kTimebases[3].sample_code);
    // SPI3 boosted to /2 (60 MHz) while Ripple is active.
    CHECK_EQ(lcd::spi_div(), 2u);

    // Check portrait (rot 0, content 208x240 at x0=16, y0=0) frame borders: x=1..206, y=45..238 -> panel x=17..222, y=45..238.
    CHECK_EQ(g_panel[45 * 240 + 17], kRule);
    CHECK_EQ(g_panel[45 * 240 + 222], kRule);
    CHECK_EQ(g_panel[238 * 240 + 17], kRule);
    CHECK_EQ(g_panel[238 * 240 + 222], kRule);

    // Check landscape (rot 1, content 240x208 at x0=0, y0=16) frame borders: x=1..238, y=45..206 -> panel x=1..238, y=61..222.
    ui.set_rotation(1, t);
    for (int i = 0; i < 10; i++) { t += 100; ui.tick(t); }
    CHECK_EQ(g_panel[61 * 240 + 1], kRule);
    CHECK_EQ(g_panel[61 * 240 + 238], kRule);
    CHECK_EQ(g_panel[222 * 240 + 1], kRule);
    CHECK_EQ(g_panel[222 * 240 + 238], kRule);
    ui.set_rotation(0, t);
    for (int i = 0; i < 10; i++) { t += 100; ui.tick(t); }

    CHECK_COND(label_violation(ui.labels()) == nullptr);

    // Short OK opens Settings overlay.
    ui.on_button(Button::Ok, ButtonEvent::Short, t);
    t += 100; ui.tick(t);
    CHECK_COND(label_violation(ui.labels()) == nullptr);

    // The settings rows stop at their ends: Up dim on the first row, Dn on the last.
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    ui.on_button(Button::Minus, ButtonEvent::Short, t);   // no wrap to the last row
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);
    for (int i = 0; i < 5; i++) ui.on_button(Button::Plus, ButtonEvent::Short, t);   // past the last row: stays
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
    for (int i = 0; i < 4; i++) ui.on_button(Button::Minus, ButtonEvent::Short, t);  // back on row 0
    CHECK_EQ(dim(Button::Minus), true);  CHECK_EQ(dim(Button::Plus), false);

    // The kit value editor (value_edit.hpp): two-value rows toggle on OK, Time / div and Scale open with OK and step with - / +.
    const auto ok_word = [&](const char *w) {
        char buf[24];
        label_text(buf, ui.labels().b[static_cast<int>(Button::Ok)], 23);
        return std::string_view(buf) == w;
    };
    CHECK_COND(ok_word("Toggle"));                         // Capture
    ui.on_button(Button::Plus, ButtonEvent::Short, t);     // Time / div
    CHECK_COND(ok_word("Set"));
    ui.on_button(Button::Ok, ButtonEvent::Short, t);       // opens the value
    CHECK_COND(ok_word("Done"));
    CHECK_COND(label_violation(ui.labels()) == nullptr);
    CHECK_EQ(dim(Button::Minus), true);                    // Auto is the first value
    // + steps to the last value (2ms, setting 7) and stops there; - comes back to 200us (setting 4 -> kTimebases[3], code 3).
    for (uint8_t s = 0; s < ripple::kTimebaseSettingCount + 2; s++) ui.on_button(Button::Plus, ButtonEvent::Short, t);
    CHECK_EQ(dim(Button::Plus), true);
    CHECK_EQ(dim(Button::Minus), false);
    for (int i = 0; i < 3; i++) ui.on_button(Button::Minus, ButtonEvent::Short, t);
    // BACK closes the value, still in the rows (+/- move again); a second BACK closes settings with a fresh capture at code 3.
    ui.on_button(Button::Back, ButtonEvent::Short, t);
    CHECK_COND(ok_word("Set"));
    ui.on_button(Button::Plus, ButtonEvent::Short, t);     // Scale
    ui.on_button(Button::Minus, ButtonEvent::Short, t);    // Time / div
    CHECK_COND(ok_word("Set"));
    ui.on_button(Button::Back, ButtonEvent::Short, t);
    const int before = g_capture_calls;
    t += 100; ui.tick(t);
    CHECK_COND(g_capture_calls > before);
    CHECK_EQ(g_last_sample_code, ripple::kTimebases[3].sample_code);

    // Long OK toggles Hold: no new captures while held.
    ui.on_button(Button::Ok, ButtonEvent::Long, t);
    const int held_calls = g_capture_calls;
    for (int i = 0; i < 5; i++) { t += 300; ui.tick(t); }
    CHECK_EQ(g_capture_calls, held_calls);

    // Long OK again resumes live capture.
    ui.on_button(Button::Ok, ButtonEvent::Long, t);
    t += 100; ui.tick(t);
    CHECK_COND(g_capture_calls > held_calls);

    // Back leaves the entered page for the ring (still Ripple, still boosted); Plus and the pause then step on to the K2 page,
    // which leaves Ripple and restores the SPI3 divider to /4.
    ui.on_button(Button::Back, ButtonEvent::Short, t);
    CHECK_COND(ui.ring_view());
    CHECK_COND(ui.page() == Page::Ripple);
    CHECK_EQ(lcd::spi_div(), 2u);
    ui.on_button(Button::Plus, ButtonEvent::Short, t);
    t += 100; ui.tick(t);
    CHECK_COND(ui.page() == Page::Ripple);   // the overlay is up over it
    t += ring::kPauseMs; ui.tick(t);
    CHECK_COND(ui.page() != Page::Ripple);
    CHECK_EQ(lcd::spi_div(), 4u);
}

static double g_test_phase = 0.0, g_test_amp = 40.0;
static uint32_t fake_phased_sine(std::span<uint16_t, adc::kRippleSamples> out, uint8_t sample_code) {
    g_capture_calls++;
    const uint32_t period_ns = adc::sample_period_ns(sample_code, adc::kAdcClockHz);
    std::array<uint16_t, adc::kRippleSamples> tmp{};
    fill_sine(tmp, 5000.0, period_ns, g_test_amp, g_test_phase);
    for (size_t i = 0; i < out.size(); i++) out[i] = tmp[i];
    return period_ns;
}

void test_ripple_partial_y_and_ink_cache() {
    g_stub = {};
    g_stub.ripple_fn = &fake_phased_sine;
    g_capture_calls = 0;
    g_test_phase = 0.0;
    adc::Reading ar{};
    ar.vref_raw = 1489;
    g_stub.adc = ar;

    Ui ui;
    uint32_t t = 1000;
    ui.init(t);
    ui.goto_page(static_cast<uint8_t>(Page::Ripple), t);
    for (int i = 0; i < 30; i++) { t += 50; ui.tick(t); }
    const int calls_before = g_capture_calls;

    // One 50 ms step captures again; the trigger holds a signal of another phase still, so next to nothing is painted.
    g_test_phase = 1.0;
    unsigned w0 = g_lcd_windows, p0 = g_lcd_pixels;
    const auto step = [&] { t += 50; ui.tick(t); for (int i = 0; i < 4; i++) { t += 10; ui.tick(t); } };
    step();
    CHECK_COND(g_capture_calls > calls_before);
    CHECK_COND(g_lcd_pixels - p0 < 2000);
    // A larger one repaints each column once, only over the rows the line left or entered.
    g_test_amp = 42.0;
    w0 = g_lcd_windows; p0 = g_lcd_pixels;
    step();
    CHECK_COND(g_lcd_windows - w0 > 0 && g_lcd_windows - w0 <= 2 * 220);
    CHECK_COND(g_lcd_pixels - p0 > 0 && g_lcd_pixels - p0 < 204u * 192u / 4u);

    // Long OK toggles Hold: trace_ink changes from kOk to kStale and repaints the trace.
    ui.on_button(Button::Ok, ButtonEvent::Long, t);
    for (int i = 0; i < 6; i++) { t += 10; ui.tick(t); }
    int stale_px = 0;
    for (int y = 46; y < 238; y++) {
        for (int x = 18; x < 222; x++) {
            if (g_panel[y * 240 + x] == kStale) stale_px++;
        }
    }
    CHECK_COND(stale_px > 50);
}

// Envelope on: rows the trace has covered stay dark green behind it; off: gone. A held picture survives a turn of the K2.
void test_ripple_envelope_and_held_turn() {
    g_stub = {};
    g_stub.ripple_fn = &fake_phased_sine;
    g_test_phase = 0; g_test_amp = 60.0;
    adc::Reading ar{};
    ar.vref_raw = 1489;
    g_stub.adc = ar;
    Ui ui;
    uint32_t t = 1000;
    ui.init(t);
    ui.goto_page(static_cast<uint8_t>(Page::Ripple), t);
    const auto run = [&](int n) { for (int i = 0; i < n; i++) ui.tick(t += 10); };
    const auto count = [](uint16_t c) {
        int n = 0;
        for (int y = 46; y < 238; y++) for (int x = 18; x < 222; x++) n += g_panel[y * 240 + x] == c;
        return n;
    };
    const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t += 10); run(5); };
    run(200);
    CHECK_EQ(count(kOkT), 0);
    key(Button::Ok);
    for (int i = 0; i < 4; i++) key(Button::Plus);
    key(Button::Ok);
    key(Button::Back);
    run(100);
    g_test_amp = 45.0;
    run(100);
    CHECK_COND(count(kOkT) > 200);                    // the 15 counts the line no longer reaches
    const int live = count(kOk);
    CHECK_COND(live > 200);
    key(Button::Ok, ButtonEvent::Long);
    run(50);
    ui.set_rotation(2, t); run(50);
    CHECK_COND(count(kStale) > live / 2);
    ui.set_rotation(1, t); run(50);                   // 236 x 160
    int cols = 0;
    for (int x = 2; x < 238; x++) {
        int n = 0;
        for (int y = 62; y < 222; y++) n += g_panel[y * 240 + x] == kStale;
        cols += n > 0;
    }
    CHECK_EQ(cols, 236);
    ui.set_rotation(0, t); run(50);
    key(Button::Ok, ButtonEvent::Long);
    key(Button::Ok);
    for (int i = 0; i < 4; i++) key(Button::Plus);
    key(Button::Ok);
    key(Button::Back);
    run(100);
    CHECK_EQ(count(kOkT), 0);
}

}  // namespace

int main() {
    test_below_floor_noise();
    test_sine_vpp_rms_freq_and_trigger();
    test_trigger_does_not_jitter();
    test_every_capture_triggers();
    test_burst_holdoff_and_frequency();
    test_frequency_judgement();
    test_project_is_exact();
    test_scale_rows_and_auto_steps();
    test_meter_window();
    test_envelope_and_refit();
    test_auto_timebase_resolution();
    test_formatters();
    test_ripple_page_navigation_and_settings();
    test_ripple_partial_y_and_ink_cache();
    test_ripple_envelope_and_held_turn();
    return test_report("test_ripple");
}
