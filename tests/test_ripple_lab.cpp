// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Ripple face over synthetic signals: 5 s of live captures each, then the numbers a drawing change is judged by (pixels and
// windows per capture, the modelled wire time, how far the trace moves between captures, gaps in the line, readout changes).
// K2_DUMP=dir writes one panel per signal and rotation (k2_ripple_<signal>_r<rot>.panel; tools/panel2png.py), and the page's other
// states. Then tests/fixtures/ripple_vectors.txt, the answers the web page (k2scope.js) and the host tools (ripple_scope.py) must
// give too: K2_WRITE_VECTORS=1 writes it again after a deliberate change of a rule.
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <sstream>
#include <string>
#include <vector>

#include "k2/core/ripple.hpp"
#include "k2/drivers/adc.hpp"
#include "k2/drivers/lcd.hpp"
#include "k2/drivers/lcd_timing.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "fake_lcd.h"
#include "test_tier.hpp"
#include "test_util.h"
#include "ui_stubs.h"

namespace {

using namespace k2;

constexpr double kPi = 3.14159265358979323846;
uint32_t g_lfsr = 0x1234567u;
int noise(int span) {   // uniform in -span .. span, the same run every time
    g_lfsr ^= g_lfsr << 13; g_lfsr ^= g_lfsr >> 17; g_lfsr ^= g_lfsr << 5;
    return span ? static_cast<int>(g_lfsr % static_cast<uint32_t>(2 * span + 1)) - span : 0;
}

// Counts around the bias at time t (seconds).
double sine(double t) { return 40 * std::sin(2 * kPi * 100e3 * t); }
double burst(double t) {   // 200 us of 100 kHz every 1 ms on a sagging output: pulse skipping at light load
    const double p = std::fmod(t, 1e-3);
    return p < 200e-6 ? 60 * std::sin(2 * kPi * 100e3 * p) + 40 * p / 200e-6 - 20 : 20 - 40 * (p - 200e-6) / 800e-6;
}
double triangle(double t) { const double p = std::fmod(t * 65e3, 1.0); return 80 * (p < 0.5 ? 4 * p - 1 : 3 - 4 * p); }
double quiet(double) { return 0; }
double clipped(double t) { return 3000 * std::sin(2 * kPi * 3e3 * t); }
double slow(double t) { return 300 * std::sin(2 * kPi * 40 * t); }
double spike(double t) { return 30 * std::sin(2 * kPi * 20e3 * t) + (std::fmod(t, 337e-6) < 1.0e-6 ? 250 : 0); }
double fast(double t) { return 40 * std::sin(2 * kPi * 300e3 * t); }

struct Signal { const char *name; double (*fn)(double); int noise; };
constexpr Signal kSignals[] = {{"sine", sine, 2},       {"burst", burst, 2}, {"triangle", triangle, 2}, {"noise", quiet, 4},
                               {"clipped", clipped, 2}, {"slow", slow, 2},   {"spike", spike, 2},       {"fast", fast, 2}};
const Signal *g_sig = kSignals;
int g_captures = 0;
uint32_t g_ms = 0;   // the page's clock

uint32_t capture(std::span<uint16_t, adc::kRippleSamples> out, uint8_t code) {
    g_captures++;
    const double t = g_ms * 1e-3 + noise(500) * 1e-6;   // within a millisecond the start is random
    const uint32_t period = adc::sample_period_ns(code, adc::kAdcClockHz);
    for (size_t i = 0; i < out.size(); i++) {
        const double v = 2056 + g_sig->fn(t + static_cast<double>(i) * period * 1e-9) + noise(g_sig->noise);
        out[i] = static_cast<uint16_t>(std::clamp(v + 0.5, 0.0, 4095.0));
    }
    out[0] = 1900;   // the mux settling
    return period;
}

bool trace_ink(uint16_t c) { return c != kBg && c != kRule; }

// Rotation 0: the plot is x 18..221, y 46..237 of the panel. The extent of the trace per column.
struct Col { int lo = 999, hi = -1; };
std::array<Col, 204> trace() {
    std::array<Col, 204> t{};
    for (int x = 0; x < 204; x++)
        for (int y = 46; y < 238; y++)
            if (trace_ink(g_panel[y * 240 + x + 18])) { t[x].lo = std::min(t[x].lo, y); t[x].hi = std::max(t[x].hi, y); }
    return t;
}

void dump(const char *name, int rot) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    char p[4096];
    std::snprintf(p, sizeof p, "%s/k2_ripple_%s_r%d.panel", dir, name, rot);
    if (FILE *f = std::fopen(p, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
}

struct Score { double px, win, ms4, ms2, move; int gaps, text; };

Score run(const Signal &s, uint8_t rot) {
    g_sig = &s;
    g_stub = {};
    g_stub.ripple_fn = &capture;
    adc::Reading ar{};
    ar.vref_raw = 1489;
    g_stub.adc = ar;
    g_lfsr = 0x1234567u;
    Ui ui;
    uint32_t t = 1000;
    ui.init(t);
    ui.set_rotation(rot, t);
    ui.goto_page(static_cast<uint8_t>(Page::Ripple), t);
    for (int i = 0; i < 4000; i++) ui.tick(g_ms = ++t);   // 4 s to settle
    Score sc{};
    auto prev = trace();
    std::vector<uint16_t> head(g_panel + 0, g_panel + 45 * 240);
    double moved = 0;
    int frames = 0;
    const int c0 = g_captures;
    const unsigned w0 = g_lcd_windows, p0 = g_lcd_pixels;
    for (int f = 0; f < 100; f++) {   // 5 s, one look per capture period
        for (int i = 0; i < 50; i++) ui.tick(g_ms = ++t);
        if (rot != 0) continue;
        const auto now = trace();
        double d = 0;
        for (int x = 0; x < 204; x++) {
            d += std::abs((now[x].lo + now[x].hi) - (prev[x].lo + prev[x].hi)) / 2.0;
            if (x && now[x].hi >= 0 && now[x - 1].hi >= 0 && (now[x].lo > now[x - 1].hi + 1 || now[x - 1].lo > now[x].hi + 1)) sc.gaps++;
        }
        moved += d / 204; frames++;
        prev = now;
        std::vector<uint16_t> h(g_panel + 0, g_panel + 45 * 240);
        sc.text += h != head;
        head = h;
    }
    const double n = std::max(1, g_captures - c0);
    sc.px = (g_lcd_pixels - p0) / n;
    sc.win = (g_lcd_windows - w0) / n;
    sc.ms4 = lcd::wire_us(static_cast<uint32_t>(sc.px), lcd::SpiDiv::Div4) / 1000.0 + sc.win * 0.012;   // 8 us of window + 2 calls of 2 us (fake_lcd.h)
    sc.ms2 = lcd::wire_us(static_cast<uint32_t>(sc.px), lcd::SpiDiv::Div2) / 1000.0 + sc.win * 0.012;
    sc.move = frames ? moved / frames : 0;
    dump(s.name, rot);
    return sc;
}

// The states beside the live trace, all rotations: held, envelope, a fixed scale the signal leaves, the settings rows.
void other_states() {
    g_stub = {};
    g_stub.ripple_fn = &capture;
    adc::Reading ar{};
    ar.vref_raw = 1489;
    g_stub.adc = ar;
    for (uint8_t rot = 0; rot < rotations(); rot++) {
        g_sig = &kSignals[1];
        Ui ui;
        uint32_t t = 1000;
        ui.init(t);
        ui.set_rotation(rot, t);
        ui.goto_page(static_cast<uint8_t>(Page::Ripple), t);
        const auto settle = [&](int n) { for (int i = 0; i < n; i++) ui.tick(g_ms = ++t); };
        const auto key = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t); settle(60); };
        settle(3000);
        key(Button::Ok, ButtonEvent::Long);
        dump("held", rot);
        key(Button::Ok, ButtonEvent::Long);
        key(Button::Ok);
        for (int row = 0; row < 5; row++) {
            const char *names[] = {"set0", "set1", "set2", "set3", "set4"};
            dump(names[row], rot);
            if (row < 4) key(Button::Plus);
        }
        key(Button::Ok);
        key(Button::Back);
        settle(2000);
        dump("envelope", rot);
        key(Button::Ok);
        for (int i = 0; i < 4; i++) key(Button::Plus);
        key(Button::Ok);
        key(Button::Back);
        g_sig = &kSignals[5];
        settle(200);
        dump("unsettled", rot);
    }
}

