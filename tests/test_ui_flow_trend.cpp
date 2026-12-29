// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Flow face (Home) draws a patient-monitor trend behind the digits of every quantity field. The user took the pre-Fieldbook
// look back (2026-11-13: "older graphs looked better"): a black field, the quantity's own colour for its digits, a dark tint
// column under a brighter 1 px level line (kVoltT/kVoltL, kAmpT/kAmpL, kWattT/kWattL), and for a stale (LAST) field a grey
// tint with a faint line. This test renders the face with realistic live data (a 20 V 3 A charge with ripple, a 5 V to 20 V
// ramp, a 5 V idle, a LAST snapshot) and pins that look on the panel:
//  - the line and tint colours of all three quantities are drawn on a black ground, and none of them when idle;
//  - the LAST field draws neither a live line nor a live tint;
//  - the digits stay readable over the tint (WCAG 2.x relative luminance, at least 4.5:1).
// K2_DUMP=dir also writes every render as k2_flow_<scenario>.panel (tools/panel2png.py).
#include "test_tier.hpp"
#include "test_util.h"
#include "fake_lcd.h"
#include "k2/drivers/lcd.hpp"
#include "ui_stubs.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/pd/pd_source.hpp"
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>
#include <new>

using namespace k2;
namespace hm = k2::home;

// ---- WCAG ----------------------------------------------------------------------------------------
static double channel(int c8) {
    const double c = c8 / 255.0;
    return c <= 0.03928 ? c / 12.92 : std::pow((c + 0.055) / 1.055, 2.4);
}
static double luminance(uint16_t v) {
    const int r = ((v >> 11) & 31) * 255 / 31, g = ((v >> 5) & 63) * 255 / 63, b = (v & 31) * 255 / 31;
    return 0.2126 * channel(r) + 0.7152 * channel(g) + 0.0722 * channel(b);
}
static double ratio(uint16_t a, uint16_t b) {
    double la = luminance(a), lb = luminance(b);
    if (la < lb) { const double t = la; la = lb; lb = t; }
    return (la + 0.05) / (lb + 0.05);
}

// ---- driving the face ----------------------------------------------------------------------------
static uint32_t g_t = 100000;
static Ui *g_ui = nullptr;

static Ui &fresh_ui(uint8_t rot = 0) {
    static Ui ui;
    ui.~Ui();
    new (&ui) Ui;
    g_stub = StubState();
    g_stub.ms = 10000;
    ui.init(g_stub.ms);
    ui.set_rotation(rot, g_t);
    ui.goto_page(static_cast<uint8_t>(Page::Home), g_t);
    g_ui = &ui;
    return ui;
}

// A 20 V PD contract (the 100 W source of the other Home tests): 20 V 5 A 100 W is the scale of the trends.
static uint32_t g_rx = 0;
static void live(int mv, int ma) {
    g_stub.caps = {};
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 3; g_stub.caps.spec_rev = 2;
    g_stub.caps.rx_count = ++g_rx;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 5000, 5000, 3000, 0, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 9000, 9000, 3000, 0, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 20000, 20000, 5000, 0, 100000};
    g_stub.contract = {};
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 3;
    g_stub.contract.mv = 20000; g_stub.contract.op_ma = 5000; g_stub.contract.max_ma = 5000;
    g_stub.pm = {};
    g_stub.pm.vbus_mv = mv;
    g_stub.pm.current_ma = ma;
    g_stub.pm.power_mw = static_cast<int32_t>(static_cast<int64_t>(mv) * ma / 1000);
    g_stub.pm.flow = power::Flow::Forward;
    g_stub.em.valid = true; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 100; g_stub.em.max_voltage_v = 20;
    adc::Reading r;
    r.dp_mv = 600; r.dm_mv = 580; r.cc1_mv = 1620; r.cc2_mv = 70; r.vref_raw = 1489; r.vdd_mv = 3300;
    r.mcu = {312, true, false};
    g_stub.adc = r;
    g_stub.cc = 1;
    g_stub.fc = fastcharge::Protocol::Pd;
}

static uint32_t g_rng = 12345;
static int noise(int amp) {   // deterministic, roughly triangular
    g_rng = g_rng * 1664525u + 1013904223u;
    const int a = static_cast<int>((g_rng >> 16) & 0xFF), b = static_cast<int>((g_rng >> 8) & 0xFF);
    return (a + b - 255) * amp / 255;
}

