// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#pragma once
#include <stdint.h>
#include <cstdio>
#include "k2/drivers/lcd.hpp"
inline constexpr int LCD_WIDTH = k2::lcd::kWidth, LCD_HEIGHT = k2::lcd::kHeight;
extern uint16_t g_panel[LCD_WIDTH * LCD_HEIGHT];
extern unsigned g_lcd_windows;   // stream_begin calls: a steady screen must not add to it
extern unsigned g_lcd_pumps;     // lcd::pump() calls (the QR encoder's poll hook)
// Per panel pixel (y * 240 + x): the g_lcd_windows value of the stream window that last wrote it (0 = never). The overlap
// recorder (tests/overlap_log.cpp) reads it to tell which draws still show on the frame.
extern std::uint32_t g_lcd_owner[LCD_WIDTH * LCD_HEIGHT];
extern unsigned g_lcd_pixels;    // pixels actually sent to the panel (not screenshot sinks)
extern unsigned long g_lcd_render_px;   // pixels the painters streamed, a held or closing pill's rows included (what the K2's paint_px counts)
// The panel as it was at the FIRST lcd::pump() after g_pump_snap_armed was set (what the screen shows while a slow encode runs).
extern uint16_t g_pump_panel[LCD_WIDTH * LCD_HEIGHT];
extern bool g_pump_snap_armed;
// What the drawing code asked of a screenshot sink (set_sink), counted at the lcd stream calls: the work a capture does per
// strip. A text row is one pixel call, so pixel_calls is also the number of rendered glyph rows.
struct SinkWork {
    unsigned begins = 0, pixel_calls = 0, fill_calls = 0;
    unsigned long long pixels = 0, fill_pixels = 0;
};
extern SinkWork g_sink_work;
// Overdraw meter (panel mode only, not screenshot sinks): per-pixel write counts since lcd_meter_reset(). The full-screen
// lcd::fill() (the clear before a repaint) is not metered, like the clear subtracted from the hardware readings.
extern unsigned g_meter_sent;      // pixels sent since the reset
extern unsigned g_meter_unique;    // distinct panel pixels written at least once since the reset
// What went on the wire: the driver leaves black over black out (include/k2/drivers/black_map.hpp).
extern unsigned long g_lcd_wire_px, g_lcd_wire_windows;
void lcd_meter_reset();
const uint8_t *lcd_meter_writes();   // per pixel (240*240, y * 240 + x): writes since the reset, saturating at 255
// What was written to one pixel row span more than once: rows y0..y1-1, x0..x1-1.
unsigned lcd_meter_rewritten(int x0, int y0, int x1, int y1);   // sum over the area of (writes - 1) for pixels written twice or more
void lcd_meter_trace_dump(const char *label);   // K2_OVERDRAW_TRACE=1: print and clear the rewrite call stacks

// Paint census (tests/test_ui_paint_census.cpp, tools/paint_census.py): every panel pixel sent while it is on is booked to the
// current label and the call stack of its stream window: sent, same (the panel pixel already held that colour: wire time spent
// for nothing), churn (the pixel was already written in this frame: erase-then-draw, overlapping fills), erase (erase-replay
// mode), clear (lcd::fill / clear_strip), fill (stream_fill rather than rendered pixels), windows, dead (windows whose every
// pixel was "same"). lcd_census_frame() closes a frame (one tick or one input) and books its net change: the pixels that differ
// from the panel at the previous frame end, the floor any redraw scheme can reach.
void lcd_census_enable(bool on);
bool lcd_census_on();
void lcd_census_label(const char *label);   // must outlive the run (a string literal)
void lcd_census_frame();
void lcd_census_dump(std::FILE *out);       // CENSUS / FRAMES lines (stack offsets into the binary), then clears

// Wire meter (tests/test_ui_redraw.cpp): what the driver put on the wire, frame by frame. A frame is what the caller closes with
// lcd_wire_frame() (one tick, or the ticks of one paint pass). sent: pixels on the wire; same: the panel already showed that
// colour; twice: the pixel had been written earlier in this frame; waste: same or twice; flash: pixels that showed, inside a
// frame, a colour that is neither what they had before it nor what they have after it (a wipe, an erase-then-draw).
struct WireUse {
    unsigned long long sent = 0, same = 0, twice = 0, waste = 0, flash = 0, windows = 0;
};
void lcd_wire_meter(bool on);   // on: forgets the frame in the making
// K2_WIRE_TRACE=1: the wasted pixels by the call stack of their stream window, as TRACE lines for tools/overdraw_where.py
// (its "rewritten" column is the waste here). Prints and clears.
void lcd_wire_trace_dump(const char *label);
WireUse lcd_wire_frame();       // the frame since the last call

// Optional paint timing, off (nullptr) for every test but the world replay (tests/test_world_replay.cpp). When set, the fake
// spends virtual time the way src/drivers/lcd.cpp did before its queue (wire_queue.hpp), an upper bound of what it takes now: runs of kDmaMinPixels or more go out by "DMA" (a fill
// returns with its transfer in flight, the next call waits for it), the idle hook runs on the driver's elapsed-time cadence
// (lcd_timing.hpp ServicePacer, kServiceUs since the last round ended: checked after every call's pixels and while a DMA
// wait spins), and every pixel costs its wire time. The CPU work that produces the pixels (glyph rendering, layout) is not
// on the host clock, so it is charged per call and per streamed pixel. Screenshot sink calls cost nothing (they never touch
// the panel). lcd::pump() runs the idle hook only while timing is on.
struct LcdTiming {
    void (*spend_us)(double us);   // advance the virtual clock (the world serves its own events inside)
    double (*now_us)();
    double px_us;                  // wire time of one pixel in us (the caller's figure: the replay model uses the /8 value 1.0667, the shipped /4 is 0.533)
    double call_us;                // CPU per stream_* call (the driver's own bookkeeping)
    double window_us;              // per stream_begin: CASET / RASET / RAMWR in 8-bit frames
    double px_cpu_us;              // CPU per stream_pixels pixel: rendering the run the call pushes
    // True = serial DMA (stream_pixels waits for its own transfer, stream_begin sends CASET/RASET/RAMWR on entry,
    // stream_end waits for the last fill: pre-ping-pong driver); false = overlapped ping-pong + lazy windows (lcd.cpp).
    bool serial = false;
};
extern const LcdTiming *g_lcd_timing;
using LcdIdleHook = void (*)();
LcdIdleHook lcd_idle_hook();   // what lcd::set_idle_hook() stored (nullptr until the firmware sets one)