// One case per signal: the time base Auto ends on, one capture, everything the rules make of it, as text.
struct Case { std::string name; unsigned tb, period, vref, w, h; std::vector<uint16_t> s; };

std::string answers(const Case &c) {
    static std::array<uint16_t, ripple::kWorkSize> work;
    const ripple::Shot st = ripple::analyze(c.s, c.period, static_cast<uint8_t>(c.tb), ripple::Trigger::Auto, work);
    std::ostringstream o;
    o << "shot " << st.lo << ' ' << st.hi << ' ' << st.mean_q4 << ' ' << st.win_q4 << ' ' << st.start_q4 << ' ' << int{st.trig} << ' ' << st.ms_q4 << ' '
      << st.freq_hz << '\n';
    ripple::Meter m;
    CHECK_COND(m.add(st, st.freq_hz, static_cast<uint16_t>(c.vref), 0));
    StrBuf<16> a, b, f;
    ripple::fmt_vpp(m.out, a); ripple::fmt_vrms(m.out, b); ripple::fmt_freq(m.out, f);
    o << "text " << a.c_str() << '|' << b.c_str() << '|' << f.c_str() << '\n';
    const int32_t peak = ripple::counts_to_mv(std::max(st.hi * 16 - st.mean_q4, st.mean_q4 - st.lo * 16), static_cast<uint16_t>(c.vref));
    const uint16_t div = ripple::auto_mv_per_div(0, peak, false);
    o << "auto " << peak << ' ' << div << ' ' << int{ripple::resolve_auto_timebase(static_cast<uint8_t>(c.tb), st.freq_hz)} << '\n';
    std::vector<ripple::ColSpan> cols(c.w);
    ripple::project(c.s, st, ripple::Scale(st.mean_q4, div, static_cast<uint16_t>(c.vref), static_cast<uint8_t>(c.h)), cols);
    o << "cols";
    for (const ripple::ColSpan &p : cols) o << ' ' << int{p.lo} << '-' << int{p.hi};
    o << '\n';
    return o.str();
}

