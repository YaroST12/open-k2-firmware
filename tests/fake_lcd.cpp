// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host stand-in for src/drivers/lcd.cpp: the same sink diversion, with a 240x240 "panel" RAM behind it.
#include "fake_lcd.h"
#include "k2/core/paint_meter.hpp"
#include "k2/drivers/black_map.hpp"
#include "k2/drivers/pill_hold.hpp"
#include "k2/drivers/lcd_timing.hpp"
#include "k2/ui/pixel_sink.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdio>
#include <cstdlib>
#include <map>
#include <string>
#include <utility>
#include <dlfcn.h>
#include <execinfo.h>

uint16_t g_panel[LCD_WIDTH * LCD_HEIGHT];
unsigned g_lcd_windows;
unsigned g_lcd_pixels;
unsigned long g_lcd_render_px;
unsigned g_lcd_pumps;
uint16_t g_pump_panel[LCD_WIDTH * LCD_HEIGHT];
bool g_pump_snap_armed;
SinkWork g_sink_work;
unsigned g_meter_sent;
unsigned g_meter_unique;
std::uint32_t g_lcd_owner[LCD_WIDTH * LCD_HEIGHT];

namespace {
const k2::lcd::Sink* g_sink;
k2::PixelSink g_panel_sink;
bool g_panel_attached;
bool g_erase;
bool g_clearing;   // inside lcd::fill(): not metered
std::uint8_t g_writes[LCD_WIDTH * LCD_HEIGHT];
unsigned g_wx0, g_wy0, g_wx1, g_wy1, g_cx, g_cy;   // the window and write pointer, as the controller keeps them

// Call-site attribution (K2_OVERDRAW_TRACE=1): the stack at every window start, with the pixels sent and rewritten under it.
constexpr int kFrames = 16;
using Stack = std::array<void *, kFrames>;
struct TraceCount { unsigned sent = 0, rewritten = 0; };
std::map<Stack, TraceCount> g_trace;
Stack g_stack{};
bool g_trace_on = std::getenv("K2_OVERDRAW_TRACE") != nullptr;

// Paint census (lcd_census_*, tests/fake_lcd.h): per (label, call stack of the stream window), what its pixels did to the panel.
// bbox / rows: what a window would cost if only the bounding box of its changed pixels, or only its changed rows (full window
// width), went out: the ceilings of a per-window diff rectangle and of a row-skipping stream.
struct CensusCount {
    unsigned long long sent = 0, same = 0, churn = 0, erase = 0, clear = 0, fill = 0, windows = 0, dead = 0, bbox = 0, rows = 0;
};
// tile8 / tile16: px of the 8x8 / 16x16 tiles holding a net change (the floor of a tile-hash scheme), runs16: their horizontal runs
// (one window each).
struct FrameCount {
    unsigned long long frames = 0, sent = 0, net = 0, max_sent = 0, max_net = 0, windows = 0, tile8 = 0, tile16 = 0, runs16 = 0;
    std::uint32_t hash = 2166136261u;   // FNV-1a over the panel at every frame end: two schemes that show the same frames match
};
bool g_census_on;
const char *g_census_label = "-";
std::map<std::pair<std::string, Stack>, CensusCount> g_census;
std::map<std::string, FrameCount> g_census_frames;
CensusCount *g_cwin;                           // the open window's row
unsigned long long g_cwin_sent, g_cwin_same;   // the open window's pixels, and those that left the panel pixel as it was
unsigned g_cwin_w, g_cwin_x0 = ~0u, g_cwin_y0 = ~0u, g_cwin_x1, g_cwin_y1;   // its width, and the box of its changed pixels
std::uint8_t g_cwin_row[LCD_HEIGHT];                                           // rows of it with a changed pixel
unsigned long long g_frame_sent, g_frame_windows;
std::uint8_t g_frame_writes[LCD_WIDTH * LCD_HEIGHT];
uint16_t g_frame_start[LCD_WIDTH * LCD_HEIGHT];

void census_close_window() {
    if (g_cwin && g_cwin_sent && g_cwin_same == g_cwin_sent) ++g_cwin->dead;
    if (g_cwin && g_cwin_x0 <= g_cwin_x1) {
        g_cwin->bbox += static_cast<unsigned long long>(g_cwin_x1 - g_cwin_x0 + 1) * (g_cwin_y1 - g_cwin_y0 + 1);
        for (unsigned y = g_cwin_y0; y <= g_cwin_y1; ++y) if (g_cwin_row[y]) { g_cwin->rows += g_cwin_w; g_cwin_row[y] = 0; }
    }
    g_cwin = nullptr;
    g_cwin_sent = g_cwin_same = 0;
    g_cwin_x0 = g_cwin_y0 = ~0u;
    g_cwin_x1 = g_cwin_y1 = 0;
}
// `count` pixels from the write pointer (as meter_write walks it), before the panel RAM takes them. px == nullptr: a fill of `color`.
void census_write(std::uint32_t count, const std::uint16_t *px, std::uint16_t color, bool clearing) {
    if (!g_census_on || !g_cwin) return;
    CensusCount &c = *g_cwin;
    c.sent += count;
    if (g_erase) c.erase += count;
    if (clearing) c.clear += count;
    if (!px) c.fill += count;
    g_cwin_sent += count;
    g_frame_sent += count;
    unsigned cx = g_cx, cy = g_cy;
    for (std::uint32_t i = 0; i < count; ++i) {
        if (cx < unsigned(LCD_WIDTH) && cy < unsigned(LCD_HEIGHT)) {
            const unsigned at = cy * LCD_WIDTH + cx;
            const std::uint16_t v = g_erase ? 0 : px ? px[i] : color;
            if (g_panel[at] == v) { ++c.same; ++g_cwin_same; }
            else {
                g_cwin_x0 = std::min(g_cwin_x0, cx); g_cwin_x1 = std::max(g_cwin_x1, cx);
                g_cwin_y0 = std::min(g_cwin_y0, cy); g_cwin_y1 = std::max(g_cwin_y1, cy);
                g_cwin_row[cy] = 1;
            }
            if (g_frame_writes[at]) ++c.churn;
            if (g_frame_writes[at] < 255) ++g_frame_writes[at];
        }
        if (++cx > g_wx1) { cx = g_wx0; if (++cy > g_wy1) cy = g_wy0; }
    }
}

// Counts `count` pixels written from the write pointer, which wraps inside the window.
void meter_write(std::uint32_t count, const std::uint16_t *px = nullptr, std::uint16_t color = 0) {
    census_write(count, px, color, g_clearing);
    if (g_clearing) {   // not metered, but the clear still owns the pixels it wrote
        for (; count; --count) {
            if (g_cx < unsigned(LCD_WIDTH) && g_cy < unsigned(LCD_HEIGHT)) g_lcd_owner[g_cy * LCD_WIDTH + g_cx] = g_lcd_windows;
            if (++g_cx > g_wx1) { g_cx = g_wx0; if (++g_cy > g_wy1) g_cy = g_wy0; }
        }
        return;
    }
    g_meter_sent += count;
    k2::paint::meter.add_px(count);   // the same running total the firmware keeps (Ui reads it to price an erase replay)
    TraceCount *tc = g_trace_on ? &g_trace[g_stack] : nullptr;
    if (tc) tc->sent += count;
    for (; count; --count) {
        if (g_cx < unsigned(LCD_WIDTH) && g_cy < unsigned(LCD_HEIGHT)) {
            g_lcd_owner[g_cy * LCD_WIDTH + g_cx] = g_lcd_windows;
            std::uint8_t &w = g_writes[g_cy * LCD_WIDTH + g_cx];
            if (w == 0) ++g_meter_unique;
            else if (tc) ++tc->rewritten;
            if (w < 255) ++w;
        }
        if (++g_cx > g_wx1) { g_cx = g_wx0; if (++g_cy > g_wy1) g_cy = g_wy0; }
    }
}

void ensure_panel() {
    if (!g_panel_attached) { g_panel_sink.attach(g_panel, LCD_WIDTH, 0, LCD_HEIGHT); g_panel_attached = true; }
}

// ---- paint timing (g_lcd_timing set): the cadence of src/drivers/lcd.cpp, on the world's virtual clock ----
LcdIdleHook g_idle_hook;
struct TimedDma { bool busy = false; double start_us = 0; std::uint32_t total = 0; } g_tdma;
// lcd.cpp g_pacer, on the virtual clock in whole microseconds (wrap-safe like the device's cycle counter).
k2::lcd::ServicePacer g_pacer{k2::lcd::kServiceUs};
double g_round_end_us;   // when the last round ended, for the DMA wait's next stop

std::uint32_t t_clock() { return static_cast<std::uint32_t>(static_cast<std::uint64_t>(g_lcd_timing->now_us())); }
void t_spend(double us) { if (us > 0) g_lcd_timing->spend_us(us); }
void t_round() {   // lcd.cpp run_round(): usb::service() is a no-op on the host
    if (g_idle_hook) g_idle_hook();
    g_round_end_us = g_lcd_timing->now_us();
    g_pacer.finish(t_clock());
}
void t_stream_service() {   // lcd.cpp stream_service()
    if (g_pacer.start(t_clock())) t_round();
}
// lcd.cpp dma_wait(): spin until the transfer has left, serving on the same cadence while it spins.
void t_dma_wait() {
    if (!g_tdma.busy) return;
    const LcdTiming &t = *g_lcd_timing;
    const double end = g_tdma.start_us + g_tdma.total * t.px_us;
    for (;;) {
        const double now = t.now_us();
        if (now >= end) break;
        if (g_pacer.start(t_clock())) { t_round(); continue; }
        // Spin to the transfer's end or the next due round (+1 us: the pacer counts whole microseconds), whichever is first.
        const double next = g_round_end_us + k2::lcd::kServiceUs + 1.0;
        t_spend(std::max(std::min(end, next) - now, 0.01));
    }
    g_tdma.busy = false;
    t_stream_service();
}
void t_dma_start(std::uint32_t n) { g_tdma = {true, g_lcd_timing->now_us(), n}; }
bool g_twin_pending;   // lcd.cpp g_win_pending: the window goes on the wire with the stream's first run
void t_open() {        // lcd.cpp open_window()
    if (!g_twin_pending) return;
    g_twin_pending = false;
    t_dma_wait();
    t_spend(g_lcd_timing->window_us);
}
void t_fill(std::uint32_t n) {   // lcd.cpp stream_fill() on the panel
    t_spend(g_lcd_timing->call_us);
    t_open();
    t_dma_wait();
    if (k2::lcd::use_dma(n)) { t_dma_start(n); return; }   // left in flight
    while (n) {
        const std::uint32_t k = n < 256 ? n : 256;
        t_spend(k * g_lcd_timing->px_us);
        n -= k;
        t_stream_service();
    }
}
void t_pixels(std::uint32_t n) {   // lcd.cpp stream_pixels() on the panel
    t_spend(g_lcd_timing->call_us);
    t_open();
    t_dma_wait();
    if (k2::lcd::use_dma(n)) {   // copied into the free ping-pong buffer, left in flight (serial: waited for)
        t_dma_start(n);
        if (g_lcd_timing->serial) t_dma_wait();
        return;
    }
    t_spend(n * g_lcd_timing->px_us);
    t_stream_service();
}
}  // namespace