enum class Scene { Charge, Ramp, Idle5 };

// One frame of the scene (frame f, 100 ms apart).
static void feed(Scene s, int f) {
    switch (s) {
    case Scene::Charge: {   // 20 V 3 A with a slow ripple on both rails and a step in the current half way
        const double ph = f * 0.35;
        const int mv = 20000 + static_cast<int>(60 * std::sin(ph)) + noise(25);
        const int base = f < 70 ? 3000 : 2200;
        const int ma = base + static_cast<int>(140 * std::sin(ph * 0.8)) + noise(60);
        live(mv, ma);
        break;
    }
    case Scene::Ramp: {     // a PPS ramp 5 V to 20 V while the current builds
        const int k = f < 150 ? f : 150;
        const int mv = 5000 + k * 100;
        const int ma = 400 + k * 17 + noise(30);
        live(mv, ma);
        break;
    }
    case Scene::Idle5:      // 5 V standby: a trickle with a few mA of noise
        live(5050 + noise(12), 120 + noise(15));
        break;
    }
}

// A changing value keeps a paint in flight across ticks under the paint budget, so a sample taken at a tick boundary can read a
// cell part-way through its update; finish the pending paint at the same instant before reading the panel.
static void settle() {
    for (int i = 0; i < 64 && g_ui->painting(); ++i) g_ui->tick(g_t);
    CHECK_EQ(int(g_ui->painting()), 0);
}

static void dump(const char *scene) {
    settle();
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_flow_%s.panel", dir, scene);
    if (FILE *f = std::fopen(p, "wb")) {
        std::fwrite(g_panel, 2, 240 * 240, f);
        std::fclose(f);
    }
}

static void run(Ui &ui, Scene s, int frames, int from = 0) {
    for (int i = 0; i < frames; i++) {
        feed(s, from + i);
        g_t += 100;
        ui.tick(g_t);
    }
}

static void unplug() {
    g_stub.pm = {};
    g_stub.contract = {}; g_stub.em = {}; g_stub.caps = {};
    g_stub.fc = fastcharge::Protocol::NoInput;
}

#define CHECK_TRUE(c) CHECK_EQ(int(!!(c)), 1)

static int count_px(uint16_t colour) {
    int n = 0;
    for (int i = 0; i < 240 * 240; i++) n += g_panel[i] == colour;
    return n;
}

// The palette's own pairs: the digits of a quantity over its tint column.
static void check_palette() {
    struct Pair { const char *name; uint16_t digits, tint, line; };
    const Pair pairs[] = {{"V", kVolt, kVoltT, kVoltL}, {"A", kAmp, kAmpT, kAmpL}, {"W", kWatt, kWattT, kWattL}};
    for (const Pair &p : pairs) {
        const double dt = ratio(p.digits, p.tint), dg = ratio(p.digits, kBg), lg = ratio(p.line, kBg);
        std::printf("[trend] %s digits/tint %.2f digits/ground %.2f line/ground %.2f\n", p.name, dt, dg, lg);
        CHECK_TRUE(dt >= 4.5);   // the numerals stay readable over their own tint
        CHECK_TRUE(dg >= 4.5);
        CHECK_TRUE(lg > 1.5);    // the line is a visible step above the ground (the old look: a dim shade, not a second colour)
    }
    CHECK_EQ(kBg, 0x0000);       // black ground
}

// ---- a continuously changing value lands ------------------------------------------------------
// Ramp, one paint pass per 100 ms frame (no settle, no extra passes: the scarcest schedule). Until 2026-11-28 the hero's head
// line (Max/Peak, 220 x 19 px) changed on every frame and took the pass, the digits came last and were never reached: the hero
// kept the frame-2 value (2.090 W at 56.7 W) and painting() never went false. Now:
//  - painting() drains within kMaxBusy frames, over and over;
//  - the hero digits on the panel read a value the meter had at most kMaxLag frames before (4 readings a second + kMaxBusy;
//    rotations 0 and 1, where the test knows where the digits land);
//  - with the feed held (half way and at the top), the panel drains and equals a whole render of the same instant (the
//    partial repaints are exact), in all four rotations.
namespace {
constexpr int kRampFrames = 150, kMaxBusy = 6, kMaxLag = 3 + kMaxBusy;
uint16_t g_oracle[240 * 240];
unsigned g_ox0, g_oy0, g_ox1, g_oy1, g_ox, g_oy;
void o_begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) { g_ox0 = g_ox = x0; g_oy0 = g_oy = y0; g_ox1 = x1; g_oy1 = y1; }
void o_put(uint16_t c) {
    if (g_ox < 240 && g_oy < 240) g_oracle[g_oy * 240 + g_ox] = c;
    if (++g_ox > g_ox1) { g_ox = g_ox0; if (++g_oy > g_oy1) g_oy = g_oy0; }
}
void o_pixels(const uint16_t *px, uint32_t n) { for (uint32_t i = 0; i < n; i++) o_put(px[i]); }
void o_fill(uint16_t c, uint32_t n) { for (uint32_t i = 0; i < n; i++) o_put(c); }
const lcd::Sink kOracle = {o_begin, o_pixels, o_fill};