void vectors() {
    const char *path = "tests/fixtures/ripple_vectors.txt";
    if (std::getenv("K2_WRITE_VECTORS")) {
        constexpr unsigned tbs[] = {0, 0, 0, 1, 4, 6, 1, 0};
        std::ofstream f(path);
        f << "# The Ripple scope's shared answers, written by tests/test_ripple_lab.cpp (K2_WRITE_VECTORS=1) from synthetic signals and checked by it,\n"
             "# tests/test_k2scope.mjs and tests/test_ripple_scope.py. case: name, time base, sample period ns, VREFINT counts, plot w, h. s: the samples.\n"
             "# shot: lo hi mean/16 window/16 start/16 trigger mean-square/16 Hz. auto: peak mV, mV/div, time base. cols: top-bottom row per column.\n";
        g_lfsr = 0x7654321u;
        for (unsigned i = 0; i < std::size(kSignals); i++) {
            g_sig = &kSignals[i];
            g_ms = 100 + i;
            Case c{kSignals[i].name, tbs[i], 0, i == 4 ? 0 : 1489 + 7 * i, i & 1 ? 236u : 204u, i & 1 ? 160u : 192u, {}};
            std::array<uint16_t, adc::kRippleSamples> buf;
            c.period = capture(buf, ripple::kTimebases[c.tb].sample_code);
            c.s.assign(buf.begin(), buf.end());
            f << "case " << c.name << ' ' << c.tb << ' ' << c.period << ' ' << c.vref << ' ' << c.w << ' ' << c.h << "\ns";
            for (const uint16_t v : c.s) f << ' ' << v;
            f << '\n' << answers(c);
        }
    }
    std::ifstream f(path);
    std::string line, want;
    Case c;
    int n = 0;
    const auto check = [&] { if (!want.empty()) { CHECK_STR(answers(c).c_str(), want.c_str()); n++; } want.clear(); };
    while (std::getline(f, line)) {
        std::istringstream in(line);
        std::string key;
        in >> key;
        if (key == "#") continue;
        if (key == "case") { check(); c.s.clear(); in >> c.name >> c.tb >> c.period >> c.vref >> c.w >> c.h; }
        else if (key == "s") { for (unsigned v; in >> v;) c.s.push_back(static_cast<uint16_t>(v)); }
        else want += line + '\n';
    }
    check();
    CHECK_EQ(n, static_cast<int>(std::size(kSignals)));
}

}  // namespace

int main() {
    std::printf("per capture: px, windows, modelled ms at /4 and /2 | trace moves px/column, line gaps, header changes in 5 s\n");
    for (const Signal &s : kSignals) {
        const Score a = run(s, 0);
        std::printf("  %-9s %6.0f px %5.0f win %5.1f / %5.1f ms | move %5.2f gaps %4d header %3d\n", s.name, a.px, a.win, a.ms4, a.ms2,
                    a.move, a.gaps, a.text);
        CHECK_EQ(a.gaps, 0);
        CHECK_COND(a.text <= 11);              // digits: twice a second at most
        CHECK_COND(a.px < 14000 && a.ms2 < 8.0);
        for (uint8_t rot = 1; rot < rotations(); rot++) run(s, rot);
    }
    other_states();
    vectors();
    return test_report("test_ripple_lab");
}