const LcdTiming *g_lcd_timing = nullptr;
unsigned long g_lcd_wire_px, g_lcd_wire_windows;

// ---- the driver's filter (black_map.hpp) on the way to the panel ----
// g_panel takes every pixel as asked. A second panel takes only what the filter lets onto the wire; after each window the two
// must agree in it, on every test that paints. Its window runs as the ST7789's does.
namespace {
std::uint16_t g_asked[LCD_WIDTH * LCD_HEIGHT], g_wired[LCD_WIDTH * LCD_HEIGHT];
std::map<Stack, TraceCount> g_wire_trace;
const bool g_wire_trace_on = std::getenv("K2_WIRE_TRACE") != nullptr;

// The wire meter: per pixel of the open frame, the colour it had before the frame and whether it was written / flashed.
struct WireMeter {
    static constexpr std::uint8_t kWritten = 1, kFlashed = 2;
    bool on = false;
    WireUse use;
    unsigned long long windows0 = 0;
    std::uint16_t start[LCD_WIDTH * LCD_HEIGHT]{};
    std::uint8_t state[LCD_WIDTH * LCD_HEIGHT]{};
    std::uint32_t touched[LCD_WIDTH * LCD_HEIGHT]{};
    std::uint32_t n = 0;
    void put(unsigned at, std::uint16_t v) {
        const std::uint16_t shown = g_wired[at];
        const bool again = state[at] & kWritten;
        ++use.sent;
        use.same += shown == v;
        use.twice += again;
        use.waste += shown == v || again;
        if (g_wire_trace_on) {
            TraceCount &tc = g_wire_trace[g_stack];
            ++tc.sent;
            tc.rewritten += shown == v || again;
        }
        if (!again) {
            state[at] = kWritten;
            start[at] = shown;
            touched[n++] = at;
        } else if (shown != start[at] && shown != v) {
            state[at] |= kFlashed;
        }
    }
} g_wm;
struct WirePanel {
    unsigned x0 = 0, y0 = 0, x1 = 0, y1 = 0, cx = 0, cy = 0;
    bool pending = false;
    void window(std::uint16_t a, std::uint16_t b, std::uint16_t c, std::uint16_t d) {
        x0 = cx = a; y0 = cy = b; x1 = c; y1 = d;
        pending = true;
        g_twin_pending = true;
    }
    void put(const std::uint16_t *px, std::uint16_t color, std::uint32_t n) {
        if (pending) { pending = false; ++g_lcd_wire_windows; }
        g_lcd_wire_px += n;
        for (std::uint32_t i = 0; i < n; ++i) {
            if (cx < unsigned(LCD_WIDTH) && cy < unsigned(LCD_HEIGHT)) {
                if (g_wm.on) g_wm.put(cy * LCD_WIDTH + cx, px ? px[i] : color);
                g_wired[cy * LCD_WIDTH + cx] = px ? px[i] : color;
            }
            if (++cx > x1) { cx = x0; if (++cy > y1) cy = y0; }
        }
    }
    void pixels(const std::uint16_t *px, std::uint32_t n) { if (g_lcd_timing) t_pixels(n); put(px, 0, n); }
    void fill(std::uint16_t color, std::uint32_t n) { if (g_lcd_timing) t_fill(n); put(nullptr, color, n); }
} g_wire;
k2::lcd::BlackSkip g_skip;
WirePanel g_ask;   // the asked window, for g_asked
void check_wired() {
    for (unsigned y = g_ask.y0; y <= g_ask.y1 && y < unsigned(LCD_HEIGHT); ++y)
        for (unsigned x = g_ask.x0; x <= g_ask.x1 && x < unsigned(LCD_WIDTH); ++x)
            if (g_asked[y * LCD_WIDTH + x] != g_wired[y * LCD_WIDTH + x]) {
                std::printf("FAIL fake_lcd: x=%u y=%u asked %04x, on the panel %04x (window %u,%u..%u,%u)\n", x, y, unsigned(g_asked[y * LCD_WIDTH + x]),
                            unsigned(g_wired[y * LCD_WIDTH + x]), g_ask.x0, g_ask.y0, g_ask.x1, g_ask.y1);
                std::abort();
            }
}
void filtered(const std::uint16_t *px, std::uint16_t color, std::uint32_t n) {
    for (std::uint32_t i = 0; i < n; ++i) {
        if (g_ask.cx < unsigned(LCD_WIDTH) && g_ask.cy < unsigned(LCD_HEIGHT)) g_asked[g_ask.cy * LCD_WIDTH + g_ask.cx] = px ? px[i] : color;
        if (++g_ask.cx > g_ask.x1) { g_ask.cx = g_ask.x0; if (++g_ask.cy > g_ask.y1) g_ask.cy = g_ask.y0; }
    }
    g_skip.put(g_wire, px, color, n);
}
}  // namespace
LcdIdleHook lcd_idle_hook() { return g_idle_hook; }