// The page rendered whole at this instant into g_oracle. No capture_begin(): its sample() is a second reading of the instant.
void render_whole(Ui &ui) {
    ui.capture_state_begin();
    lcd::set_sink(&kOracle);
    ui.render_for_capture(g_t);
    lcd::set_sink(nullptr);
    ui.capture_state_end();
}

// The hero digits' solid ink, what they read: Home's logical 224 x 240 box x 38..168, y 18..55 (the 48 px digits at x 43, rows
// 21..50; the arrow is green, the unit W starts at x 169, the bar at y 63), on the panel: rotation 0 as is, rotation 1 under
// the strip (y + 16) and stretched to 240 x 224.
int g_ink_px = 0;
uint32_t hero_ink(uint8_t rot, const uint16_t *img) {
    const bool land = rot & 1;
    const int x0 = land ? 38 * 240 / 224 : 38, x1 = land ? 168 * 240 / 224 : 168;
    const int y0 = land ? 16 + 18 * 224 / 240 : 18, y1 = land ? 16 + 55 * 224 / 240 : 55;
    uint32_t h = 2166136261u;
    g_ink_px = 0;
    for (int y = y0; y <= y1; y++)
        for (int x = x0; x <= x1; x++) {
            const bool ink = img[y * 240 + x] == kWatt;
            g_ink_px += ink;
            h = (h ^ static_cast<uint32_t>(ink)) * 16777619u;
        }
    return h;
}

Ui &ramp_start(uint8_t rot) {
    g_t = 500000;
    g_rng = 777;
    g_rx = 0;
    return fresh_ui(rot);
}
void ramp_frame(Ui &ui, int f) {
    feed(Scene::Ramp, f);
    g_t += 100;
    ui.tick(g_t);
}

// Holds the feed: within kMaxLag frames the panel drains and equals a whole render of the same instant.
void check_held(Ui &ui, uint8_t rot, int at) {
    int held = 0;
    while (held < kMaxLag && (held < 4 || ui.painting())) { g_t += 100; ui.tick(g_t); held++; }
    CHECK_EQ(int(ui.painting()), 0);
    static uint16_t shot[240 * 240];
    std::memcpy(shot, g_panel, sizeof shot);
    render_whole(ui);
    int diff = 0, x0 = 240, y0 = 240, x1 = -1, y1 = -1;
    for (int i = 0; i < 240 * 240; i++)
        if (shot[i] != g_oracle[i]) {
            diff++;
            x0 = std::min(x0, i % 240); x1 = std::max(x1, i % 240);
            y0 = std::min(y0, i / 240); y1 = std::max(y1, i / 240);
        }
    std::printf("[ramp] rot %u frame %d held %d frames: %d px differ from a whole render (x %d..%d y %d..%d)\n", rot, at, held, diff,
                x0, x1, y0, y1);
    CHECK_EQ(diff, 0);
}

