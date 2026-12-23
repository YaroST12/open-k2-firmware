// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// ST7789V 240x240 IPS panel on SPI3 (8-bit, 1-line TX only, no read-back).
// Colours are RGB565. Drawing is done in "streams": open a window, push pixels, close.
#pragma once
#include <cstdint>
#include <span>

namespace k2::lcd {

inline constexpr std::uint16_t kWidth = 240, kHeight = 240;

// Clocks, pins, SPI3, panel reset and the ST7789 power-up sequence; backlight on.
// Takes ~0.3 s of busy waiting (reset 15 + 120 ms, sleep-out 120 ms, display-on 20 ms).
void init();

// Display off, sleep in, backlight off: the panel as a power cycle leaves it, before a reset.
// The driver is unusable until init() runs again.
void park();

// Backlight brightness in percent, 0..100 (more is 100): PB7 is a 24 kHz PWM output of TMR4 channel 2 (inferred from the
// STM32F1-family pin map, to be confirmed by a measurement), linear in duty. init() starts it at 100. While the panel is
// asleep or waking (panel_sleep) the call is dropped and the backlight stays off; after the wake completes the caller
// repaints and then calls set_brightness again.
void set_brightness(std::uint8_t pct);
// The level the backlight PWM carries now: 0 while the panel sleeps or wakes, whatever was last asked for.
std::uint8_t brightness();

// Backlight on or off: set_brightness(100) / set_brightness(0). The panel keeps its content; the loop probe
// (k2/loopprobe/loop_probe_hw.hpp) steps the K2's own draw with it.
void set_backlight(bool on);

// Panel sleep without a reset. panel_sleep(true) darkens the backlight, then sends Display Off and Sleep In (the panel
// keeps its settings and, being in sleep, draws almost nothing). panel_sleep(false) starts the wake: Sleep Out, 120 ms,
// Display On, spread over panel_poll() calls (the main loop pass) so nothing blocks; Sleep In and Sleep Out keep 120 ms
// apart. panel_awake() is true once Display On went out (also before any sleep): paint then, and only then raise the
// backlight with set_brightness. Nothing may be drawn while the panel is not awake.
void panel_sleep(bool sleep);
void panel_poll();
bool panel_awake();

// ST7789 rotation 0..3 (MADCTL 0x00/0x60/0xC0/0xA0). The 240x240 panel sits in a 240x320
// RAM, so the flipped modes shift the window origin by 80; only rotation 0 is verified.
void set_rotation(std::uint8_t rotation);

void fill(std::uint16_t color);
// Clear one horizontal strip [y .. y+h-1] across the full panel width. Like fill(), excluded from test overdraw metering.
void clear_strip(std::uint16_t y, std::uint16_t h, std::uint16_t color);
void fill_rect(std::uint16_t x, std::uint16_t y, std::uint16_t w, std::uint16_t h, std::uint16_t color);

// Streamed write into the window (x0,y0)-(x1,y1) inclusive. usb::service() and the idle hook run once 1 ms has passed
// since their last round (lcd_timing.hpp kServiceUs, elapsed time across windows, checked after every call's pixels and
// inside DMA waits), so that a paint cannot starve the USB stack or PD. The calls copy into a queue (wire_queue.hpp: up to 1024
// pixels, 32 windows and runs, 4096 px of fills) that goes out by DMA (SPI3 TX) while the caller works on: they wait only when
// it is full, and the caller's buffer is free on return.
// -DK2_LCD_DMA=0 builds the polled-only driver.
void stream_begin(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1);
void stream_pixels(std::span<const std::uint16_t> px);
void stream_fill(std::uint16_t color, std::uint32_t count);
void stream_end();
// Keeps the queue behind the stream calls moving when none of them runs: the main loop calls it between two passes and does not
// sleep while it returns true (pixels are left).
bool advance();
// Waits until everything streamed so far is on the panel and the frame is closed (CS high). Nothing needs it for
// correctness (every command closes the frame first); it is for timing a paint to its last pixel.
void flush();

// Divert the stream_* calls (every fill, rect and text goes through them) to a sink instead of
// the panel, e.g. a RAM strip for screenshots. nullptr restores the panel. The sink is a plain
// function table so the capture code stays free of driver headers.
struct Sink {
    void (*begin)(std::uint16_t x0, std::uint16_t y0, std::uint16_t x1, std::uint16_t y1);
    void (*pixels)(const std::uint16_t* px, std::uint32_t count);
    void (*fill)(std::uint16_t color, std::uint32_t count);
    // Optional: the screen rows first..last (inclusive) the sink keeps; it discards every pixel outside them. A sink with
    // a band lets the drawing code skip work that would be thrown away (a strip capture re-renders the screen 60 times).
    // nullptr: the sink keeps every row, nothing may be skipped.
    void (*band)(std::uint16_t* first, std::uint16_t* last) = nullptr;
};
void set_sink(const Sink* sink);
const Sink* get_sink();

// The band of the active sink; false when there is none (no sink, or a sink without a band hook).
bool sink_band(std::uint16_t& first, std::uint16_t& last);

// Clips the rows y..y+h-1 to the active sink's band. False: nothing of them lands in the band, draw nothing.
// True: y and h now cover only rows the sink keeps (unchanged when there is no band).
inline bool clip_to_band(std::uint16_t& y, std::uint16_t& h) {
    std::uint16_t first = 0, last = 0;
    if (!sink_band(first, last)) return true;
    const unsigned bottom = static_cast<unsigned>(y) + h - 1;   // h >= 1
    if (bottom < first || y > last) return false;
    const unsigned top = y < first ? first : y;
    const unsigned end = bottom > last ? last : bottom;
    y = static_cast<std::uint16_t>(top);
    h = static_cast<std::uint16_t>(end - top + 1);
    return true;
}

// Erase mode: every pixel streamed to the panel becomes kBg (black), whatever the caller drew.
// Replaying a page's draw_static()+update() in erase mode wipes exactly that page's ink, so a
// page switch repaints only the outgoing and incoming ink instead of the whole screen. Capture
// sinks are not affected. Only meaningful with no sink attached.
void set_erase(bool erase);
bool get_erase();

// State of the SPI3 TX DMA path, for the remote `debug lcd` query (the boot-time "[LCD] DMA ok" log line is
// gone before a host attaches). `enabled` is the build option, `ok` goes false for good after a stalled
// transfer; `transfers` counts completed DMA transfers (pieces of up to 65535 units) since boot and
// `stalls` the abandoned ones.
struct DmaInfo {
    bool enabled = false, ok = false;
    std::uint32_t transfers = 0, stalls = 0;
};
DmaInfo dma_info();

// SPI3 clock divider (lab switch): /4 = 30 MHz at every boot, /8 = 15 MHz after `lcd spi 8`, /2 = 60 MHz after
// `lcd spi 2` (near the ST7789 write-clock limit, a visual check by the user only). RAM only, never persisted.
// set_spi_div() waits for the wire to go idle, reprograms SPI3 (SPE off while BR changes) and returns true; it returns
// false and changes nothing for anything but 2, 4 and 8, or while a pixel stream is open. The caller forces a full redraw
// afterwards (a clock the board cannot carry shows as garbage on the panel). The stream service intervals follow it.
bool set_spi_div(unsigned divider);
// Ends the open pixel frame and waits for SPI3 to go idle: call it before the core clock changes (crm::set_hclk_div).
void finish();
unsigned spi_div();

// Called (after usb::service) once per kServiceUs of a paint, so time-critical work, such as answering PD messages,
// keeps running while a page draws. Never nested: an lcd call made from inside the hook does not run it again.
// nullptr disables it.
void set_idle_hook(void (*hook)());

// One round of the same service work outside a stream (usb::service() and the idle hook), for a long computation that
// must not starve USB and the PD engine (the QR encoder of a large symbol polls it between its mask candidates).
void pump();

}  // namespace k2::lcd