// What lcd.cpp puts on the wire once a held pill's rectangle is taken out (pill_hold.hpp): the window and its pixels.
namespace {
struct PanelDown {
    static void begin(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
        if (g_lcd_timing) {
            if (g_lcd_timing->serial) { t_dma_wait(); t_spend(g_lcd_timing->call_us + g_lcd_timing->window_us); }
        }
        check_wired();
        g_skip.begin(g_wire, x0, y0, x1, y1);   // recorded only, as lcd.cpp does
        if (g_lcd_timing && g_lcd_timing->serial) g_twin_pending = false;
        g_ask.window(x0, y0, x1, y1);
        ensure_panel();
        g_panel_sink.window(x0, y0, x1, y1);
        g_wx0 = g_cx = x0; g_wy0 = g_cy = y0; g_wx1 = x1; g_wy1 = y1;
        if (g_trace_on || g_census_on || g_wire_trace_on) { g_stack.fill(nullptr); backtrace(g_stack.data(), kFrames); }
        if (g_census_on) {
            census_close_window();
            g_cwin = &g_census[{g_census_label, g_stack}];
            ++g_cwin->windows;
            ++g_frame_windows;
            g_cwin_w = g_wx1 - g_wx0 + 1;
        }
    }
    static void put(const std::uint16_t *px, std::uint16_t color, std::uint32_t n) {
        if (g_erase) color = 0;
        filtered(g_erase ? nullptr : px, color, n);
        g_lcd_pixels += n;
        meter_write(n, px, color);
        if (!g_erase && px) g_panel_sink.push(px, n);
        else g_panel_sink.fill(color, n);
    }
};
}  // namespace