void check_ramp_lands(uint8_t rot) {
    bool busy[kRampFrames] = {};
    uint32_t shown[kRampFrames] = {}, live[kRampFrames] = {};
    if (rot < 2) {   // what a whole render reads at every frame (it resets the 4 Hz filter: the meter's reading of the instant)
        Ui &ui = ramp_start(rot);
        for (int f = 0; f < kRampFrames; f++) { ramp_frame(ui, f); render_whole(ui); live[f] = hero_ink(rot, g_oracle); }
        CHECK_TRUE(g_ink_px > 400);   // the box holds the digits
    }
    Ui &ui = ramp_start(rot);
    for (int f = 0; f < kRampFrames; f++) {
        ramp_frame(ui, f);
        busy[f] = ui.painting();
        shown[f] = hero_ink(rot, g_panel);
    }
    if (const char *dir = std::getenv("K2_DUMP")) {   // the live panel at the top of the ramp, not settled
        char p[4096];
        std::snprintf(p, sizeof p, "%s/k2_flow_ramp_live_r%u.panel", dir, rot);
        if (FILE *fp = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, fp); std::fclose(fp); }
    }
    int run = 0, worst = 0, idle = 0, first = -1, lag = rot < 2 ? 0 : -1;   // -1: not measured
    for (int f = 0; f < kRampFrames; f++) {
        run = busy[f] ? run + 1 : 0;
        if (!busy[f] && first < 0) first = f;   // the first whole-page paint is done
        if (first >= 0) worst = std::max(worst, run);
        idle += !busy[f];
        if (first < 0 || rot >= 2) continue;
        int j = f;
        while (j >= 0 && live[j] != shown[f]) j--;
        lag = std::max(lag, j < 0 ? f + 1 : f - j);
    }
    std::printf("[ramp] rot %u: first drained at frame %d, then on %d of %d frames, longest busy run %d frames, hero lag %d frames\n",
                rot, first, idle, kRampFrames, worst, lag);
    CHECK_TRUE(first >= 0 && first < 30);
    CHECK_TRUE(worst <= kMaxBusy);
    CHECK_TRUE(lag <= kMaxLag);
    check_held(ui, rot, kRampFrames - 1);   // the top of the ramp
    Ui &mid = ramp_start(rot);               // and half way up
    for (int f = 0; f < kRampFrames / 2; f++) ramp_frame(mid, f);
    check_held(mid, rot, kRampFrames / 2 - 1);
    if (rot < 2) {   // a falling fill and peak too: the Charge current steps down at frame 70
        Ui &ch = ramp_start(rot);
        for (int f = 0; f < 100; f++) { feed(Scene::Charge, f); g_t += 100; ch.tick(g_t); }
        check_held(ch, rot, 99);
    }
}
}  // namespace

int main() {
    check_palette();
    for (uint8_t rot = 0; rot < rotations(); rot++) check_ramp_lands(rot);
    {
        Ui &ui = fresh_ui();
        run(ui, Scene::Charge, 150);
        dump("charge");
        // the three trends are on the panel: the line of each quantity and its tint column under it
        for (uint16_t c : {kVoltL, kAmpL, kWattL}) CHECK_TRUE(count_px(c) > 40);
        for (uint16_t c : {kVoltT, kAmpT, kWattT}) CHECK_TRUE(count_px(c) > 400);
        unplug();
        g_stub.pm.vbus_mv = 0;
        for (int i = 0; i < 20; i++) { g_t += 100; ui.tick(g_t); }
        dump("last");
        // LAST: the trend keeps its shape in grey, never in the quantities' colours
        for (uint16_t c : {kVoltL, kAmpL, kWattL}) CHECK_EQ(count_px(c), 0);
        for (uint16_t c : {kVoltT, kAmpT, kWattT}) CHECK_EQ(count_px(c), 0);
        CHECK_TRUE(count_px(kPanelBg) > 400);   // the stale tint
    }
    { Ui &ui = fresh_ui(); run(ui, Scene::Ramp, 150); dump("ramp"); for (uint16_t c : {kVoltL, kAmpL, kWattL}) CHECK_TRUE(count_px(c) > 40); }
    { Ui &ui = fresh_ui(); run(ui, Scene::Idle5, 150); dump("idle5"); for (uint16_t c : {kVoltL, kAmpL, kWattL}) CHECK_TRUE(count_px(c) > 40); }
    {   // no source: no trend, nothing drawn in the live shades
        Ui &ui = fresh_ui();
        unplug();
        g_stub.pm.vbus_mv = 0;
        for (int i = 0; i < 40; i++) { g_t += 100; ui.tick(g_t); }
        dump("idle");
        for (uint16_t c : {kVoltL, kAmpL, kWattL, kVoltT, kAmpT, kWattT}) CHECK_EQ(count_px(c), 0);
    }
    return test_report("test_ui_flow_trend");
}