namespace k2::lcd {

void set_sink(const Sink* sink) { g_sink = sink; }
const Sink* get_sink() { return g_sink; }
bool sink_band(std::uint16_t& first, std::uint16_t& last) {
    if (!g_sink) return pill_hold.rows(first, last);
    if (!g_sink->band) return false;
    g_sink->band(&first, &last);
    return true;
}

void stream_begin(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1) {
    g_lcd_windows++;
    if (g_sink) { g_sink_work.begins++; g_sink->begin(x0, y0, x1, y1); return; }
    pill_hold.begin(PanelDown{}, x0, y0, x1, y1);
}

void stream_pixels(std::span<const std::uint16_t> px) {
    if (g_sink) {
        g_sink_work.pixel_calls++;
        g_sink_work.pixels += px.size();
        g_sink->pixels(px.data(), static_cast<std::uint32_t>(px.size()));
        return;
    }
    g_lcd_render_px += px.size();
    if (g_lcd_timing) t_spend(static_cast<double>(px.size()) * g_lcd_timing->px_cpu_us);   // the caller rendered them, sent or not
    pill_hold.put(PanelDown{}, px.data(), 0, static_cast<std::uint32_t>(px.size()));
}

void stream_fill(std::uint16_t color, std::uint32_t count) {
    if (g_sink) {
        g_sink_work.fill_calls++;
        g_sink_work.fill_pixels += count;
        g_sink->fill(color, count);
        return;
    }
    g_lcd_render_px += count;
    pill_hold.put(PanelDown{}, nullptr, color, count);
}

void stream_end() {
    if (g_sink || !g_lcd_timing) return;
    if (!g_lcd_timing->serial) { g_twin_pending = false; return; }   // the frame stays open, its last transfer running
    t_spend(g_lcd_timing->call_us);
    t_dma_wait();   // the last fill may still be on the wire
}

void flush() {
    if (!g_sink && g_lcd_timing) t_dma_wait();
}

void fill_rect(std::uint16_t x, std::uint16_t y, std::uint16_t w, std::uint16_t h, std::uint16_t color) {
    if (!w || !h) return;
    if (!clip_to_band(y, h)) return;
    stream_begin(x, y, static_cast<std::uint16_t>(x + w - 1), static_cast<std::uint16_t>(y + h - 1));
    stream_fill(color, static_cast<std::uint32_t>(w) * h);
    stream_end();
}

void fill(std::uint16_t color) {
    pill_hold.forget();
    g_clearing = true;
    fill_rect(0, 0, kWidth, kHeight, color);
    g_clearing = false;
}
void clear_strip(std::uint16_t y, std::uint16_t h, std::uint16_t color) {
    g_clearing = true;
    fill_rect(0, y, kWidth, h, color);
    g_clearing = false;
}
void set_rotation(std::uint8_t) {
    g_skip.forget();
    pill_hold.forget();
}
void set_idle_hook(void (*hook)()) { g_idle_hook = hook; }
void pump() {
    g_lcd_pumps++;
    if (g_lcd_timing && g_pacer.force()) t_round();
    if (g_pump_snap_armed) {
        g_pump_snap_armed = false;
        std::copy(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT, g_pump_panel);
    }
}
void set_erase(bool erase) { g_erase = erase; }
bool get_erase() { return g_erase; }
DmaInfo dma_info() { return {}; }
static unsigned g_spi_div = static_cast<unsigned>(kBootSpiDiv);
unsigned spi_div() { return g_spi_div; }
bool set_spi_div(unsigned divider) {
    SpiDiv d;
    if (!lab_spi_div(divider, d)) return false;
    g_spi_div = divider;
    return true;
}

}  // namespace k2::lcd

WireUse lcd_wire_frame() {
    WireUse u = g_wm.use;
    for (std::uint32_t i = 0; i < g_wm.n; ++i) {
        const std::uint32_t at = g_wm.touched[i];
        u.flash += (g_wm.state[at] & WireMeter::kFlashed) != 0;
        g_wm.state[at] = 0;
    }
    u.windows = g_lcd_wire_windows - g_wm.windows0;
    g_wm.windows0 = g_lcd_wire_windows;
    g_wm.n = 0;
    g_wm.use = {};
    return u;
}
void lcd_wire_meter(bool on) {
    lcd_wire_frame();
    g_wm.on = on;
}
void lcd_wire_trace_dump(const char *label) {
    for (const auto &[stack, c] : g_wire_trace) {
        if (!c.rewritten) continue;
        std::printf("TRACE %s sent=%u rewritten=%u", label, c.sent, c.rewritten);
        for (void *a : stack) {
            Dl_info info;
            if (!a || !dladdr(a, &info)) break;
            std::printf(" %lx", static_cast<unsigned long>(static_cast<char *>(a) - static_cast<char *>(info.dli_fbase)));
        }
        std::printf("\n");
    }
    g_wire_trace.clear();
}

void lcd_meter_reset() {
    g_meter_sent = g_meter_unique = 0;
    std::fill(g_writes, g_writes + sizeof g_writes, std::uint8_t{0});
    g_trace.clear();
}
const uint8_t *lcd_meter_writes() { return g_writes; }
unsigned lcd_meter_rewritten(int x0, int y0, int x1, int y1) {
    unsigned n = 0;
    for (int y = std::max(y0, 0); y < std::min(y1, int(LCD_HEIGHT)); ++y)
        for (int x = std::max(x0, 0); x < std::min(x1, int(LCD_WIDTH)); ++x)
            if (g_writes[y * LCD_WIDTH + x] > 1) n += g_writes[y * LCD_WIDTH + x] - 1;
    return n;
}

// One line per call stack that rewrote pixels: "TRACE <label> sent=N rewritten=N off off ...", the offsets in the test binary
// (tools/overdraw_where.py resolves them). Clears the table.
void lcd_meter_trace_dump(const char *label) {
    if (!g_trace_on) return;
    for (const auto &[stack, c] : g_trace) {
        if (!c.rewritten) continue;
        std::printf("TRACE %s sent=%u rewritten=%u", label, c.sent, c.rewritten);
        for (void *a : stack) {
            Dl_info info;
            if (!a || !dladdr(a, &info)) break;
            std::printf(" %lx", static_cast<unsigned long>(static_cast<char *>(a) - static_cast<char *>(info.dli_fbase)));
        }
        std::printf("\n");
    }
    g_trace.clear();
}

// ---- paint census ----
void lcd_census_enable(bool on) {
    g_census_on = on;
    if (on) {
        std::copy(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT, g_frame_start);
        std::fill(g_frame_writes, g_frame_writes + sizeof g_frame_writes, std::uint8_t{0});
        g_frame_sent = g_frame_windows = 0;
    }
    census_close_window();
}
bool lcd_census_on() { return g_census_on; }
void lcd_census_label(const char *label) { census_close_window(); g_census_label = label; }
void lcd_census_frame() {
    if (!g_census_on) return;
    census_close_window();
    unsigned long long net = 0, tile8 = 0, tile16 = 0, runs16 = 0;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) net += g_panel[i] != g_frame_start[i];
    auto tile_dirty = [](int tx, int ty, int n) {
        for (int y = ty * n; y < ty * n + n; ++y)
            for (int x = tx * n; x < tx * n + n; ++x)
                if (g_panel[y * LCD_WIDTH + x] != g_frame_start[y * LCD_WIDTH + x]) return true;
        return false;
    };
    if (net) {
        for (int ty = 0; ty < LCD_HEIGHT / 8; ++ty)
            for (int tx = 0; tx < LCD_WIDTH / 8; ++tx) tile8 += tile_dirty(tx, ty, 8) ? 64 : 0;
        for (int ty = 0; ty < LCD_HEIGHT / 16; ++ty) {
            bool prev = false;
            for (int tx = 0; tx < LCD_WIDTH / 16; ++tx) {
                const bool d = tile_dirty(tx, ty, 16);
                tile16 += d ? 256 : 0;
                runs16 += d && !prev;
                prev = d;
            }
        }
    }
    if (g_frame_sent || net) {
        FrameCount &f = g_census_frames[g_census_label];
        ++f.frames;
        f.sent += g_frame_sent;
        f.net += net;
        f.windows += g_frame_windows;
        f.max_sent = std::max(f.max_sent, g_frame_sent);
        f.max_net = std::max(f.max_net, net);
        f.tile8 += tile8; f.tile16 += tile16; f.runs16 += runs16;
        std::uint32_t h = 2166136261u;
        for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) h = (h ^ g_panel[i]) * 16777619u;
        f.hash = (f.hash ^ h) * 16777619u;
        static const bool each = std::getenv("K2_CENSUS_FRAMEHASH") != nullptr;
        if (each) std::printf("FH %s %llu %08x %llu\n", g_census_label, f.frames, unsigned(h), g_frame_sent);
    }
    std::copy(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT, g_frame_start);
    std::fill(g_frame_writes, g_frame_writes + sizeof g_frame_writes, std::uint8_t{0});
    g_frame_sent = g_frame_windows = 0;
}
void lcd_census_dump(std::FILE *out) {
    lcd_census_frame();
    for (const auto &[key, c] : g_census) {
        if (!c.sent) continue;
        std::fprintf(out, "CENSUS %s sent=%llu same=%llu churn=%llu erase=%llu clear=%llu fill=%llu windows=%llu dead=%llu bbox=%llu rows=%llu",
                     key.first.c_str(), c.sent, c.same, c.churn, c.erase, c.clear, c.fill, c.windows, c.dead, c.bbox, c.rows);
        for (void *a : key.second) {
            Dl_info info;
            if (!a || !dladdr(a, &info)) break;
            std::fprintf(out, " %lx", static_cast<unsigned long>(static_cast<char *>(a) - static_cast<char *>(info.dli_fbase)));
        }
        std::fprintf(out, "\n");
    }
    for (const auto &[label, f] : g_census_frames)
        std::fprintf(out, "FRAMES %s frames=%llu sent=%llu net=%llu windows=%llu max_sent=%llu max_net=%llu tile8=%llu tile16=%llu runs16=%llu hash=%u\n",
                     label.c_str(), f.frames, f.sent, f.net, f.windows, f.max_sent, f.max_net, f.tile8, f.tile16, f.runs16, unsigned(f.hash));
    g_census.clear();
    g_census_frames.clear();
}
