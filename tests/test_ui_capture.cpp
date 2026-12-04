// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Drives the real Ui page-draw code and the real capture_screen() through host stand-ins for the
// drivers, and checks that the streamed screenshot equals a direct render to the panel.
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/core/held.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_style.hpp"
#include "ui_nav.h"
#include "ui_walk.h"
#include "k2/ui/capture.hpp"
#include "k2/ui/text.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/chargertest/card_tone.hpp"
#include "card_fixtures.h"
#include "k2/core/remote_proto.hpp"
#include "k2/ui/rle565.hpp"
#include <memory>
#include <vector>
#include <cstdio>
#include <cstdlib>
#include <algorithm>
#include <cstring>

using namespace k2;
constexpr int kOx = kOppRailThickness;

static void setup_stubs() {
    k2::usb::stats.log_sent = 1007;                    // counters wider than a digit boundary away from a carry
    g_stub.pm = {};
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 3; g_stub.caps.spec_rev = 3; g_stub.caps.active_cc = 1;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 0, 3300, 11000, 5000, 55000};
    g_stub.em.valid = 1; g_stub.em.max_voltage_v = 50; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 240;
    g_stub.em.speed_str = "USB4 (40G)"; g_stub.em.vendor_str = "Apple"; g_stub.em.vid = 0x05AC;
}

struct Shot { std::vector<uint16_t> px; int strips_done = 0; size_t rle = 0; bool ok = false; };

// Decodes the stream frames queued by capture_screen().
static Shot decode_reports(uint8_t seq, int strip_rows = kScreenStripRows) {
    Shot s; s.px.assign(240 * 240, 0xDEAD);
    const int num_strips = 240 / strip_rows;
    const size_t per_strip = static_cast<size_t>(240) * static_cast<size_t>(strip_rows);
    std::vector<uint8_t> buf[240];
    for (auto &r : g_stub.reports) {
        if (r[0] != 0xA6 || r[1] != 0x4B || r[2] != remote::kCmdScreenData || r[3] != seq) continue;
        const int len = r[5], strip = r[6], flags = r[7];
        if (flags & remote::kShotFlagAbort || strip >= num_strips) return s;
        buf[strip].insert(buf[strip].end(), r.begin() + 8, r.begin() + 6 + len);
        s.rle += len - 2;
        if (flags & remote::kShotFlagLast) {
            size_t n = 0;
            if (!rle565_decode(buf[strip].data(), buf[strip].size(), &s.px[strip * per_strip], per_strip, n) || n != per_strip) return s;
            s.strips_done++;
        }
    }
    s.ok = s.strips_done == num_strips;
    return s;
}

static int distinct(const uint16_t *p, size_t n) {
    std::vector<uint16_t> v(p, p + n);
    std::sort(v.begin(), v.end());
    return static_cast<int>(std::unique(v.begin(), v.end()) - v.begin());
}

static void dump_ppm(const char *path, const uint16_t *px) {
    const char *dir = std::getenv("K2_DUMP");
    if (!dir) return;
    const char *base = std::strrchr(path, '/');
    char output[256];
    std::snprintf(output, sizeof output, "%s/%s", dir, base ? base + 1 : path);
    FILE *f = fopen(output, "wb");
    if (!f) return;
    fprintf(f, "P6\n240 240\n255\n");
    for (int i = 0; i < 240 * 240; i++) {
        const uint16_t v = px[i];
        const uint8_t c[3] = {static_cast<uint8_t>(((v >> 11) & 31) << 3), static_cast<uint8_t>(((v >> 5) & 63) << 2),
                              static_cast<uint8_t>((v & 31) << 3)};
        fwrite(c, 1, 3, f);
    }
    fclose(f);
}


// ---- Black Box scenarios: real pdtrace recorder fed with synthetic traffic -----------------------
namespace bb {
static bool g_first = true;
constexpr uint16_t kSrcRole = 1u << 8;
static void msg(uint16_t hdr, std::initializer_list<uint32_t> objs = {}, uint8_t token = 0xE0) {
    std::vector<uint8_t> p;
    for (uint32_t o : objs) for (int i = 0; i < 4; i++) p.push_back(uint8_t(o >> (8 * i)));
    p.insert(p.end(), 4, 0);                                   // CRC
    pdtrace::rx(token, hdr, p);
}
static void src_caps67() {          // 5V 9V 12V 15V 20V3.35A, PPS 11V 3A and 21V 3A
    msg(0x7001 | kSrcRole, {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x0006414F,
                            0xC0000000u | 110u << 17 | 33u << 8 | 60u, 0xC0000000u | 210u << 17 | 33u << 8 | 60u});
}
static void src_caps15() { msg(0x1001 | kSrcRole, {0x0001912C}); }
static void identity(unsigned vid, unsigned pid) {
    msg(0x4F | kSrcRole | 4u << 12, {0xFF00A041, vid, 0, pid << 16});
}
static bool g_link = false;         // capture() also sniffs a USB4 + TBT3 + DP link and an e-marker
static void link_traffic() {
    constexpr uint32_t kSt = 1u << 15 | 1u << 8, kAck = 1u << 6;
    msg(0x1008 | kSrcRole, {2u << 28 | 3u << 21 | 1u << 19 | 3u << 17});               // Enter_USB: USB4 Gen3
    msg(0x200F | kSrcRole, {0x8087u << 16 | kSt | 4u, 3u << 16 | 1u << 24});            // TBT3 Enter Mode REQ
    msg(0x100F, {0x8087u << 16 | kSt | kAck | 4u});
    msg(0x200F | kSrcRole, {0xFF01u << 16 | kSt | 4u});                                // DP Enter Mode
    msg(0x100F, {0xFF01u << 16 | kSt | kAck | 4u});
    msg(0x200F | kSrcRole, {0xFF01u << 16 | kSt | 17u, 1u << 10 | 2u});                // DP Configure, pin C
    msg(0x100F, {0xFF01u << 16 | kSt | kAck | 17u});
    msg(0x500F, {0xFF00u << 16 | kSt | kAck | 1u, 3u << 27 | 0x2109, 0, 0, 3u | 2u << 5}, 0xC0);   // e-marker
    msg(0x400F, {0xFF00u << 16 | kSt | kAck | 1u, 1u << 31 | 1u << 30 | 0x05AC, 0, 0x1234u << 16}); // partner
}
// One capture: some traffic, then the trigger, then the post-trigger tail. `at` is the trigger time.
static void capture(pdtrace::Trigger t, uint32_t at, bool caps67, int vid, int pid) {
    g_stub.ms = at - 300;
    if (vid >= 0) identity(unsigned(vid), unsigned(pid));
    if (g_link) link_traffic();
    if (caps67) src_caps67(); else src_caps15();
    pdtrace::vbus_sample(g_first ? 5000 : 9000, 0);     // later captures start at 9 V: no VBUS-dip trigger
    g_first = false;
    g_stub.ms += 100;
    msg(0x1282, {0x13042BC8});          // Request
    msg(0x0003, {});                    // Accept
    g_stub.ms += 100;
    pdtrace::vbus_sample(9000, 500);
    msg(0x0006, {});                    // PS_RDY
    g_stub.ms = at;
    if (t == pdtrace::Trigger::Contract) pdtrace::sink(4, 0, false, false, uint8_t(1 + (at / 1000) % 5));
    else if (t == pdtrace::Trigger::HardReset) pdtrace::reset(pdtrace::ResetKind::HardRx);
    else pdtrace::cc(pdtrace::CcEvent::Detach, 1, 0);
    g_stub.ms = at + 600;
    msg(0x0006, {});                    // closes the post-trigger window
    pdtrace::vbus_sample(9000, 500);
}
static void fresh() { pdtrace::init(); pdtrace::clear_captures(); g_first = true; }
}  // namespace bb

static void open_blackbox(Ui &ui, uint32_t t) {
    ui.goto_page(static_cast<uint8_t>(Page::Lines), t);
    ui.push_menu(Menu::BlackBox, t + 10);
    ui.tick(t + 20);
    ui.tick(t + 400);                                  // the readout settles over two samples
}
static void close_blackbox(Ui &ui, uint32_t t) {
    while (ui.menu_depth()) ui.on_button(Button::Back, ButtonEvent::Short, t);
}

static void test_screen(Ui &ui, const char *name, uint32_t now_ms);
// A screen that shows the same content must not touch the LCD: ticks seconds apart add no windows.
static void check_steady(Ui &ui, const char *what, uint32_t t) {
    ui.tick(t);
    const unsigned w0 = g_lcd_windows;
    for (int i = 1; i <= 4; i++) { g_stub.ms += 1500; ui.tick(t + 1500u * i); }
    printf("%s: %u LCD windows over 6 s\n", what, g_lcd_windows - w0);
    CHECK_EQ(g_lcd_windows - w0, 0u);
}
static Ui *g_ui_for_hook = nullptr;   // the scan hook of the stub captures through it

static k2::pd::Contract pd_request(int pos, int mv, int ma) {
    k2::pd::Contract c;
    c.valid = true; c.ready = true; c.pos = uint8_t(pos); c.mv = uint16_t(mv); c.op_ma = uint16_t(ma); c.max_ma = uint16_t(ma);
    return c;
}

// Counts pixels of exactly the given colours inside a rectangle.
static int count_colours(int x0, int y0, int x1, int y1, std::initializer_list<uint16_t> cols) {
    int n = 0;
    for (int y = y0; y < y1; y++)
        for (int x = x0; x < x1; x++)
            for (uint16_t c : cols) n += g_panel[y * 240 + x] == c;
    return n;
}
// The fact line (panel rows 222..239 of the content) carries something besides the ground: an Info line is the ground
// with a rule row and dim text, so its fill alone cannot tell it is there.
static bool footer_painted() {
    return count_colours(0, 222, 224, 240, {k2::kBg}) < 224 * 18;
}
// Stale Home is grey end to end: no measurement colour in the readouts, the strips or the energy row;
// the status bar below y 18 is untouched by this check, and so is the accent rule over the session block (y194..195),
// which stays in every state (Classic draws it in the A cyan).
static void check_home_all_grey(const char *what) {
    const std::initializer_list<uint16_t> cols = {k2::kVolt, k2::kAmp, k2::kWatt, k2::kVoltT, k2::kAmpT, k2::kWattT,
                                                  k2::kEnergy, k2::kCharge};
    const int n = count_colours(0, 20, 224, 194, cols) + count_colours(0, 196, 224, 222, cols);
    printf("%s: %d measurement-colour pixels on the stale Home\n", what, n);
    CHECK_EQ(n, 0);
}


// A status-bar title of `chars` characters (12 px font, advance 6, from x 20) must show its last glyph:
// the readout used to wipe the bar from x 80 on, so "PD trigger" came out as "PD trigge".
static void check_title_intact(const char *what, int chars, int x_first = 20) {
    const int x0 = x_first + 6 * (chars - 1);
    int ink = 0;
    for (int y = 3; y < 15; y++)
        for (int x = x0; x < x0 + 6; x++) ink += g_panel[y * 240 + x] != k2::kBar;
    printf("%s: %d ink pixels in the last of %d title characters\n", what, ink, chars);
    CHECK_EQ(ink > 4, 1);
}

static void test_page(Ui &ui, uint8_t page, const char *name) {
    ui.goto_page(page, 5000);
    test_screen(ui, name, 5260);   // 5260 and the capture's +100 share one 250 ms chevron step
}

static void test_menu(Ui &ui, Menu m, const char *name) {
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 5000);
    ui.push_menu(m, 5100);
    test_screen(ui, name, 5200);
}

// The pre-clipping capture path, kept as the oracle for the fast one: one full render of the screen into a 240-row
// buffer through a plain per-pixel sink with NO band hook, so every primitive draws everything (every text row is
// rendered, every fill runs its full window) and the sink discards what falls off the screen. The wire format's
// pixels must equal it exactly.
namespace oracle {
static uint16_t g_img[240 * 240];
static uint32_t g_x0, g_x1, g_y0, g_y1, g_cx, g_cy;
static void put(uint16_t v) {
    if (g_cx < 240 && g_cy < 240) g_img[g_cy * 240 + g_cx] = v;
    if (++g_cx > g_x1) { g_cx = g_x0; if (++g_cy > g_y1) g_cy = g_y0; }
}
static void begin(uint16_t x0, uint16_t y0, uint16_t x1, uint16_t y1) { g_x0 = g_cx = x0; g_y0 = g_cy = y0; g_x1 = x1; g_y1 = y1; }
static void pixels(const uint16_t *px, uint32_t n) { for (uint32_t i = 0; i < n; i++) put(px[i]); }
static void fill(uint16_t c, uint32_t n) { for (uint32_t i = 0; i < n; i++) put(c); }
static const lcd::Sink kSink = {begin, pixels, fill};   // no band: the primitives may not skip anything
}  // namespace oracle

// One capture session (one sample of the live counters: the Diag page shows them, and capture_screen's own log line
// moves them) that renders the screen both ways: the unclipped oracle first, then the strips the firmware uses.
// Needs a page that is already drawn; it resyncs the panel at the end, so call it last in a scene.
static void check_against_oracle(Ui &ui, const char *name, uint32_t now_ms) {
    std::fill(std::begin(oracle::g_img), std::end(oracle::g_img), uint16_t{0xDEAD});
    CHECK_EQ(capture_begin(ui), true);
    oracle::begin(0, 0, 239, 0);
    lcd::set_sink(&oracle::kSink);
    ui.render_for_capture(now_ms);
    lcd::set_sink(nullptr);
    std::vector<uint16_t> fast(240 * 240, 0xDEAD);
    for (int strip = 0; strip < kCaptureStrips; strip++) {
        const uint16_t *px = capture_strip(ui, strip, now_ms);
        std::copy(px, px + kCaptureStripPixels, fast.begin() + strip * kCaptureStripPixels);
    }
    capture_end(ui, now_ms);
    int diff = 0, first = -1;
    for (int i = 0; i < 240 * 240; i++)
        if (fast[i] != oracle::g_img[i]) { diff++; if (first < 0) first = i; }
    if (diff) printf("%s: %d pixels differ from the unclipped render (first x=%d y=%d: capture %04x unclipped %04x)\n", name, diff,
                     first % 240, first / 240, fast[first], oracle::g_img[first]);
    CHECK_EQ(diff, 0);
}

// Captures whatever is showing (page or submenu) and compares the stream with the LCD.
static void test_screen(Ui &ui, const char *name, uint32_t now_ms) {
    ui.tick(now_ms);                                 // fills the dynamic fields from the stubs
    while (ui.painting()) ui.tick(now_ms);
    std::vector<uint16_t> direct(g_panel, g_panel + 240 * 240);
    g_stub.reports.clear();
    g_sink_work = {};
    capture_screen(ui, 7, now_ms);   // same instant: the flow-rail phase is time based, so it must not step
    const SinkWork work = g_sink_work;
    printf("%s: capture asked the sink for %u windows, %u pixel calls (%llu px), %u fills (%llu px)\n", name, work.begins,
           work.pixel_calls, work.pixels, work.fill_calls, work.fill_pixels);
    if (const char *d = std::getenv("K2_DUMP")) {
        char rp[96]; snprintf(rp, sizeof rp, "%s/k2_%s.raw", d, name);
        if (FILE *f = fopen(rp, "wb")) {
            for (auto &r : g_stub.reports) fwrite(r.data(), 1, 64, f);
            fclose(f);
        }
    }
    if (const char *d = std::getenv("K2_DUMP")) {       // expected pixels, for tests/test_k2_remote.py
        char pp[96]; snprintf(pp, sizeof pp, "%s/k2_%s.panel", d, name);
        if (FILE *f = fopen(pp, "wb")) { fwrite(direct.data(), 2, direct.size(), f); fclose(f); }
    }
    Shot s = decode_reports(7, ui.capture_needs_scratch() ? 1 : kScreenStripRows);
    CHECK_EQ(s.ok, 1);
    int diff = 0, first = -1;
    for (int i = 0; i < 240 * 240; i++)
        if (s.px[i] != direct[i]) { diff++; if (first < 0) first = i; }
    printf("%s: %d strips, %zu RLE bytes, %d distinct colours, %d pixels differ", name, s.strips_done, s.rle,
           distinct(direct.data(), direct.size()), diff);
    if (first >= 0) printf(" (first at x=%d y=%d: capture %04x direct %04x)", first % 240, first / 240, s.px[first], direct[first]);
    printf("\n");
    CHECK_EQ(diff, 0);
    CHECK_EQ(distinct(direct.data(), direct.size()) > 6, 1);          // the page really has content
    // The LCD must be unchanged by the capture.
    int touched = 0;
    int tfirst = -1;
    for (int i = 0; i < 240 * 240; i++) if (g_panel[i] != direct[i]) { touched++; if (tfirst < 0) tfirst = i; }
    if (touched) printf("%s: LCD changed by the capture at %d pixels (first x=%d y=%d)\n", name, touched, tfirst % 240, tfirst / 240);
    CHECK_EQ(touched, 0);
    char p[64];
    snprintf(p, sizeof p, "host-build/k2_%s_direct.ppm", name); dump_ppm(p, direct.data());
    snprintf(p, sizeof p, "host-build/k2_%s_shot.ppm", name);   dump_ppm(p, s.px.data());
    check_against_oracle(ui, name, now_ms);   // last: its capture_end resyncs the panel to the next sample
}

static void fill_seven() {
    g_stub.caps.num_pdos = 7;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 0, 15000, 15000, 3000, 45000};
    g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 0, 20000, 20000, 5000, 100000};
    g_stub.caps.pdos[4] = {pd::PdoType::Pps, 0, 3300, 11000, 5000, 55000};
    g_stub.caps.pdos[5] = {pd::PdoType::Pps, 0, 3300, 21000, 5000, 100000};
    g_stub.caps.pdos[6] = {pd::PdoType::Avs, 0, 15000, 28000, 5000, 140000};
}

// 11 positions: the seven above plus EPR fixed 28/36/48 V and EPR AVS 15-48 V.
static void fill_epr() {
    fill_seven();
    g_stub.caps.num_pdos = 11;
    g_stub.caps.epr = true;
    g_stub.caps.pdos[7] = {pd::PdoType::Fixed, 0, 28000, 28000, 5000, 140000};
    g_stub.caps.pdos[8] = {pd::PdoType::Fixed, 0, 36000, 36000, 5000, 180000};
    g_stub.caps.pdos[9] = {pd::PdoType::Fixed, 0, 48000, 48000, 5000, 240000};
    g_stub.caps.pdos[10] = {pd::PdoType::Avs, 0, 15000, 48000, 5000, 240000};
}

static void test_charger_wizard_scenes() {
    const auto old = g_stub;
    g_stub = {};
    g_stub.pm.vbus_mv = 5000;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1;
    g_stub.caps.raw_header = 0x1181; g_stub.caps.num_pdos = 1;
    g_stub.caps.pdos[0] = pd::decode_pdo(0x0001912C);
    g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 2, .ver_major = 1, .ver_minor = 7};
    const uint32_t vdos[] = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
    emlib::Entry entry; entry.seq = 1; entry.version = 1; entry.rec = emrec::make(vdos, 2);
    std::snprintf(entry.name.data(), entry.name.size(), "Host passive marker");
    emlib::Entry longer = entry;   // a 24-cell name, the store's longest: the list must show it whole beside its "saved" word
    longer.seq = 2;
    std::snprintf(longer.name.data(), longer.name.size(), "Anker 240W USB4 e-marker");
    g_stub.lib = {entry, longer};
    static Ui wizard;
    wizard.init(1000); wizard.tick(1000);
    wizard.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    uint32_t now = 1200;
    const auto press = [&](Button b) { wizard.on_button(b, ButtonEvent::Short, now); };
    const auto move = [&](unsigned n) { for (unsigned i = 0; i < n; ++i) press(Button::Plus); };
    // Every scene names the ChargerTestPage::Stage it must show; a change of the flow fails here instead of
    // silently retitling a scene (the Cable identity dialog once turned "ct_results" into Review).
    enum : int { kTests, kGroup, kCable, kReview = 4, kRunning, kResults, kSteps, kDetail, kCustom = 14 };
    const auto shot = [&](const char* name, int stage) {
        CHECK_EQ(wizard.charger_test_stage(), stage);
        test_screen(wizard, name, now); now += 300;
    };
    shot("ct_tests", kTests);
    const auto top = [&] { for (unsigned i = 0; i < charger_test::kMaxSteps; ++i) press(Button::Minus); };   // rows are 0-based: there is no Next row
    const auto long_ok = [&] { wizard.on_button(Button::Ok, ButtonEvent::Long, now); };
    move(4); press(Button::Ok); shot("ct_custom", kCustom);          // "Custom..." opens the per-family list
    move(4); long_ok(); shot("ct_pd_algorithms", kGroup);           // the USB PD family row, long OK: PD fixed + PPS
    move(1); shot("ct_pd_pps", kGroup);
    press(Button::Back); top(); move(6); press(Button::Ok); shot("ct_cable", kCable);   // Done (row 6) goes on to the cable
    top(); move(5); shot("ct_cable_identity", kCable);               // the saved clone is the sixth row; a pick selects and advances
    wizard.set_rotation(1, now); shot("ct_cable_identity_rot90", kCable); wizard.set_rotation(0, now);
    press(Button::Plus); shot("ct_cable_long_name", kCable); press(Button::Minus);   // the 24-cell clone under the cursor, then back
    press(Button::Ok); shot("ct_review", kReview);                    // Review shows the chosen identity; nothing is armed yet
    CHECK_EQ(g_stub.spoof_arms, 0);
    g_stub.spoof_err = emk_spoof::Err::Inline; wizard.tick(now); press(Button::Ok); press(Button::Ok);   // the second START arms the clone: refused
    shot("ct_spoof_refused", kReview); CHECK_EQ(g_stub.spoof_on, false);
    g_stub.spoof_err = emk_spoof::Err::Ok; wizard.tick(now);
    press(Button::Back); top(); press(Button::Ok); wizard.tick(now);   // back on the list: pick OFF (the top row), which advances to Review
    press(Button::Ok); shot("ct_confirmation", kReview);   // OFF: START opens the confirm window on Review (no dialog)
    press(Button::Ok); shot("ct_running", kRunning);
    press(Button::Back);
    for (unsigned i = 0; i < 10; ++i) { now += 100; wizard.tick(now); }
    shot("ct_results", kResults);
    move(1); press(Button::Ok); shot("ct_result_steps", kSteps);   // OK on the second unit line opens its steps
    press(Button::Ok); shot("ct_result_toast", kSteps);   // OK on a step: its toast over the list (no Detail page)
    CHECK_EQ(g_stub.requests + g_stub.fc_starts + g_stub.scans + g_stub.lib_saves, 0);
    CHECK_EQ(g_stub.spoof_on, false);
    wizard.set_rotation(1, now); shot("ct_steps_rot90", kSteps);
    wizard.set_rotation(0, now);
    g_stub = old;
}

// The review gallery of the three-step wizard and Tools -> Spoof, on the same shared cable list, at both landscape rotations
// (0 and 3): K2_DUMP=dir host-build/test_ui_capture, then tools/panel2png.py dir out wiz3_*. The Spoof page arms a built-in chip,
// so the Cable step that follows shows the same ARMED marker (one list, one marker).
// The Connection review gallery: the three tabs filled and empty (the port-aware hints), the action pop-up per tab and Tools,
// at both landscape rotations. K2_DUMP=dir host-build/test_ui_capture, then the k2_conn_gal_*_direct.ppm files.
static void test_connection_gallery() {
    const auto old = g_stub;
    for (const uint8_t rot : {uint8_t{0}, uint8_t{3}}) {
        uint32_t now = 20000;
        char name[64];
        std::unique_ptr<Ui> ui;
        const auto fresh = [&] {
            ui = std::make_unique<Ui>();
            g_stub = {};
            g_stub.ms = now;
            g_stub.pm_online = true;
            g_stub.cc = 0;                                             // nothing attached: the link detaches after the debounce
            ui->init(now);
            ui->set_rotation(rot, now);
            ui->configure_rotation(false, rot);                        // locked: the stub's gravity must not rotate it back
            for (int i = 0; i < 16; i++) ui->tick(now += 100);
        };
        const auto cc = [&](int a, int b) { adc::Reading r; r.cc1_mv = uint16_t(a); r.cc2_mv = uint16_t(b); g_stub.adc = r; };
        const auto shot = [&](const char *scene) {
            std::snprintf(name, sizeof name, "conn_gal_rot%u_%s", rot == 0 ? 0u : 3u, scene);
            for (int i = 0; i < 3; i++) ui->tick(now += 100);          // a rotated page repaints over a few ticks
            test_screen(*ui, name, now += 100);
        };
        const auto open = [&](unsigned tab) {
            ui->goto_page(uint8_t(kConnTabAlias + tab), now += 100);
            for (int i = 0; i < 12; i++) ui->tick(now += 100);
        };
        const auto subpage = [&](const char *scene) {
            if (!ui->connection_page().has_pages()) return;
            ui->on_button(Button::Back, ButtonEvent::Long, now += 100);
            shot(scene);
            ui->on_button(Button::Back, ButtonEvent::Long, now += 100);
        };
        // Empty states: each combination of tab and port topology
        fresh(); cc(0, 0);        open(0); shot("source_empty");
        fresh(); cc(3300, 3300);  open(2); shot("sink_empty_top_plug");
        open(1); shot("cable_empty_top_plug");
        fresh(); cc(3300, 0);     open(2); shot("sink_empty_via_cable");
        open(1); shot("cable_empty_via_cable");
        // showing an empty state never drove the lines (the stub was reset by the last fresh())
        CHECK_EQ(g_stub.ra_ons + g_stub.ra_offs + g_stub.rd_pauses + g_stub.scans + g_stub.hard_resets + g_stub.getcaps, 0);
        // Filled: a 140 W source on the line, a read cable, a device identified inline
        fresh();
        fill_seven();
        g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 3; g_stub.caps.active_cc = 1;
        g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 2, .ver_major = 1, .ver_minor = 7};
        g_stub.em.valid = 1; g_stub.em.max_voltage_v = 50; g_stub.em.max_current_a = 5; g_stub.em.max_power_w = 240;
        g_stub.em.speed_str = "USB4 (40G)"; g_stub.em.vendor_str = "Apple"; g_stub.em.vid = 0x05AC;
        g_stub.em.is_active = false; g_stub.em.epr_capable = true; g_stub.em.sop = 1; g_stub.em.spec_rev = 2;
        ui->debug_link(true, now += 100);
        for (int i = 0; i < 4; i++) ui->tick(now += 100);
        open(0); shot("source_filled"); subpage("source_actions");
        open(1); shot("cable_filled"); subpage("cable_actions");
        g_stub.sink_vdm.identity.valid = true; g_stub.sink_vdm.identity.vid = 0x05AC; g_stub.sink_vdm.identity.pid = 0x1A2B;
        g_stub.sink_vdm.identity.vendor = "Apple"; g_stub.sink_vdm.identity.model = "iPad Air 5";
        g_stub.sink_vdm.num_svids = 2; g_stub.sink_vdm.svids[0] = 0x05AC; g_stub.sink_vdm.svids[1] = 0x8087;
        g_stub.sink_vdm.identity.id_header = 0xC0000000u | (2u << 27);
        g_stub.ident.state = k2::pd::IdState::Done; g_stub.ident.ok_mask = 0x1F; g_stub.ident.revision = 0x30000000;
        open(2); shot("sink_filled"); subpage("sink_actions");
        // Tools: the new row order
        ui->goto_page(static_cast<uint8_t>(Page::Lines), now += 100);
        ui->tick(now += 100);
        shot("tools");
    }
    g_stub = old;
}

static void test_wizard_gallery() {
    const auto old = g_stub;
    for (const uint8_t rot : {uint8_t{0}, uint8_t{3}}) {
        g_stub = {};
        g_stub.pm_online = true;
        g_stub.pm.vbus_mv = 5000;
        g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1;
        g_stub.caps.raw_header = 0x1181; g_stub.caps.num_pdos = 1;
        g_stub.caps.pdos[0] = pd::decode_pdo(0x0001912C);
        g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 2, .ver_major = 1, .ver_minor = 7};
        const uint32_t vdos[] = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
        emlib::Entry entry; entry.seq = 1; entry.version = 1; entry.rec = emrec::make(vdos, 2);
        std::snprintf(entry.name.data(), entry.name.size(), "Host passive marker");
        g_stub.lib = {entry};
        static Ui ui;
        uint32_t now = 1000;
        ui.init(now); ui.set_rotation(rot, now); ui.tick(now);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now += 100);
        char name[48];
        const auto shot = [&](const char *step) {
            std::snprintf(name, sizeof name, "wiz3_rot%u_%s", rot == 0 ? 0u : 3u, step);
            test_screen(ui, name, now);
            now += 300;
        };
        const auto press = [&](Button b) { ui.on_button(b, ButtonEvent::Short, now); now += 10; };
        const auto move = [&](unsigned n) { for (unsigned i = 0; i < n; ++i) press(Button::Plus); };
        const auto top = [&] { for (unsigned i = 0; i < charger_test::kMaxSteps; ++i) press(Button::Minus); };
        ui.tick(now += 100);
        shot("1_tests");
        move(2); press(Button::Ok);                                   // PD only: the USE pill moves
        move(3); press(Button::Ok); shot("1_custom");                 // Custom...
        press(Button::Back); top(); press(Button::Ok); shot("2_cable");
        move(1); shot("2_cable_cursor");
        move(5); press(Button::Ok); shot("2_cable_clone");            // the saved clone is picked: USE
        top(); press(Button::Ok); shot("3_review");
        press(Button::Ok); shot("3_review_confirm");                  // the first START OK: the confirm window, nothing touched
        CHECK_EQ(g_stub.spoof_arms, 0);
        press(Button::Back);                                          // closes the window only
        // Tools -> Spoof: arm the first built-in chip at once, then the wizard's Cable step shows the same marker.
        ui.goto_page(static_cast<uint8_t>(Page::Lines), now += 100);
        ui.tick(now += 100);
        CHECK_EQ(ui.push_menu(Menu::Spoof, now += 100), true);
        ui.tick(now += 100);
        shot("spoof_idle");
        move(1); press(Button::Ok); ui.tick(now += 100);
        CHECK_EQ(g_stub.spoof_arms, 1);
        shot("spoof_armed");
        ui.pop_menu(now += 100);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now += 100);
        ui.tick(now += 100);
        top(); press(Button::Ok);                                     // Tests -> Cable (the wizard resumes on the Tests step)
        shot("2_cable_armed");
    }
    g_stub = old;
}

static void test_spoof_focus_and_active() {
    const auto old = g_stub;
    g_stub = {};
    const uint32_t v1[] = {0xFF00A041, 0x1800203C, 123, 0x10000, 0x00182052};
    const uint32_t v2[] = {0xFF00A041, 0x1800203C, 123, 0x20000, 0x00182052};
    emlib::Entry a, b;
    a.seq = 1; a.rec = emrec::make(v1, 2); std::snprintf(a.name.data(), a.name.size(), "First");
    b.seq = 2; b.rec = emrec::make(v2, 2); std::snprintf(b.name.data(), b.name.size(), "Second");
    g_stub.lib = {a, b};
    for (unsigned n = 3; n <= 6; ++n) {
        emlib::Entry e = b; e.seq = n;
        std::snprintf(e.name.data(), e.name.size(), "Cable %u", n);
        g_stub.lib.push_back(e);
    }
    static Ui ui;
    ui.init(1000); ui.set_rotation(0, 1000); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    ui.push_menu(Menu::Spoof, 1200);
    test_screen(ui, "spoof_off_instructions", 1250);
    constexpr int kList = SpoofPage::kListY;      // the identity list starts under the two key/value rows
    g_stub.spoof_on = true; g_stub.spoof_record = a.rec; ++g_stub.spoof_generation;
    test_screen(ui, "spoof_active_focus", 1300);   // armed from outside the list ("external identity"): no row is marked
    CHECK_EQ(g_panel[(kList + 10) * 240 + kOx + 1], kFocus);       // the cursor rail of row 0 (Off)
    CHECK_EQ(g_panel[(kList + 10) * 240 + kOx + 144], kFocusT);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1400);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1410);   // row 1 (the first built-in chip): select and arm
    ui.on_button(Button::Plus, ButtonEvent::Short, 1420);
    test_screen(ui, "spoof_armed_unfocused", 1500);
    CHECK_EQ(g_panel[(kList + 2 * 26 + 10) * 240 + kOx + 1], kFocus);
    unsigned amber = 0;                                   // the armed row's name is amber (kCaution), as on the wizard's Cable step
    for (int y = kList + 26 + 5; y < kList + 26 + 5 + kSmall.height; ++y)
        for (int x = 28; x < 110; ++x) amber += g_panel[y * 240 + x] == kCaution;
    CHECK_EQ(amber > 0, true);
    for (int i = 0; i < 8; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, 1600);   // row 2 -> row 10, the last of 11
    test_screen(ui, "spoof_scrolled", 1700);
    ui.tick(1800);   // let the 160 ms thumb easing settle before the pixel checks
    CHECK_EQ(count_colours(kOx, kList, kOx + 3, 224, {kFocus}) > 0, true);
    const char *spoof_rot[] = {"", "spoof_scrolled_rot90", "spoof_scrolled_rot180", "spoof_scrolled_rot270"};
    for (uint8_t r = 1; r < 4; ++r) {
        const uint32_t t = 1800 + r * 300;
        ui.set_rotation(r, t); test_screen(ui, spoof_rot[r], t + 100);
    }
    ui.set_rotation(0, 3100);
    CHECK_EQ(g_stub.spoof_arms, 1);              // the one OK press armed the chip; nothing else did
    CHECK_EQ(g_stub.spoof_disarms, 0);
    g_stub = old;
}

// A Cards capture reads no card per strip (each read leases the scratch arena on the device): hw::get calls are counted.
static void cards_capture_reads(Ui &ui, const char *name, uint32_t now_ms) {
    ui.tick(now_ms);
    while (ui.painting()) ui.tick(now_ms);
    const unsigned g0 = k2_stub_card_gets;
    test_screen(ui, name, now_ms);
    const unsigned reads = k2_stub_card_gets - g0;
    printf("%s: %u card reads during the capture\n", name, reads);
    CHECK_EQ(reads, 0u);
}

// Tools > Report cards: empty state, list, one card, a worst-case card, the delete confirm, rotated.
static void test_cards_scenes() {
    namespace rc = report_card;
    namespace ct = charger_test;
    const auto old = g_stub;
    g_stub = {};
    stub_cards_reset();
    static Ui ui;
    ui.init(1000); ui.set_rotation(0, 1000); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    ui.push_menu(Menu::Cards, 1200);
    test_screen(ui, "cards_empty", 1250);
    ui.on_button(Button::Back, ButtonEvent::Short, 1300);

    rc::Card a;
    a.id = {0x1A2B3C4D, 0x0B05, 0x1234};
    a.num_pdos = 5; a.spec_rev = 2; a.boots = 4; a.runs = 3; a.fw = 0x0FF2C610;
    a.group[0] = {rc::GV::Pass, 20000, 0, 0};
    a.group[1] = {rc::GV::Pass, 12000, 0, 0};
    a.group[2] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    a.group[4] = {rc::GV::Skip, 0, 0, uint8_t(ct::Reason::NoOffer)};
    a.n_ranges = 2;
    a.range[0] = {uint8_t(ct::Algorithm::Pps), 0, 33, 210, 200, 130};
    a.range[1] = {uint8_t(ct::Algorithm::SprAvs), 0, 150, 280, 280, 0};
    a.handover = ct::HandoverOutcome::FellBack; a.handover_ds = 32;
    rc::set_name(a, "Anker 735");
    rc::hw::put(a);

    rc::Card w = a;                                   // worst case: every group, four ranges, long name
    w.id = {0xDEADBEEF, 0x2CA3, 0x4321};
    w.boots = 987; w.runs = 12;
    for (int i = 0; i < 12; ++i) {
        const rc::GV v = i % 3 == 0 ? rc::GV::Pass : i % 3 == 1 ? rc::GV::Fail : rc::GV::Skip;
        w.group[i] = {v, uint16_t(v == rc::GV::Pass ? 20000 : 0), 0, uint8_t(v == rc::GV::Pass ? 0 : int(ct::Reason::Timeout))};
    }
    // UFCS: the widest cell, "12V" cross "20V" (it was SVOOC65 until the VOOC family read as one "VOOC" cell)
    w.group[unsigned(ct::Group::Ufcs)] = {rc::GV::Fail, 12000, 0, uint8_t(ct::Reason::Timeout), 20000};
    w.n_ranges = 4;
    w.range[2] = {uint8_t(ct::Algorithm::Pps), 0, 33, 110, 110, 90};
    w.range[3] = {uint8_t(ct::Algorithm::EprAvs), 0, 150, 480, 480, 0};
    w.handover = ct::HandoverOutcome::StayedPd; w.handover_ds = 125;
    rc::set_name(w, "Very long charger nm");
    rc::hw::put(w);
    rc::Card f;
    f.id = {0x55667788, 0, 0}; f.boots = 2; f.runs = 1;
    f.group[0] = {rc::GV::Fail, 0, 0, uint8_t(ct::Reason::Timeout)};
    rc::hw::put(f);

    ui.push_menu(Menu::Cards, 1400);
    test_screen(ui, "cards_list", 1450);
    cards_capture_reads(ui, "cards_list_reads", 1460);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1500);
    test_screen(ui, "cards_list_second", 1550);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1600);
    test_screen(ui, "cards_detail_worst", 1650);
    cards_capture_reads(ui, "cards_detail_reads", 1660);
    ui.on_button(Button::Plus, ButtonEvent::Short, 1700);
    test_screen(ui, "cards_detail", 1750);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1760);       // the focused row's sub-screen (the PPS range)
    test_screen(ui, "cards_group_range", 1860);               // page ticks are 100 ms apart: keep every scene that far from the last
    ui.on_button(Button::Plus, ButtonEvent::Short, 1870);     // next row: a refresh of the whole sub-screen
    test_screen(ui, "cards_group_range2", 1970);
    ui.on_button(Button::Back, ButtonEvent::Short, 1980);
    ui.on_button(Button::Back, ButtonEvent::Short, 1985);     // detail -> list
    ui.on_button(Button::Minus, ButtonEvent::Short, 1990);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1995);       // newest card: one failed group, no name
    test_screen(ui, "cards_detail_fail", 2100);
    ui.on_button(Button::Ok, ButtonEvent::Short, 2110);
    test_screen(ui, "cards_group_pd", 2210);
    ui.on_button(Button::Back, ButtonEvent::Short, 2220);
    ui.on_button(Button::Back, ButtonEvent::Long, 2230);
    test_screen(ui, "cards_confirm", 2330);
    const char *rot[] = {"", "cards_confirm_rot90", "cards_confirm_rot180", "cards_confirm_rot270"};
    for (uint8_t r = 1; r < 4; ++r) {
        const uint32_t t = 2400 + r * 300;
        ui.set_rotation(r, t); test_screen(ui, rot[r], t + 100);
    }
    ui.set_rotation(0, 3400);
    ui.on_button(Button::Back, ButtonEvent::Short, 3500);   // cancel
    ui.on_button(Button::Back, ButtonEvent::Short, 3550);   // detail -> list
    test_screen(ui, "cards_list_rot0_again", 3600);
    stub_cards_reset();
    g_stub = old;
}

// FH22 (card #18) on the K2: the same tones as the Results grid. PD fixed and AVS green, PPS amber "caps 19.4V", the protocols the
// charger never answered grey. No red anywhere: nothing answered and then failed.
static void test_cards_fh22_scenes() {
    const auto old = g_stub;
    g_stub = {};
    stub_cards_reset();
    static Ui ui;
    ui.init(1000); ui.set_rotation(0, 1000); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    report_card::Card fh = cardfx::fh22_full();
    report_card::hw::put(fh);
    ui.push_menu(Menu::Cards, 1200);
    test_screen(ui, "cards_fh22_list", 1300);
    CHECK_EQ(count_colours(0, 30, 240, 240, {k2::kError}), 0);      // the row summary reads "2P 1~", not "2P 9F"
    CHECK_EQ(count_colours(kOx, 2, 224, 240, {k2::kPartFill}) > 0, true);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
    test_screen(ui, "cards_fh22_detail", 1500);
    CHECK_EQ(count_colours(0, 30, 240, 240, {k2::kError}), 0);
    CHECK_EQ(count_colours(0, 30, 240, 240, {k2::kOkT}) > 0, 1);          // the AVS row's green cell (the PD row sits on the focus bar)
    CHECK_EQ(count_colours(0, 30, 240, 240, {k2::kCautionT}) > 0, 1);     // the PPS row's amber cell, "caps 19.4V"
    ui.on_button(Button::Plus, ButtonEvent::Short, 1600);          // PPS row
    ui.on_button(Button::Ok, ButtonEvent::Short, 1610);
    test_screen(ui, "cards_fh22_pps", 1720);
    ui.on_button(Button::Back, ButtonEvent::Short, 1730);
    ui.on_button(Button::Back, ButtonEvent::Short, 1740);
    ui.on_button(Button::Back, ButtonEvent::Short, 1750);
    stub_cards_reset();
    g_stub = old;
}

// Tools > Report cards, a card whose VOOC family was detected by its SVOOC row: the family is ONE cell, "VOOC" (its lead,
// report_card::vooc_lead), never three protocol versions; in all four rotations (K2_DUMP=dir: k2_cards_vooc_rot<N>.raw).
static void test_cards_vooc_fold_scenes() {
    const auto old = g_stub;
    g_stub = {};
    stub_cards_reset();
    report_card::Card fh = cardfx::fh22_full();
    using G = charger_test::Group;
    fh.group[unsigned(G::SuperVooc)] = {report_card::GV::Pass, 5000, uint8_t(fc::Fail::Detected), 0};
    report_card::hw::put(fh);
    for (uint8_t rot = 0; rot < 4; ++rot) {
        static Ui ui;
        const uint32_t t = 1000u + 1000u * rot;
        ui.init(t); ui.set_rotation(rot, t); ui.tick(t); ui.goto_page(static_cast<uint8_t>(Page::Lines), t + 100);
        ui.push_menu(Menu::Cards, t + 200);
        ui.tick(t + 300);
        ui.on_button(Button::Ok, ButtonEvent::Short, t + 400);
        char name[32];
        std::snprintf(name, sizeof name, "cards_vooc_rot%u", unsigned(rot));
        test_screen(ui, name, t + 500);
        for (int b = 0; b < 3; ++b) ui.on_button(Button::Back, ButtonEvent::Short, t + 600 + b);
    }
    // The family is one cell: grey are QC2 (not advertised), AFC, FCP, SCP and VIVO; VOOC and SVOOC65 fold into the SVOOC pass.
    CHECK_EQ(int(report_card::tone::counts(fh).grey), 5);
    stub_cards_reset();
    g_stub = old;
}

// Tools > Report cards, one card with every kind of result (cardfx::grid_mix: PD fixed with a failed level, EPR with a skipped one,
// PPS, QC, a protocol that never answered, a skipped and a failed one), opened in all four rotations, then scrolled to the end
// (K2_DUMP=dir: k2_cards_grid_rot<N>.panel, k2_cards_grid_end.panel).
static void test_cards_grid_scenes() {
    const auto old = g_stub;
    g_stub = {};
    stub_cards_reset();
    report_card::Card c = cardfx::grid_mix();
    report_card::hw::put(c);
    for (uint8_t rot = 0; rot < 4; ++rot) {
        static Ui ui;
        const uint32_t t = 1000u + 2000u * rot;
        ui.init(t); ui.set_rotation(rot, t); ui.tick(t); ui.goto_page(static_cast<uint8_t>(Page::Lines), t + 100);
        ui.push_menu(Menu::Cards, t + 200);
        ui.tick(t + 300);
        ui.on_button(Button::Ok, ButtonEvent::Short, t + 400);
        char name[32];
        std::snprintf(name, sizeof name, "cards_grid_rot%u", unsigned(rot));
        test_screen(ui, name, t + 500);
        if (rot == 0) {
            for (int k = 0; k < 12; ++k) ui.on_button(Button::Plus, ButtonEvent::Short, t + 600 + 100 * k);
            test_screen(ui, "cards_grid_end", t + 1900);
            ui.on_button(Button::Ok, ButtonEvent::Short, t + 1910);   // the Notes unit's sheet
            test_screen(ui, "cards_grid_notes", t + 2010);
        }
        for (int b = 0; b < 3; ++b) ui.on_button(Button::Back, ButtonEvent::Short, t + 2050 + b);
    }
    stub_cards_reset();
    g_stub = old;
}

static void test_emarker_menu_scenes() {
    const auto old = g_stub;
    g_stub = {}; g_stub.cc = 0; g_stub.pm.vbus_mv = 0;
    g_stub.em.valid = true; g_stub.em.num_vdos = 5; g_stub.em.spec_rev = 2;
    g_stub.em.raw_vdos = {0xFF00A041, (3u << 27) | 0x05ACu, 0, 0x12340005, (2u << 21) | (3u << 9) | (2u << 5)};
    for (unsigned n = 1; n <= 6; ++n) {
        emlib::Entry e; e.seq = n; e.rec = emrec::make(g_stub.em.raw_vdos, 2);
        std::snprintf(e.name.data(), e.name.size(), "Long cable identity %u", n);
        g_stub.lib.push_back(e);
    }
    static Ui ui;
    ui.init(1000); ui.set_rotation(0, 1000); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::Lines), 1100);
    ui.goto_page(kConnTabAlias + 1, 1200);                        // Connection, Cable place
    ui.run_action(Action::EmarkerScan, 1300); ui.tick(1350);
    test_screen(ui, "conn_cable", 1380);
    // Navigate to Saved cables action row on the Cable Actions sub-page
    ui.on_button(Button::Ok, ButtonEvent::Short, 1420);
    uint32_t ct = 1440;
    while (ui.connection_page().action_row() >= 0 &&
           ui.connection_page().item(ui.connection_page().action_row()).act != conn::Act::SavedCables)
        ui.on_button(Button::Plus, ButtonEvent::Short, ct += 5);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1550);           // Saved cables
    test_screen(ui, "em_saved", 1600);
    CHECK_EQ(g_panel[12 * 240 + kOx + 1], kFocus);
    CHECK_EQ(g_panel[12 * 240 + kOx + 134], kFocusT);
    for (int i = 0; i < 5; ++i) ui.on_button(Button::Plus, ButtonEvent::Short, 1700);
    test_screen(ui, "em_saved_scrolled", 1800);
    CHECK_EQ(count_colours(kOx, 2, kOx + 3, 224, {kFocus}) > 0, true);
    CHECK_EQ(g_panel[12 * 240 + kOx + 1], kBg);
    ui.on_button(Button::Ok, ButtonEvent::Short, 1900); test_screen(ui, "em_saved_detail", 1950);
    ui.on_button(Button::Ok, ButtonEvent::Short, 2000); test_screen(ui, "em_saved_confirm", 2050);
    ui.on_button(Button::Back, ButtonEvent::Short, 2100);
    ui.on_button(Button::Back, ButtonEvent::Short, 2150);
    const char *em_rot[] = {"", "em_saved_rot90", "em_saved_rot180", "em_saved_rot270"};
    for (uint8_t r = 1; r < 4; ++r) {
        const uint32_t t = 2200 + r * 300;
        ui.set_rotation(r, t); test_screen(ui, em_rot[r], t + 100);
    }
    ui.set_rotation(0, 3400);
    CHECK_EQ(g_stub.lib_saves + g_stub.lib_removes + g_stub.spoof_arms, 0);
    g_stub = old;
}

// Every page switch leaves what a clean paint of the destination leaves, pixel for pixel: the erase pass of a page that is not
// opaque, and the single paint of one that is (Ui::page_opaque / menu_opaque, table in ui_walk.h). All ordered pairs of the
// walk pages, in the four rotations and three data states (live, idle, no power monitor), then the overlays that sit on the
// outgoing screen: the BACK-hold card, the rotation notice (expired by the time of the switch) and the 5 V release notice.
namespace {
uint32_t g_walk_t = 100000;

void walk_settle(Ui &ui) {
    for (int i = 0; i < 4; ++i) ui.tick(g_walk_t += 120);
    while (ui.painting()) ui.tick(g_walk_t);
}

// Goes to destination `b` and returns how many pixels differ from a clean paint of it at the same instant (a clear, then a
// repaint: the repaint of an opaque page alone paints over what is there).
int walk_switch_diff(Ui &ui, unsigned b) {
    ui.goto_page(kWalkDests[b].index, g_walk_t += 10);
    while (ui.painting()) ui.tick(g_walk_t);
    const std::vector<uint16_t> got(g_panel, g_panel + 240 * 240);
    k2::lcd::fill(kBg);
    ui.repaint(g_walk_t);
    while (ui.painting()) ui.tick(g_walk_t);
    int diff = 0;
    for (size_t i = 0; i < got.size(); ++i) diff += got[i] != g_panel[i];
    return diff;
}

void walk_open(Ui &ui, unsigned a) {
    ui.goto_page(0, g_walk_t += 10);
    ui.goto_page(kWalkDests[a].index, g_walk_t += 10);
    walk_settle(ui);
}

void test_switch_exact() {
    const auto old = g_stub;
    auto holder = std::make_unique<Ui>();
    Ui &ui = *holder;
    fill_seven();
    enum { Live, Idle, Offline, kStates };
    int bad = 0;
    for (int state = 0; state < kStates; ++state) {
        g_stub.pm_online = state != Offline;
        g_stub.pm.vbus_mv = 20030;
        g_stub.pm.current_ma = state == Live ? 1520 : 0;
        g_stub.pm.power_mw = state == Live ? 30456 : 0;
        g_stub.pm.flow = state == Live ? k2::power::Flow::Forward : k2::power::Flow::Idle;
        ui.init(g_walk_t);
        for (uint8_t r = 0; r < 4; ++r) {
            ui.set_rotation(r, g_walk_t += 10);
            walk_settle(ui);
            for (unsigned a = 0; a < kWalkN; ++a)
                for (unsigned b = 0; b < kWalkN; ++b) {
                    if (a == b) continue;
                    walk_open(ui, a);
                    if (const int d = walk_switch_diff(ui, b)) {
                        std::printf("  switch %s -> %s differs from a clean paint: state %d rotation %u, %d px\n",
                                    kWalkDests[a].name, kWalkDests[b].name, state, unsigned(r), d);
                        ++bad;
                    }
                }
        }
    }
    CHECK_EQ(bad, 0);

    // The Bench's own switches (Ui::open_place, the same page in another mode): its list to each place and back, upright and
    // scaled.
    int bad_place = 0;
    for (uint8_t r = 0; r < 2; ++r) {
        ui.set_rotation(r, g_walk_t += 10);
        for (int p = 1; p < k2::bench::kPlaces; ++p)
            for (int back = 0; back < 2; ++back) {
                const auto place = static_cast<k2::bench::Place>(p);
                ui.open_place(back ? place : k2::bench::Place::Meter, g_walk_t += 10);
                walk_settle(ui);
                ui.open_place(back ? k2::bench::Place::Meter : place, g_walk_t += 10);
                while (ui.painting()) ui.tick(g_walk_t);
                const std::vector<uint16_t> got(g_panel, g_panel + 240 * 240);
                k2::lcd::fill(kBg);
                ui.repaint(g_walk_t);
                while (ui.painting()) ui.tick(g_walk_t);
                int d = 0, x0 = 240, y0 = 240, x1 = -1, y1 = -1;
                for (size_t i = 0; i < got.size(); ++i)
                    if (got[i] != g_panel[i]) {
                        d++;
                        const int x = int(i % 240), y = int(i / 240);
                        x0 = std::min(x0, x); y0 = std::min(y0, y); x1 = std::max(x1, x); y1 = std::max(y1, y);
                    }
                if (d) {
                    std::printf("  Bench %s %s differs from a clean paint: rotation %u, %d px in x%d..%d y%d..%d\n",
                                back ? "back from" : "to", k2::bench::place_name(place), unsigned(r), d, x0, x1, y0, y1);
                    ++bad_place;
                }
            }
    }
    CHECK_EQ(bad_place, 0);
    ui.open_place(k2::bench::Place::Meter, g_walk_t += 10);

    // Overlays on the outgoing screen, from a page of each kind, to every destination.
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.pm.flow = k2::power::Flow::Forward;
    int bad_overlay = 0;
    const unsigned from[] = {0, 1, 2, 4, 12};   // Home, Detail, Charger, Tools, Spoof
    for (uint8_t r = 0; r < 4; r += 3) {
        ui.set_rotation(r, g_walk_t += 10);
        for (unsigned a : from)
            for (unsigned b = 0; b < kWalkN; ++b) {
                if (a == b) continue;
                for (int overlay = 0; overlay < 3; ++overlay) {
                    if (overlay == 2 && kWalkDests[b].index >= 6) continue;   // a menu refuses to open while the release runs
                    walk_open(ui, a);
                    const char *what = "hold card";
                    if (overlay == 0) {                                    // OK + Back held: "Reboot in N"
                        ui.set_pressed(Button::Ok, true, g_walk_t += 10);
                        ui.set_pressed(Button::Back, true, g_walk_t);
                        ui.tick(g_walk_t += 100);
                        ui.tick(g_walk_t += 2000);
                        if (!ui.hold_card_visible()) { std::printf("  no hold card on %s\n", kWalkDests[a].name); ++bad_overlay; }
                    } else if (overlay == 1) {                             // the rotation notice, expired when the switch comes
                        what = "rotation notice";
                        ui.set_pressed(Button::Minus, true, g_walk_t += 10);   // hold + and - together
                        ui.set_pressed(Button::Plus, true, g_walk_t += 10);
                        ui.on_button(Button::Plus, ButtonEvent::Long, g_walk_t += 10);
                        ui.set_pressed(Button::Minus, false, g_walk_t += 10);
                        ui.set_pressed(Button::Plus, false, g_walk_t += 10);
                        g_walk_t += 5000;
                    } else {                                               // the 5 V release monitor
                        what = "release notice";
                        ui.stop_fc(g_walk_t += 10);
                    }
                    const int d = walk_switch_diff(ui, b);
                    if (d) {
                        std::printf("  %s survives %s -> %s: rotation %u, %d px\n", what, kWalkDests[a].name, kWalkDests[b].name, unsigned(r), d);
                        ++bad_overlay;
                    }
                    if (overlay == 0) {   // let go, then press each key afresh: the chord mutes its keys until then
                        ui.set_pressed(Button::Ok, false, g_walk_t += 10);
                        ui.set_pressed(Button::Back, false, g_walk_t);
                        for (Button k : {Button::Ok, Button::Back}) { ui.set_pressed(k, true, g_walk_t += 10); ui.set_pressed(k, false, g_walk_t += 10); }
                        ui.tick(g_walk_t += 100);
                    }
                    if (overlay == 1) { ui.configure_rotation(true, r); ui.set_rotation(r, g_walk_t += 10); }   // the gesture locked it
                    if (overlay == 2) for (int n = 0; n < 40; ++n) { g_stub.pm.vbus_mv = 5000; ui.tick(g_walk_t += 100); }
                    g_stub.pm.vbus_mv = 20030;
                }
            }
    }
    CHECK_EQ(bad_overlay, 0);
    ui.set_rotation(0, g_walk_t += 10);
    g_stub = old;
}

// Ui::repaint of an opaque page (Ui::page_opaque / menu_opaque) skips the full-screen clear: the page paints every pixel of
// the content and the strip paints every pixel of its slots. Over a screen of a colour no page uses (whatever was there
// before: the boot QR screen, a lab redraw), the repaint must equal a clean one (a clear, then the repaint), pixel for pixel.
// Pages that are not opaque keep the clear.
void test_repaint_opaque() {
    const auto old = g_stub;
    auto holder = std::make_unique<Ui>();
    Ui &ui = *holder;
    fill_seven();
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.pm.flow = k2::power::Flow::Forward;
    constexpr uint16_t kSentinel = 0xF81F;   // magenta
    constexpr unsigned kScreen = 240u * 240u;
    ui.init(g_walk_t);
    int bad = 0;
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, g_walk_t += 10);
        walk_settle(ui);
        for (unsigned b = 0; b < kWalkN; ++b) {
            walk_open(ui, b);
            k2::lcd::fill(kSentinel);
            const unsigned px0 = g_lcd_pixels, sent0 = g_meter_sent;
            ui.repaint(g_walk_t += 10);
            while (ui.painting()) ui.tick(g_walk_t);
            const unsigned cleared = (g_lcd_pixels - px0) - (g_meter_sent - sent0);   // lcd::fill() pixels are not metered
            const std::vector<uint16_t> got(g_panel, g_panel + kScreen);
            k2::lcd::fill(kBg);
            ui.repaint(g_walk_t);
            while (ui.painting()) ui.tick(g_walk_t);
            int diff = 0;
            for (size_t i = 0; i < got.size(); ++i) diff += got[i] != g_panel[i];
            const unsigned want_cleared = kWalkDests[b].opaque ? 0u : kScreen;
            if (diff || cleared != want_cleared) {
                std::printf("  repaint %s rotation %u: %d px differ from a clean paint, %u px cleared (want %u)\n",
                            kWalkDests[b].name, unsigned(r), diff, cleared, want_cleared);
                ++bad;
            }
        }
    }
    CHECK_EQ(bad, 0);
    ui.set_rotation(0, g_walk_t += 10);
    g_stub = old;
}
}  // namespace

// The PC-link icon (the last cell of the opposite telemetry rail; Home's info row 1 where there is no rail) over every walk
// page, in the four rotations: none, power (aux rail up), host (mounted) and shell (hourglass) each equal a clean paint of
// the same state, differ from each other, and leave None whole again.
namespace {
// Is panel pixel index i on the opposite telemetry rail's 16 px band (the edge opposite the key strip)?
bool in_opp_band(unsigned rot, int i) {
    const int x = i % 240, y = i / 240;
    return rot == 0 ? x < 16 : rot == 1 ? y >= 224 : rot == 2 ? x >= 224 : y < 16;
}

// band_only: the Diag pages print live counters that move between two paints; only the rail band is compared there.
int link_clean_diff(Ui &ui, unsigned rot, bool band_only) {
    const std::vector<uint16_t> got(g_panel, g_panel + 240 * 240);
    k2::lcd::fill(kBg);
    ui.repaint(g_walk_t);
    while (ui.painting()) ui.tick(g_walk_t);
    int diff = 0;
    for (size_t i = 0; i < got.size(); ++i) {
        const int x = int(i) % 240, y = int(i) / 240;
        if (in_opp_band(rot, int(i)) || !band_only) diff += got[i] != g_panel[i];
    }
    return diff;
}

// K2_DUMP=dir: the panel as it is now (tools/panel2png.py makes the renders).
void link_dump(unsigned rot, const char *page, int st, const char *extra) {
    const char *d = std::getenv("K2_DUMP");
    if (!d) return;
    static const char *kName[4] = {"none", "power", "host", "shell"};
    char path[256];
    std::snprintf(path, sizeof path, "%s/k2_pclink_%s%s_r%u_%s.panel", d, page, extra, rot, kName[st]);
    if (FILE *f = std::fopen(path, "wb")) { std::fwrite(g_panel, 2, 240 * 240, f); std::fclose(f); }
}

// Sets the four link states in turn (aux rail, USB host, a shell control command).
void link_drive(Ui &ui, int st) {
    k2::adc::Reading rd; rd.aux_mv = st >= 1 ? 5000 : 0;
    g_stub.adc = rd;
    g_stub.usb_configured = st >= 2;
    if (st == 3) ui.shell_control(g_walk_t += 10);
    for (int k = 0; k < 12; ++k) ui.tick(g_walk_t += 120);
    walk_settle(ui);
}

void test_pc_link_icon() {
    using k2::pclink::State;
    const auto old = g_stub;
    auto holder = std::make_unique<Ui>();
    Ui &ui = *holder;
    fill_seven();
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.pm.flow = k2::power::Flow::Forward;
    g_stub.adc.reset(); g_stub.usb_configured = false;
    ui.init(g_walk_t);
    int bad = 0;
    // The ring view (the boot state, Back dim-grounded) and a held Back key: both grounds repaint whole in every state.
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, g_walk_t += 10);
        walk_settle(ui);
        if (!(ui.session().flags & k2::kSessionRingView)) { std::printf("  link ring r%u: not the ring view\n", unsigned(r)); ++bad; }
        for (int st = 0; st < 4; ++st) {
            link_drive(ui, st);
            const int d = link_clean_diff(ui, r, ui.uses_opp_rail());
            if (d) { std::printf("  link ring r%u st%d: %d px differ from a clean paint\n", unsigned(r), st, d); ++bad; }
            link_dump(r, "ring", st, "");
        }
        link_drive(ui, 0);
    }
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, g_walk_t += 10);
        walk_settle(ui);
        for (unsigned b = 0; b < kWalkN; ++b) {
            const bool live_page = std::strcmp(kWalkDests[b].name, "Diag") == 0 || std::strcmp(kWalkDests[b].name, "Diagnosis") == 0;
            g_stub.adc.reset(); g_stub.usb_configured = false;
            walk_open(ui, b);
            for (int k = 0; k < 4; ++k) ui.tick(g_walk_t += 120);
            walk_settle(ui);
            std::vector<uint16_t> shot[4];
            const State want[4] = {State::None, State::Power, State::Host, State::Shell};
            const bool rail = ui.uses_opp_rail();                  // the icon rides on the rail, or in Home's info row 1
            const bool home = std::strcmp(kWalkDests[b].name, "Home") == 0;
            for (int st = 0; st < 4; ++st) {
                link_drive(ui, st);   // 12 ticks: a page samples the USB rows on its own beat
                if (ui.pc_link() != want[st]) {
                    std::printf("  link %s r%u: state %d, want %d\n", kWalkDests[b].name, unsigned(r), int(ui.pc_link()), int(want[st]));
                    ++bad;
                }
                shot[st].assign(g_panel, g_panel + 240 * 240);
                const int d = link_clean_diff(ui, r, live_page);
                if (home || std::strcmp(kWalkDests[b].name, "Lines") == 0) link_dump(r, kWalkDests[b].name, st, "");
                if (d) { std::printf("  link %s r%u st%d: %d px differ from a clean paint\n", kWalkDests[b].name, unsigned(r), st, d); ++bad; }
            }
            // Each state paints something the one before did not: in the rail band (the page beside it may move on its own), or
            // on Home anywhere. A page with no rail and no Home info row (hides_strip) shows no icon.
            // Home's sweep moves between two shots, so only its portrait rotations (info row 1 at the bottom / top) are counted.
            for (int st = 1; st < 4 && (rail || (home && (r & 1) == 0)); ++st) {
                const auto in_home_info = [r](int i) { const int x = i % 240, y = i / 240; return r == 0 ? (x < 224 && y >= 196) : (x >= 16 && y < 44); };
                const int d = [&] { int n = 0; for (size_t i = 0; i < shot[st].size(); ++i) n += (rail ? in_opp_band(r, int(i)) : in_home_info(int(i))) && shot[st][i] != shot[st - 1][i]; return n; }();
                if (d < 12 || d > (rail ? 16 * 70 : 44 * 224)) { std::printf("  link %s r%u: state %d vs %d changed %d px\n", kWalkDests[b].name, unsigned(r), st, st - 1, d); ++bad; }
            }
            // Unplugged: the icon is gone and the strip is whole again.
            { k2::adc::Reading rd; rd.aux_mv = 0; g_stub.adc = rd; }   // an unknown reading would keep the last verdict
            g_stub.usb_configured = false;
            for (int k = 0; k < 60; ++k) ui.tick(g_walk_t += 120);
            walk_settle(ui);
            if (ui.pc_link() != State::None || link_clean_diff(ui, r, live_page) != 0) { std::printf("  link %s r%u: not whole after unplug\n", kWalkDests[b].name, unsigned(r)); ++bad; }
        }
    }
    CHECK_EQ(bad, 0);
    ui.set_rotation(0, g_walk_t += 10);
    g_stub = old;
}

// Distance along the bezel from the female-port end (where slot 0 title always sits):
// Rot 0 (Left): y=239..0; Rot 1 (Bottom): x=239..0; Rot 2 (Right): y=0..239; Rot 3 (Top): x=0..239.
int rail_reading_pos(unsigned rot, int i) {
    const int x = i % 240, y = i / 240;
    return rot == 0 ? 239 - y : rot == 1 ? 239 - x : rot == 2 ? y : x;
}

// The 1 px line against the content: accent along the title cell, a hairline elsewhere (the readouts' spots are accent too).
bool on_rail_divider(unsigned rot, int i) {
    const int x = i % 240, y = i / 240;
    return rot == 0 ? x == 15 : rot == 1 ? y == 224 : rot == 2 ? x == 224 : y == 15;
}

void test_rail_reading_order() {
    const auto old = g_stub;
    auto holder = std::make_unique<Ui>();
    Ui &ui = *holder;
    fill_seven();
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456;
    g_stub.pm.flow = k2::power::Flow::Forward;
    g_stub.adc.reset(); g_stub.usb_configured = false;
    ui.init(g_walk_t);
    int bad = 0, seen = 0;
    for (uint8_t r = 0; r < 4; ++r) {
        ui.set_rotation(r, g_walk_t += 10);
        walk_settle(ui);
        for (unsigned b = 0; b < kWalkN; ++b) {
            walk_open(ui, b);
            for (int k = 0; k < 4; ++k) ui.tick(g_walk_t += 120);
            walk_settle(ui);
            if (!ui.uses_opp_rail()) continue;
            if (ui.current_opp_rail().title.size() > 8 || ui.current_opp_rail().title.empty()) {   // the rail names are 1..8 characters
                std::printf("  rail %s r%u: title \"%s\"\n", kWalkDests[b].name, unsigned(r), std::string(ui.current_opp_rail().title).c_str());
                ++bad;
            }
            int lo = 1000, hi = -1;
            for (int i = 0; i < 240 * 240; ++i)
                if (in_opp_band(r, i) && on_rail_divider(r, i) && g_panel[i] == kAccent) { lo = std::min(lo, rail_reading_pos(r, i)); hi = std::max(hi, rail_reading_pos(r, i)); }
            if (hi < 0) continue;   // the ring view dims the title: no accent ground to measure
            ++seen;
            if (lo != 0 || hi != 53) { std::printf("  rail %s r%u: title cell spans %d..%d, want 0..53\n", kWalkDests[b].name, unsigned(r), lo, hi); ++bad; }
        }
    }
    CHECK_EQ(bad, 0);
    CHECK_EQ(seen > 4 * 8, true);
    ui.set_rotation(0, g_walk_t += 10);
    g_stub = old;
}
}  // namespace

int main() {
    setup_stubs();
    k2::g_missing_glyphs = 0;
    g_stub.pm.vbus_mv = 20000;                       // a live charger, so the link stays attached
    static Ui ui;
    ui.init(1000); ui.set_rotation(0, 1000);
    test_page(ui, 0, "home");
    test_page(ui, static_cast<uint8_t>(Page::ChargerTest), "chargertest");
    test_page(ui, kPdPage, "pd");
    test_page(ui, kDiagPage, "diag");
    test_page(ui, static_cast<uint8_t>(Page::Lines), "lines");
    test_page(ui, static_cast<uint8_t>(Page::Lines), "tools");
    // Power-flow arrow glyphs (UTF-8 in the 24 px font) survive the strip-wise capture.
    g_stub.pm.current_ma = -1520; g_stub.pm.power_mw = -30456; g_stub.pm.flow = k2::power::Flow::Reverse;
    test_page(ui, 0, "home_reverse");
    g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = k2::power::Flow::Idle;
    test_page(ui, 0, "home_idle");
    g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456; g_stub.pm.flow = k2::power::Flow::Forward;
    test_page(ui, 0, "home_forward");
    ui.goto_page(0, 5000);
    ui.set_pressed(k2::Button::Ok, true, 5000);
    ui.set_pressed(k2::Button::Back, true, 5000);
    ui.tick(5100);
    ui.tick(7000);                                                  // OK + Back held 2 s: "Reboot in 1"
    CHECK_EQ(ui.hold_card_visible() ? 1 : 0, 1);
    {   // The page beneath is frozen while the card shows, so only the card itself is checked here.
        std::vector<uint16_t> direct(g_panel, g_panel + 240 * 240);
        int orange = 0, frame = 0;   // Fieldbook: the orange card inside a 2 px ink frame
        for (int y = 70; y < 154; y++)
            for (int x = 10; x < 214; x++) {
                orange += direct[y * 240 + x] == k2::kCaution;
                frame += direct[y * 240 + x] == k2::kInk;
            }
        CHECK_EQ(orange > 195 * 60, 1);
        CHECK_EQ(frame >= 2 * (200 + 84) * 2 - 16, 1);
        dump_ppm("host-build/k2_home_reboot_hold_direct.ppm", direct.data());
    }
    ui.set_pressed(k2::Button::Ok, false, 7100);
    ui.set_pressed(k2::Button::Back, false, 7100);
    for (k2::Button k : {k2::Button::Ok, k2::Button::Back}) { ui.set_pressed(k, true, 7110); ui.set_pressed(k, false, 7120); }
    ui.tick(7200);
    test_page(ui, 0, "home_novbus");
    g_stub.pm_online = false;
    test_page(ui, 0, "home_error");
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456; g_stub.pm.flow = k2::power::Flow::Forward;
    g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = k2::power::Flow::Idle;   // not inline from here on
    ui.tick(5200);
    // Large counters that carry into new digits (and wrap) while the capture bumps TX: still one value.
    k2::usb::stats.log_sent = 99990; k2::usb::stats.log_dropped = 4294967290u; k2::usb::stats.resets = 12345;
    test_page(ui, kDiagPage, "diag_big");
    k2::usb::stats.log_sent = 4294967200u;
    test_page(ui, kDiagPage, "diag_huge");
    // PD page with 7 PDOs: two-line rows scroll through the source order.
    fill_seven();
    test_page(ui, kPdPage, "pd7");
    g_stub.contract = pd_request(4, 20000, 5000);                    // asks 5 A of a 5 A PDO: matches
    test_page(ui, kPdPage, "match7");
    g_stub.contract = pd_request(2, 9000, 4000);                      // wants more than PDO2 gives
    test_page(ui, kPdPage, "match_limited");
    g_stub.contract = pd_request(9, 20000, 3000);                     // position beyond the offer
    test_page(ui, kPdPage, "match_outside");
    // Sink caps seen (9 V 3 A and 15 V 4 A): the sink column judges every offer, the request row is linked.
    g_stub.contract = pd_request(3, 15000, 3000);
    g_stub.sink_seen.valid = true;
    g_stub.sink_seen.n = 2;
    g_stub.sink_seen.raw[0] = (uint32_t(9000 / 50) << 10) | uint32_t(3000 / 10);
    g_stub.sink_seen.raw[1] = (uint32_t(15000 / 50) << 10) | uint32_t(4000 / 10);
    test_page(ui, kPdPage, "match_sink_caps");
    g_stub.sink_seen = {};
    g_stub.contract = {};
    {   // The sink's wants list: the Pixel's three PDOs (hardware) against a 67 W charger, then the no-list case.
        const auto saved_caps = g_stub.caps;
        g_stub.session++;                                            // a new charger: the offers book starts over
        g_stub.caps.num_pdos = 5;
        g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
        g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
        g_stub.caps.pdos[2] = {pd::PdoType::Fixed, 0, 15000, 15000, 3000, 45000};
        g_stub.caps.pdos[3] = {pd::PdoType::Fixed, 0, 20000, 20000, 3350, 67000};
        g_stub.caps.pdos[4] = {pd::PdoType::Pps, 0, 3300, 11000, 5500, 60500};
        g_stub.contract = pd_request(2, 9000, 3000);
        g_stub.sink_seen.valid = true;
        g_stub.sink_seen.n = 3;
        g_stub.sink_seen.raw = {0x3601912C, 0x0002D12C, 0xC0DC323C, 0, 0, 0, 0};
        test_page(ui, kPdPage, "wants_pixel_sniffed");
        g_stub.sink_seen = {};                                       // the same list, asked for by Identify in this attach
        g_stub.ident.ok_mask = uint8_t(1u << int(pd::IdStep::SinkCap));
        g_stub.ident.num_sink_pdos = 3;
        g_stub.ident.sink_pdos = {0x3601912C, 0x0002D12C, 0xC0DC323C, 0, 0, 0, 0};
        g_stub.ident_current = true;
        test_page(ui, kPdPage, "wants_pixel_identify");
        g_stub.ident_current = false;                                // an earlier attach: not this device's list
        test_page(ui, kPdPage, "wants_none");
        const int ids = g_stub.identifies;
        ui.on_button(Button::Ok, ButtonEvent::Short, 6500);          // OK opens the Source pop-up (Identify lives on the Sink tab)
        CHECK_EQ(g_stub.identifies, ids);
        ui.on_button(Button::Back, ButtonEvent::Short, 6510);        // BACK closes the pop-up
        g_stub.ident = {};
        g_stub.session++;
        g_stub.caps = saved_caps;
        g_stub.contract = {};
    }
    {   // Caps missed: PD traffic (or an inline sink) means a PD source, not "Type-C only".
        const auto saved_caps = g_stub.caps;
        g_stub.session++;
        g_stub.caps.num_pdos = 0; g_stub.caps.valid = false;
        g_stub.pd_traffic = true;
        test_page(ui, kPdPage, "pd_active_nocaps");
        CHECK_EQ(match_live(ui.link()).typec_ma, 0u);
        g_stub.pd_traffic = false;
        g_stub.session++;
        g_stub.caps = saved_caps;
    }
    CHECK_EQ(ui.list_state().overflows(), 0);
    test_page(ui, kDiagPage, "diag_top");
    // EPR source: 11 rows, scrolled to the end so the two-digit positions are on screen.
    fill_epr();
    test_page(ui, kPdPage, "pd_epr_0");                     // the draw picks up the new row count
    test_page(ui, kPdPage, "pd_epr_max");
    g_stub.caps.num_pdos = 3; g_stub.caps.epr = false;
    {   // Connection > Cable with nothing read: the empty state, a charger on the cable (listen only), the listen window, the scan.
        const auto saved = g_stub.em;
        const auto saved_vbus = g_stub.pm.vbus_mv;
        g_stub.pm.vbus_mv = 0;
        g_stub.em = {};
        ui.goto_page(kPdPage + 1, 32100);
        ui.tick(32105);
        test_screen(ui, "conn_cable_empty", 32200);
        g_stub.pm.vbus_mv = 5000;                                      // a charger supplies the cable: listen only
        ui.tick(32300);
        test_screen(ui, "conn_cable_empty_sniff", 32400);
        const bool saved_result = g_stub.scan_result;
        g_stub.scan_result = false;                                    // nothing heard: the listen window opens
        ui.run_action(Action::EmarkerScan, 32500);
        ui.tick(32520);
        test_screen(ui, "conn_cable_listen", 32600);
        ui.tick(32500 + 5200);                                         // the window ends without a reply
        test_screen(ui, "conn_cable_quiet", 37800);
        g_stub.scan_result = saved_result;
        g_stub.pm.vbus_mv = 0;
        ui.tick(33015);
        g_ui_for_hook = &ui;
        g_stub.on_scan = [] { test_screen(*g_ui_for_hook, "conn_cable_scan", 33100); };   // the scan's own screen
        ui.run_action(Action::EmarkerScan, 33020);
        g_stub.on_scan = nullptr;
        g_stub.em = saved;
        g_stub.pm.vbus_mv = saved_vbus;
    }
    // E-marker page with the full cable decode (active, Thunderbolt, VDO 2).
    g_stub.em.is_active = true; g_stub.em.epr_capable = true; g_stub.em.sop = 1; g_stub.em.spec_rev = 2;
    g_stub.em.vdo_version = 3; g_stub.em.latency_str = "10-20 ns (~2 m)"; g_stub.em.termination_str = "Active, one end";
    g_stub.em.vdo2_valid = true; g_stub.em.max_temp_c = 60; g_stub.em.shutdown_temp_c = 70; g_stub.em.u3_power = 2;
    g_stub.em.usb4_supported = true; g_stub.em.usb_lanes = 2; g_stub.cable_tb = true; g_stub.em.num_vdos = 6;
    // The earlier 1.5 A reading made the link inline (sticky); a replug clears it.
    g_stub.pm.vbus_mv = 5000;                         // 5 V, nothing inline above that
    ui.debug_link(false, 8800); ui.debug_link(true, 8850);
    ui.run_action(Action::PdRescan, 8860);            // drops the debug hold
    g_stub.caps.rx_count++;
    ui.tick(8900);
    CHECK_EQ(ui.link().inline_mode(), 0);
    g_stub.em.valid = true;
    ui.goto_page(kPdPage + 1, 9000);                       // Connection > Cable: the stub holds the cable above
    ui.tick(9050);
    test_screen(ui, "conn_cable_full", 9200);
    CHECK_EQ(footer_painted(), 1);                         // the fact line is painted
    ui.on_button(Button::Back, ButtonEvent::Long, 9300);   // Cable Actions sub-page
    test_screen(ui, "conn_cable_actions", 9400);
    ui.on_button(Button::Back, ButtonEvent::Long, 9500);   // back to Cable Info sub-page
    // Cable swap: CC gone for more than 300 ms, then back. The scan data stays, dimmed, with LAST.
    ui.tick(10000);
    g_stub.cc = 0;
    ui.tick(10100); ui.tick(10500);
    g_stub.cc = 1;
    ui.tick(10600);
    CHECK_EQ(ui.link().cable_stale(), 1);
    test_screen(ui, "conn_cable_stale", 10700);
    // Charger unplugged: the PD list empties (no LAST, no age); Home keeps its own LAST pill.
    ui.debug_link(false, 11000);
    CHECK_EQ(ui.link().charger_stale(), 1);
    test_page(ui, kPdPage, "pd_detached");
    test_page(ui, 0, "home_unplugged");
    ui.debug_link(true, 12000);
    ui.tick(12100);
    CHECK_EQ(ui.link().charger_stale(), 0);
    // PD trigger step wizard: OFFER, VOLTAGE (PPS only), CURRENT, CONFIRM, then the LIVE card.
    fill_seven();
    g_stub.sink = {};
    {
        uint32_t t = 13000;
        auto press = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t); t += 100; };
        const int req0 = g_stub.requests, rel0 = g_stub.releases;
        test_menu(ui, Menu::PdTrigger, "wiz_offer");
        check_title_intact("wiz_offer", 12, 4);   // "1/3 PD offer", the kit bar text starts at x 4
        press(Button::Plus);                                   // 9 V fixed
        test_screen(ui, "wiz_offer_fixed9", t); t += 200;
        press(Button::Ok);                                     // fixed: VOLTAGE is skipped
        test_screen(ui, "wiz_current_fixed", t); t += 200;
        press(Button::Minus);                                  // 50 mA down
        press(Button::Plus);
        press(Button::Ok);
        test_screen(ui, "wiz_confirm_fixed9", t); t += 200;
        press(Button::Ok);                                     // above 5 V: armed, nothing sent yet
        CHECK_EQ(g_stub.requests - req0, 0);
        test_screen(ui, "wiz_confirm_armed", t); t += 200;
        press(Button::Ok);                                     // second press sends
        CHECK_EQ(g_stub.requests - req0, 1);
        CHECK_EQ(int(g_stub.last_choice.pos), 2);
        {   // LIVE states from the sink engine
            using k2::pd::SinkState;
            g_stub.sink = {}; g_stub.sink.state = SinkState::Requesting;
            g_stub.sink.pos = 2; g_stub.sink.mv = 9000; g_stub.sink.ma = 3000;
            test_screen(ui, "wiz_live_requesting", t); t += 200;
            g_stub.sink.state = SinkState::Transition;
            test_screen(ui, "wiz_live_accepted", t); t += 200;
            g_stub.sink.state = SinkState::Ready; g_stub.sink.held = true;
            test_screen(ui, "wiz_live_psrdy", t); t += 200;
            g_stub.sink.hard_resets = 2; g_stub.sink.result = k2::pd::SinkResult::HardReset;
            test_screen(ui, "wiz_live_hardreset", t); t += 200;
            g_stub.sink.hard_resets = 0; g_stub.sink.held = false; g_stub.sink.state = SinkState::Failed;
            g_stub.sink.result = k2::pd::SinkResult::Rejected;
            test_screen(ui, "wiz_live_rejected", t); t += 200;
            g_stub.sink.held = true; g_stub.sink.state = SinkState::Ready; g_stub.sink.result = k2::pd::SinkResult::Ok;
        }
        press(Button::Back);                                   // BACK from LIVE releases to 5 V
        CHECK_EQ(g_stub.releases - rel0, 1);
        test_screen(ui, "wiz_back_from_live", t); t += 200;    // back at CONFIRM
        press(Button::Back);                                   // CURRENT
        press(Button::Back);                                   // OFFER (fixed: no VOLTAGE)
        press(Button::Back);                                   // exits: a menu over Lines belongs to 7 TOOLS, shown in the ring
        CHECK_EQ(static_cast<int>(ui.menu()), static_cast<int>(Menu::Tools));
        CHECK_EQ(ui.ring_view(), true);
        g_stub.sink = {};
    }
    {   // PPS path: OFFER on the 3.3-11 V PPS, VOLTAGE with coarse steps, CURRENT, CONFIRM
        uint32_t t = 15000;
        auto press = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t); t += 100; };
        const int req0 = g_stub.requests;
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t); ui.push_menu(Menu::PdTrigger, t + 50); t += 100;
        for (int i = 0; i < 4; i++) press(Button::Plus);       // PDO 5: PPS 3.3-11 V
        test_screen(ui, "wiz_offer_pps", t); t += 200;
        press(Button::Ok);
        test_screen(ui, "wiz_voltage_pps", t); t += 200;
        press(Button::Minus, ButtonEvent::Long);               // coarse: 1 V
        test_screen(ui, "wiz_voltage_pps_coarse", t); t += 200;
        press(Button::Minus);                                  // 20 mV
        press(Button::Ok);
        test_screen(ui, "wiz_current_pps", t); t += 200;
        press(Button::Minus, ButtonEvent::Long);
        press(Button::Ok);
        test_screen(ui, "wiz_confirm_pps", t); t += 200;
        press(Button::Back);                                   // one step back: CURRENT
        test_screen(ui, "wiz_back_to_current", t); t += 200;
        press(Button::Ok);
        press(Button::Ok);                                     // armed (above 5 V) or sent
        press(Button::Ok);
        CHECK_EQ(g_stub.requests - req0, 1);
        CHECK_EQ(int(g_stub.last_choice.pos), 5);
        g_stub.sink = {};
        ui.goto_page(static_cast<uint8_t>(Page::Home), t + 100);
    }
    {   // A refused send, a dimmed offer (cap) and the scrolled EPR list
        uint32_t t = 17000;
        auto press = [&](Button b, ButtonEvent e = ButtonEvent::Short) { ui.on_button(b, e, t); t += 100; };
        g_stub.request_err = k2::pd::Err::Busy;
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t); ui.push_menu(Menu::PdTrigger, t + 50); t += 100;
        press(Button::Ok); press(Button::Ok);                  // 5 V fixed: CONFIRM
        press(Button::Ok);
        test_screen(ui, "wiz_confirm_refused", t); t += 200;
        g_stub.request_err = k2::pd::Err::Ok;
        ui.goto_page(static_cast<uint8_t>(Page::Home), t);
        fill_epr();
        t += 100;
        ui.goto_page(static_cast<uint8_t>(Page::Lines), t); ui.push_menu(Menu::PdTrigger, t + 50); t += 100;
        for (int i = 0; i < 9; i++) press(Button::Plus);
        test_screen(ui, "wiz_offer_scroll", t); t += 200;
        ui.goto_page(static_cast<uint8_t>(Page::Home), t);
        fill_seven();
    }
    test_page(ui, kPdPage + 2, "conn_sink_idle");
    {   // Running: the status bar carries the progress
        g_stub.ident.state = k2::pd::IdState::Running; g_stub.ident.ok_mask = 0x03;
        test_screen(ui, "conn_sink_identify_running", 13900);
        CHECK_EQ(footer_painted(), 1);
        g_stub.ident = {};
    }
    {   // A live sink on the other port: Identify is refused on the first press, the status bar says so
        const auto saved = g_stub.pm;
        g_stub.pm.vbus_mv = 20000; g_stub.pm.current_ma = 1500; g_stub.pm.power_mw = 30000;
        g_stub.pm.flow = k2::power::Flow::Forward;
        ui.run_action(Action::PdRescan, 13940);   // drops the forced link: the readings decide
        for (uint32_t t = 13950; t <= 14350; t += 100) ui.tick(t);
        CHECK_EQ(ui.link().inline_mode(), 1);
        g_stub.identifies = 0;
        g_stub.iq_starts = 0;
        ui.on_button(Button::Ok, ButtonEvent::Short, 14355);   // Ask device inline: arms confirm ("OK again: resets link")
        CHECK_EQ(g_stub.identifies, 0);
        CHECK_EQ(g_stub.iq_starts, 0);
        test_screen(ui, "conn_sink_refused", 14360);
        g_stub.pm = saved;
        ui.debug_link(false, 14370); ui.debug_link(true, 14380);   // a replug clears the sticky inline state
        ui.tick(14390); ui.tick(14395);
    }
    {   // Identify result: an iPad, answered, with a sink PDO and two SVIDs, one step unanswered
        g_stub.sink_vdm.identity.valid = true; g_stub.sink_vdm.identity.vid = 0x05AC; g_stub.sink_vdm.identity.pid = 0x1A2B;
        g_stub.sink_vdm.identity.vendor = "Apple"; g_stub.sink_vdm.identity.model = "iPad Air 5";
        g_stub.sink_vdm.num_svids = 2; g_stub.sink_vdm.svids[0] = 0x05AC; g_stub.sink_vdm.svids[1] = 0x8087;
        g_stub.sink_vdm.identity.id_header = 0xC0000000u | (2u << 27);   // USB host+device, peripheral
        g_stub.ident.state = k2::pd::IdState::Done; g_stub.ident.ok_mask = 0x1F; g_stub.ident.skipped_mask = 0x24;
        g_stub.ident.revision = 0x30000000;
        g_stub.ident.num_sink_pdos = 1; g_stub.ident.sink_pdos[0] = (uint32_t(400) << 10) | 150;
        test_screen(ui, "conn_sink_result", 14500);
        CHECK_EQ(footer_painted(), 1);                       // fact line
        g_stub.sink_vdm = {}; g_stub.ident = {};
    }
    {   // Aborted names its reason: "Aborted: unplugged" runs well past the 7 characters of a bare "Aborted"
        ui.on_button(Button::Ok, ButtonEvent::Short, 14740);   // pop-up
        ui.on_button(Button::Ok, ButtonEvent::Short, 14745);   // Identify: the page now follows its progress
        g_stub.ident.state = k2::pd::IdState::Aborted; g_stub.ident.why = k2::pd::IdWhy::Detached;
        ui.tick(14755);
        test_screen(ui, "conn_sink_aborted", 14760);
        int ink = 0;
        for (int y = 222; y < 240; y++) for (int x = 100; x < 150; x++) ink += g_panel[y * 240 + x] != k2::kBar;
        CHECK_EQ(ink > 0, 1);
        g_stub.ident = {};
    }
    {   // Identify with nobody attached: no Rp on either CC, VBUS 0. Refused before sending, the footer says so.
        const auto saved_pm = g_stub.pm;
        const auto saved_adc = g_stub.adc;
        g_stub.pm = {}; g_stub.pm.vbus_mv = 0;
        g_stub.adc = k2::adc::Reading{};
        g_stub.identifies = 0;
        ui.debug_link(false, 14770);
        ui.tick(14800);
        ui.tick(14805);
        CHECK_EQ(int(ui.identify(14810)), int(Ui::IdResult::NoDevice));
        CHECK_EQ(g_stub.identifies, 0);                              // nothing was transmitted
        ui.tick(14815);
        ui.on_button(Button::Ok, ButtonEvent::Short, 14817);     // Ask device with no device: status bar names why
        test_screen(ui, "conn_sink_nodevice", 14820);
        int ink = 0;
        for (int y = 222; y < 240; y++) for (int x = 0; x < 218; x++) ink += g_panel[y * 240 + x] != k2::kBar;
        CHECK_EQ(ink > 0, 1);
        g_stub.pm = saved_pm; g_stub.adc = saved_adc;
    }
    {   // FC staged input: protocol list, draft/coarse, exact review, live retarget, cleanup.
        const auto saved = g_stub.pm;
        const auto saved_sink = g_stub.sink;
        const auto saved_caps = g_stub.caps;
        g_stub.caps = {};
        g_stub.sink = {};
        g_stub.pm.vbus_mv = 5010; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0;
        g_stub.pm.flow = k2::power::Flow::Forward;
        ui.debug_link(false, 14900); ui.debug_link(true, 14910);
        test_menu(ui, Menu::Trigger, "fc_setup");
        check_title_intact("fc_setup", 10);
        CHECK_EQ(count_colours(kOx, 2, 224, 112, {k2::kFocusT}) > 40, true); // selected QC2 row
        CHECK_EQ(count_colours(kOx, 2, kOx + 3, 112, {k2::kFocus}) > 0, true);
        uint32_t t = 15000;
        auto key = [&](Button b, ButtonEvent p = ButtonEvent::Short) { ui.on_button(b, p, t += 100); };
        key(Button::Plus);                            // QC3
        key(Button::Ok);
        test_screen(ui, "fc_edit", t += 100);
        CHECK_EQ(count_colours(6, 118, 150, 148, {k2::kVolt}) > 100, true);   // the big draft number
        key(Button::Plus, ButtonEvent::Long);           // one 1V draft change
        test_screen(ui, "fc_edit_coarse", t += 100);
        key(Button::Minus, ButtonEvent::Long);          // back to 9V
        key(Button::Ok);
        test_screen(ui, "fc_review", t += 100);
        CHECK_EQ(count_colours(kOx + 8, 164, 224 - 8, 216, {k2::kTicketFrame}) > 0, true);
        CHECK_EQ(count_colours(kOx + 8, 164, 224 - 8, 216, {k2::kTicket}) > 100, true);
        key(Button::Ok);
        test_screen(ui, "fc_armed", t += 100);
        CHECK_EQ(count_colours(kOx + 8, 164, 224 - 8, 216, {k2::kCaution}) > 100, true);
        CHECK_EQ(count_colours(kOx, 214, 224, 216, {k2::kBg}) > 20, true);
        key(Button::Ok);
        test_screen(ui, "fc_requesting", t += 100);
        g_stub.fc_state = static_cast<int>(k2::fc::State::Active); g_stub.fc_proto = static_cast<int>(k2::fc::Proto::Qc3);
        g_stub.fc_target_mv = 9000;
        const int vb[] = {5010, 5010, 5010, 6000, 7500, 9020, 9020, 9000, 8400, 9020, 9020, 9010};
        for (int mv : vb) { g_stub.pm.vbus_mv = mv; ui.tick(t += 300); }
        test_screen(ui, "fc_run", t += 100);
        CHECK_EQ(count_colours(kOx + 6, 110, 224, 218, {k2::kVolt}) > 40, true);
        key(Button::Plus);
        test_screen(ui, "fc_live_edit", t += 100);
        CHECK_EQ(count_colours(kOx + 72, 62, kOx + 202, 84, {k2::kVolt}) > 10, true); // HELD
        CHECK_EQ(count_colours(kOx + 72, 42, kOx + 202, 62, {k2::kVolt}) > 10, true);  // MEASURED
        key(Button::Ok);
        test_screen(ui, "fc_live_review", t += 100);
        key(Button::Ok); key(Button::Ok);
        key(Button::Minus);
        test_screen(ui, "fc_live_edit_down", t += 100);
        key(Button::Back, ButtonEvent::Long);
        test_screen(ui, "fc_releasing", t += 100);
        CHECK_EQ(count_colours(kOx, 2, 224, 40, {k2::kCaution}) > 20, true);
        key(Button::Back);
        test_screen(ui, "fc_release_after_exit", t += 100);
        CHECK_EQ(ui.ports_busy(), true);
        g_stub.pm.vbus_mv = 5000;
        for (int n = 0; n < 6; ++n) ui.tick(t += 100);
        CHECK_EQ(ui.ports_busy(), false);
        ui.push_menu(Menu::Trigger, t += 100);
        test_screen(ui, "fc_safe", t += 100);
        key(Button::Minus);                            // QC3 -> QC2
        key(Button::Minus);                            // QC2 -> SCAN
        key(Button::Ok); key(Button::Ok); key(Button::Ok);
        g_stub.fc_scanning = true; g_stub.fc_scan_step = 2;
        g_stub.fc_scan_res = {{k2::fc::Proto::Fcp, k2::fc::Outcome::Rejected, 0}, {k2::fc::Proto::Scp, k2::fc::Outcome::Accepted, 5020}};
        test_screen(ui, "fc_scanning", t += 100);
        g_stub.fc_scanning = false; g_stub.fc_scan_step = 0;
        g_stub.fc_scan_res = {{k2::fc::Proto::Fcp, k2::fc::Outcome::Rejected, 0}, {k2::fc::Proto::Scp, k2::fc::Outcome::Rejected, 0},
                              {k2::fc::Proto::Afc, k2::fc::Outcome::Rejected, 0}, {k2::fc::Proto::Qc2, k2::fc::Outcome::Accepted, 9020},
                              {k2::fc::Proto::Qc3, k2::fc::Outcome::Accepted, 5960}, {k2::fc::Proto::Vooc, k2::fc::Outcome::Skipped, 0}};
        test_screen(ui, "fc_scan", t += 100);
        CHECK_EQ(count_colours(kOx + 8, 2, kOx + 20, 24, {k2::kError}) > 0, true);
        CHECK_EQ(count_colours(kOx + 8, 68, kOx + 20, 90, {k2::kOkT}) > 0, true);
        g_stub.fc_scan_res.clear();
        g_stub.pm.vbus_mv = 5000;
        for (int n = 0; n < 6; ++n) ui.tick(t += 100);
        key(Button::Plus);                             // leave result view; QC2
        g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = k2::power::Flow::Idle;
        g_stub.fc_start_fail = static_cast<int>(k2::fc::Fail::NoBand);
        key(Button::Ok); key(Button::Ok); key(Button::Ok); key(Button::Ok);
        test_screen(ui, "fc_refused", t += 100);
        CHECK_EQ(count_colours(kOx, 220, 224, 236, {k2::kError}) > 20, true);
        g_stub.fc_start_fail = 0;
        ui.goto_page(static_cast<uint8_t>(Page::Home), t += 100);
        g_stub.pm = saved; g_stub.sink = saved_sink; g_stub.caps = saved_caps;
    }
    {   // PD trigger refused: no charger on INPUT
        ui.debug_link(false, 20200);
        test_menu(ui, Menu::PdTrigger, "pdtrigger_refused");
        CHECK_EQ(count_colours(kOx, 2, 224, 62, {k2::kError}) > 0, true);
        CHECK_EQ(count_colours(kOx, 220, 224, 236, {k2::kError}) > 0, true);
        ui.debug_link(true, 20300);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 20400);
    }
    // AI recognition: Home widget and the two Lines rows, for a PD source and for a legacy charger.
    fill_seven();
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2;
    g_stub.fc = k2::fastcharge::Protocol::Pending;
    test_page(ui, 0, "home_ai");
    g_stub.fc = k2::fastcharge::Protocol::Dcp5V;
    test_page(ui, static_cast<uint8_t>(Page::Lines), "lines_ai_pd");
    ui.on_button(Button::Plus, ButtonEvent::Short, 5400);
    ui.on_button(Button::Plus, ButtonEvent::Short, 5400);
    test_page(ui, static_cast<uint8_t>(Page::Lines), "lines_ai_pd_end");     // goto_page keeps the scroll offset: the AI rows are in view
    g_stub.caps.num_pdos = 0; g_stub.caps.valid = false;
    g_stub.fc = k2::fastcharge::Protocol::Dcp5V;
    test_page(ui, static_cast<uint8_t>(Page::Lines), "lines_ai_legacy");
    // USB link submenu: everything off, then HID switched on (reboot pending).
    g_stub.usb_stored = {false, false};
    k2::usbcfg::current = {false, false};
    ui.goto_page(static_cast<uint8_t>(k2::Page::Settings), 5400);
    ui.push_menu(k2::Menu::UsbLink, 5401);
    test_screen(ui, "usblink_off", 5410);
    ui.on_button(k2::Button::Ok, k2::ButtonEvent::Short, 5420);
    test_screen(ui, "usblink_hid_pending", 5430);
    CHECK_EQ(g_stub.usb_stored.hid, 1);
    ui.pop_menu(5440);
    k2::usbcfg::current = {true, true};
    g_stub.usb_stored = {};
    // Cable resistance submenu: waiting, idle reference taken, result shown.
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 5100; g_stub.pm.current_ma = 40;
    ui.goto_page(static_cast<uint8_t>(k2::Page::Lines), 5500);
    ui.push_menu(k2::Menu::CableR, 5501);
    test_screen(ui, "cable_wait", 5200);
    {   // Reset visibly does something, an instruction carries no success mark, the table names the load port.
        auto footer = [&] { uint32_t h = 2166136261u; for (int y = 222; y < 240; y++) for (int x = 0; x < 220; x++) h = (h ^ g_panel[y * 240 + x]) * 16777619u; return h; };
        const uint32_t before = footer();
        ui.on_button(Button::Ok, ButtonEvent::Short, 5210);
        ui.tick(5220);
        CHECK_EQ(footer() != before, true);
        g_stub.pm.current_ma = 400;                                              // loaded already: "Unload, then add 1A"
        ui.on_button(Button::Ok, ButtonEvent::Short, 5230);
        ui.tick(6910);
        int ok_px = 0;
        for (int y = 222; y < 240; y++) for (int x = 0; x < 20; x++) ok_px += g_panel[y * 240 + x] == k2::kOk;
        CHECK_EQ(ok_px, 0);
        int port_px = 0;   // third row: "load on top" in dim ink at the value column
        for (int y = 55; y < 80; y++) for (int x = kOx + 56; x < kOx + 120; x++) port_px += g_panel[y * 240 + x] == k2::kDim;
        CHECK_EQ(port_px > 0, 1);
        g_stub.pm.current_ma = 40;
    }
    ui.tick(5600);
    g_stub.pm.vbus_mv = 4900; g_stub.pm.current_ma = -2050;
    ui.tick(5700);
    test_screen(ui, "cable_result", 5200);
    {   // a receipt: no rules between the rows, no card fill anywhere in the body
        CHECK_EQ(g_panel[2 * 240 + kOx + 100], k2::kBg);
        CHECK_EQ(g_panel[(2 + 3 * 26) * 240 + kOx + 2], k2::kBg);
        int card = 0;
        for (int y = 24; y < 222; y++) for (int x = 0; x < 220; x++) card += g_panel[y * 240 + x] == k2::kSurface;
        CHECK_EQ(card, 0);
        int ok_cell = 0, word = 0, scale = 0;   // the excellent grade: a plain dim word right of the figure (no pill), first segment lit
        for (int y = 93; y < 121; y++) for (int x = kOx + 150; x < kOx + 206; x++) { ok_cell += g_panel[y * 240 + x] == k2::kOkT; word += g_panel[y * 240 + x] == k2::kDim; }
        for (int x = kOx + 8; x < kOx + 74; x++) scale += g_panel[145 * 240 + x] == k2::kOk;
        CHECK_EQ(ok_cell, 0);
        CHECK_EQ(word > 20, 1);
        CHECK_EQ(scale, 66);
        CHECK_EQ(g_panel[145 * 240 + kOx + 100], k2::kRule);
    }
    CHECK_EQ(footer_painted(), 1);                         // fact line
    g_stub.pm.vbus_mv = 4300; g_stub.pm.current_ma = -4050;
    ui.tick(5800);
    test_screen(ui, "cable_poor", 5200);
    {   // Fair has no verdict style: the badge is a solid caution cell and the middle scale segment is lit.
        ui.on_button(Button::Ok, ButtonEvent::Short, 5805);   // clear the latched point, retake idle, then 400 mohm at 2 A
        g_stub.pm.vbus_mv = 5100; g_stub.pm.current_ma = 40;
        ui.tick(5806);
        g_stub.pm.vbus_mv = 4300; g_stub.pm.current_ma = -2000;
        ui.tick(5810);
        test_screen(ui, "cable_fair", 5200);
        int badge = 0;
        for (int y = 93; y < 121; y++) for (int x = kOx + 150; x < kOx + 198; x++) badge += g_panel[y * 240 + x] == k2::kCaution;
        CHECK_EQ(badge > 1000, 1);
        CHECK_EQ(g_panel[145 * 240 + kOx + 100], k2::kCaution);
        g_stub.pm.vbus_mv = 4300; g_stub.pm.current_ma = -4050;
        ui.tick(5820);
    }
    // Kelvin mode ([+]): no sense fixture (floating pins read 0 V), then the fixture reading, then back to passive.
    ui.on_button(Button::Plus, ButtonEvent::Short, 5850);
    CHECK_EQ(static_cast<int>(ui.cable_mode()), static_cast<int>(k2::cable_r::Mode::Kelvin));
    g_stub.pm.vbus_mv = 5100; g_stub.pm.current_ma = 1000;
    g_stub.adc = k2::adc::Reading{};
    ui.tick(5860);
    test_screen(ui, "cable_kelvin_nofix", 5200);
    g_stub.adc->cc1_mv = 5000; g_stub.adc->cc2_mv = 5120; g_stub.adc->dm_mv = 5070;   // 120 mohm = 50 + 70 at 1 A
    ui.tick(5870);
    test_screen(ui, "cable_kelvin", 5200);
    CHECK_EQ(ui.kelvin().has_value(), true);
    ui.on_button(Button::Plus, ButtonEvent::Short, 5890);
    CHECK_EQ(static_cast<int>(ui.cable_mode()), static_cast<int>(k2::cable_r::Mode::Passive));
    ui.tick(5895);
    test_screen(ui, "cable_passive_again", 5200);
    {   // No power monitor: a red alert band instead of the table, the reason in the footer.
        g_stub.pm_online = false;
        ui.tick(5896);
        test_screen(ui, "cable_meter_missing", 5200);
        CHECK_EQ(g_panel[10 * 240 + kOx + 100], k2::kError);
        CHECK_EQ(g_panel[40 * 240 + kOx + 100], k2::kBg);
        g_stub.pm_online = true;
        ui.tick(5897);
    }
    g_stub.adc.reset();
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
    ui.goto_page(0, 5900);
    // Unplugged after a live reading: grey values, static LAST pill (no age), frozen footer.
    ui.goto_page(0, 20000);
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 20010; g_stub.pm.current_ma = 2990; g_stub.pm.power_mw = 59830; g_stub.pm.flow = k2::power::Flow::Forward;
    ui.tick(20300);
    g_stub.pm.vbus_mv = 0; g_stub.pm.current_ma = 0; g_stub.pm.power_mw = 0; g_stub.pm.flow = k2::power::Flow::Idle;
    ui.tick(20400);
    test_screen(ui, "home_stale", 22600);
    check_home_all_grey("home_stale");
    {   // Only the LAST age ticks while stale: 75 s later the frame differs inside the pill box and nowhere else
        std::vector<uint16_t> before(g_panel, g_panel + 240 * 240);
        test_screen(ui, "home_stale_later", 22600 + 75000);
        int diff = 0, outside = 0;
        for (int y = 0; y < 240; y++)
            for (int x = 0; x < 240; x++) {
                if (g_panel[y * 240 + x] == before[y * 240 + x]) continue;
                diff++;
                if (!(y >= 1 && y <= 17 && x >= 130 && x <= 218)) outside++;
            }
        CHECK_EQ(diff > 0, 1);       // the age moved on
        CHECK_EQ(outside, 0);
    }
    {   // A 140 W charger chip ("PD3.1 140W") and the LAST pill must not collide.
        fill_seven();
        g_stub.caps.num_pdos = 7; g_stub.caps.spec_rev = 3; g_stub.caps.valid = true;
        test_screen(ui, "home_stale_pd", 22650 + 600000);
        check_home_all_grey("home_stale_pd");
        g_stub.caps.num_pdos = 0; g_stub.caps.valid = false;
    }
    ui.run_action(k2::Action::EnergyReset, 22700);                  // clears the stale state
    g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 0;
    // V, A and W: same decimals, dots in one column; 2 decimals below 100 W, 1 from 100 W.
    g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 1520; g_stub.pm.power_mw = 30456; g_stub.pm.flow = k2::power::Flow::Forward;
    ui.goto_page(0, 23000);
    test_screen(ui, "home_dots_2dec", 23300);
    g_stub.pm.vbus_mv = 20030; g_stub.pm.current_ma = 5100; g_stub.pm.power_mw = 102153;
    test_screen(ui, "home_dots_1dec", 24000);
    g_stub.pm.vbus_mv = 5100; g_stub.pm.current_ma = 40; g_stub.pm.power_mw = 204;
    test_screen(ui, "home_dots_small", 25000);
    {   // Lines v2: bars against the 0.4 V / 2.0 V ticks and the verdict pill
        adc::Reading r;
        r.dp_mv = 600; r.dm_mv = 600; r.cc1_mv = 1680; r.cc2_mv = 0; r.mcu = {324, true, true};
        g_stub.adc = r;
        g_stub.fc = fastcharge::Protocol::Dcp5V;
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 26000);
        test_screen(ui, "lines_dcp", 26100);
        // Fieldbook Lines: rows at 26 + i*24, ink bars on a bg2 track x100..211 (kLinesBarW 112) at row + 7..16, the
        // 0.4 V / 2.0 V dashed lines at x113 / x167 (2 px dash from an even row, 2 px gap).
        CHECK_EQ(count_colours(kOx + 94, 12, kOx + 198, 22, {k2::kInk}) > 10, true);
        CHECK_EQ(count_colours(kOx + 94, 12, kOx + 198, 22, {k2::kBg2}) > 10, true);
        CHECK_EQ(count_colours(kOx + 94, 38, kOx + 198, 48, {k2::kInk}) > 10, true);
        CHECK_EQ(count_colours(kOx + 94, 64, kOx + 198, 74, {k2::kInk}) > 20, true);
        CHECK_EQ(count_colours(kOx + 94, 64, kOx + 198, 74, {k2::kBg2}) > 10, true);
        CHECK_EQ(count_colours(kOx + 94, 90, kOx + 198, 100, {k2::kBg2}) > 80, true);
        CHECK_EQ(g_panel[136 * 240 + kOx + 8], k2::kInk);          // DCP short chip
        g_stub.adc->dp_mv = 3300; g_stub.adc->dm_mv = 0;      // QC 9 V pattern: D+ full, D- empty
        g_stub.fc = fastcharge::Protocol::Qc2_9V;
        test_screen(ui, "lines_qc9", 27000);
        CHECK_EQ(g_panel[16 * 240 + kOx + 180], k2::kInk);
        CHECK_EQ(g_panel[40 * 240 + kOx + 110], k2::kBg2);
        CHECK_EQ(count_colours(kOx, 130, 224, 144, {k2::kSpotVolt}) > 40, true);
        g_stub.adc.reset();                                   // no reading: dashes, empty bars
        test_screen(ui, "lines_none", 28000);
        CHECK_EQ(g_panel[16 * 240 + kOx + 110], k2::kBg2);
    }
    {   // Diag list: state dots at x6..13 of each group's first row (rows at 24 + i*22)
        g_stub.pm_online = true;
        ui.goto_page(kDiagPage, 29000);
        test_screen(ui, "diag_cards", 29100);
        CHECK_EQ(g_panel[9 * 240 + kOx + 8] != k2::kBg, 1);        // USB group dot (row 0) painted
        CHECK_EQ(g_panel[75 * 240 + kOx + 8] != k2::kBg, 1);       // PD group dot (row 3)
        CHECK_EQ(g_panel[141 * 240 + kOx + 8] != k2::kBg, 1);      // SYS group dot (row 6)
        CHECK_EQ(g_panel[205 * 240 + kOx + 134], k2::kBg);         // below the last row
        g_stub.pm_online = false;
        test_screen(ui, "diag_nometer", 30000);
        CHECK_EQ(g_panel[141 * 240 + kOx + 8], k2::kError);        // Meter dot red
        g_stub.pm_online = true;
    }
    {   // The Charger place (ring page 6), its actions as a RowList with the blockers' tails.
        const auto saved_pm = g_stub.pm;
        const auto saved_em = g_stub.em;
        g_stub.pm.vbus_mv = 5000; g_stub.pm.current_ma = 1000;
        g_stub.em = {};               // no cable read
        ui.debug_fake_pdos(0, 30900); // release forced-link fixtures so the live load guard updates
        ui.context().keep.tools_sel = 0;
        ui.goto_page(kMenuPageBase + static_cast<uint8_t>(Menu::Tools), 31200);
        test_screen(ui, "bench_charger", 31300);
        CHECK_EQ(ui.menu() == Menu::Tools, 1);
        auto row_y = [&](int row) { return kit::kBodyY + row * kit::kRowH; };
        const int req_row = ToolsPage::visual_row(0);                  // Visual row 1 in 7 TOOLS (under "PD" header): PD Trigger (blocked by load)
        CHECK_EQ(g_panel[(row_y(req_row) + 10) * 240 + kOx + 134], k2::kFocusFill);
        test_screen(ui, "bench_charger_blocked", 31500);
        CHECK_EQ(count_colours(kOx, kit::kBodyY, kOx + 3, 240, {k2::kFocus}) > 0, true);
        ui.on_button(Button::Plus, ButtonEvent::Short, 31510);         // Fast charge: Request voltage unfocused
        ui.tick(31520);
        const int req_off = ui.list_state().offset;
        const int req_y = kit::kBodyY + (req_row - req_off) * kit::kRowH;
        CHECK_EQ(count_colours(kOx + 8, req_y + 2, kOx + 150, req_y + 24, {k2::kInk3}) > 0, true);   // blocked: dim
        CHECK_EQ(count_colours(kOx + 150, req_y, kOx + 204, req_y + kit::kRowH, {k2::kError}) > 0, false);  // its tail is not red
        g_stub.pm = saved_pm;
        g_stub.em = saved_em;
        ui.debug_link(false, 31510); ui.debug_link(true, 31520); // isolate the synthetic load fixture
        ui.open_place(bench::Place::Meter, 31530);
        ui.on_button(Button::Back, ButtonEvent::Short, 31535);         // Home entered -> the ring
    }
    {   // Cable tab with no cable data: the large "not read" message, no rows.
        const auto saved = g_stub.em;
        const auto saved_vbus = g_stub.pm.vbus_mv;
        g_stub.pm.vbus_mv = 0;                                 // no source on the cable: the VCONN scan
        g_stub.em = {};                                        // valid = false
        held::reset();                                         // and no cable held from the screens before
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 31900);
        ui.tick(31905);                                        // the page reads the new VBUS
        ui.goto_page(kConnTabAlias + 1, 31910);
        ui.tick(31915);
        ui.run_action(Action::EmarkerScan, 31920);
        ui.tick(31950);
        test_screen(ui, "emarker_none", 32000);
        int ink = 0;
        for (int y = kit::kIdHeadY; y < kit::kIdDashY; y++)
            for (int x = 8; x < 200; x++) ink += g_panel[y * 240 + x] != k2::kBg;
        CHECK_EQ(ink > 0, 1);                                  // the "Not read" identity block
        int body_ink = 0;
        for (int y = kit::kPlaceListY; y < kit::kPlaceListY + 20; y++)
            for (int x = kOx + 8; x < kOx + 192; x++) body_ink += g_panel[y * 240 + x] != k2::kBg;
        CHECK_EQ(body_ink, 0);                                 // no action or fact rows on empty Info page
        CHECK_EQ(ui.list_state().count, 0);
        g_stub.em = saved;
        g_stub.pm.vbus_mv = saved_vbus;
    }
    {   // Black Box v2: empty, one capture, three captures in two groups, a long timeline
        bb::fresh();
        g_stub.ms = 200000;
        open_blackbox(ui, 40000);
        test_screen(ui, "bb_empty", 40700);
        check_steady(ui, "bb_empty", 40710);
        CHECK_EQ(g_panel[60 * 240 + 150], k2::kBg);            // nothing under the two rows
        CHECK_EQ(g_panel[26 * 240 + 150], k2::kFocusT);        // the live row under the "No captures yet" heading, highlighted
        close_blackbox(ui, 40800);
        bb::fresh();
        bb::capture(pdtrace::Trigger::Contract, 100000, true, 0x05AC, 0x1234);
        g_stub.ms = 112000;
        open_blackbox(ui, 41000);
        g_stub.ms = 112300;
        test_screen(ui, "bb_one", 41700);
        check_steady(ui, "bb_one list", 41710);
        ui.on_button(Button::Ok, ButtonEvent::Short, 41800);
        g_stub.ms = 112300;
        test_screen(ui, "bb_one_timeline", 41900);
        check_steady(ui, "bb_one timeline", 41910);
        close_blackbox(ui, 42000);
        bb::fresh();
        bb::capture(pdtrace::Trigger::HardReset, 50000, false, -1, 0);
        bb::capture(pdtrace::Trigger::HardReset, 80000, true, 0x05AC, 0x1234);
        bb::capture(pdtrace::Trigger::Contract, 120000, true, 0x05AC, 0x1234);
        g_stub.ms = 200000;
        open_blackbox(ui, 42000);
        g_stub.ms = 200003;   // the capture pass spends ~0.5 s: no age crosses a second
        test_screen(ui, "bb_three", 42700);
        // Dense rows from y2, 16 px each, no notes: heading 05AC:1234, its capture, heading 15W 1PDO, its two captures, Live link.
        // x170 is clear of the capture id column (x98..158) and the age (x184..202).
        CHECK_EQ(g_panel[26 * 240 + kOx + 170], k2::kFocusT);
        CHECK_EQ(g_panel[42 * 240 + kOx + 170], k2::kBg);
        ui.on_button(Button::Plus, ButtonEvent::Short, 42800);
        g_stub.ms = 200003;   // the capture pass spends ~0.5 s: no age crosses a second
        test_screen(ui, "bb_three_sel2", 42900);
        CHECK_EQ(g_panel[26 * 240 + kOx + 170], k2::kBg);
        CHECK_EQ(count_colours(kOx, 51, 224, 65, {k2::kFocusT}) > 100, true);
        ui.on_button(Button::Plus, ButtonEvent::Short, 43000);
        g_stub.ms = 200003;   // the capture pass spends ~0.5 s: no age crosses a second
        test_screen(ui, "bb_three_sel3", 43100);
        CHECK_EQ(count_colours(kOx, 67, 224, 81, {k2::kFocusT}) > 100, true);
        CHECK_EQ(count_colours(kOx, 35, 224, 65, {k2::kFocusT}), 0);
        close_blackbox(ui, 43200);
        bb::fresh();
        bb::g_link = true;
        bb::capture(pdtrace::Trigger::Contract, 100000, true, 0x05AC, 0x1234);
        bb::g_link = false;
        g_stub.ms = 112000;
        open_blackbox(ui, 43300);
        ui.on_button(Button::Ok, ButtonEvent::Short, 43310);      // timeline
        ui.on_button(Button::Ok, ButtonEvent::Short, 43320);      // its link page
        g_stub.ms = 112300;
        test_screen(ui, "bb_link", 43330);
        check_steady(ui, "bb_link", 43335);
        CHECK_EQ(count_colours(kOx, 22, 224, 150, {k2::kSurface}), 0);
        CHECK_EQ(g_panel[44 * 240 + 150], k2::kBg);                // no hairline over the first row (a receipt)
        ui.on_button(Button::Back, ButtonEvent::Short, 43340);
        ui.on_button(Button::Back, ButtonEvent::Short, 43350);     // list
        ui.on_button(Button::Plus, ButtonEvent::Short, 43355);     // the visible "Live link" row below the captures
        test_screen(ui, "bb_list_live_sel", 43357);
        check_steady(ui, "bb_list_live_sel", 43358);
        ui.on_button(Button::Ok, ButtonEvent::Short, 43360);       // live link
        test_screen(ui, "bb_link_live", 43370);
        check_steady(ui, "bb_link_live", 43375);
        close_blackbox(ui, 43380);
        bb::fresh();
        bb::capture(pdtrace::Trigger::HardReset, 50000, false, -1, 0);
        g_stub.ms = 60000;
        open_blackbox(ui, 43400);
        ui.on_button(Button::Ok, ButtonEvent::Short, 43410);
        ui.on_button(Button::Ok, ButtonEvent::Short, 43420);
        test_screen(ui, "bb_link_none", 43430);
        close_blackbox(ui, 43440);
        bb::fresh();
        g_stub.ms = 9000;
        bb::src_caps67();
        for (int i = 0; i < 70; i++) { g_stub.ms += 7; bb::msg(i & 1 ? 0x0003 : 0x0001); if (i % 5 == 0) bb::src_caps15(); }
        g_stub.ms += 700;
        pdtrace::reset(pdtrace::ResetKind::HardRx);
        for (int i = 0; i < 20; i++) { g_stub.ms += 20; bb::msg(0x0006, {}); }
        g_stub.ms += 700;
        bb::msg(0x0006, {});
        open_blackbox(ui, 43000);
        ui.on_button(Button::Ok, ButtonEvent::Short, 43700);
        g_stub.ms += 1100 - pdtrace::capture_info(0).age_ms % 1000;        // the capture pass spends ~0.5 s: start at .1
        test_screen(ui, "bb_long", 43800);
        for (int i = 0; i < 4; i++) ui.on_button(Button::Plus, ButtonEvent::Short, 43900 + i);
        g_stub.ms += 1100 - pdtrace::capture_info(0).age_ms % 1000;
        test_screen(ui, "bb_long_scrolled", 44000);
        close_blackbox(ui, 44100);
        bb::fresh();
    }
    test_charger_wizard_scenes();
    test_wizard_gallery();
    test_connection_gallery();
    test_spoof_focus_and_active();
    test_emarker_menu_scenes();
    test_cards_scenes();
    test_cards_fh22_scenes();
    test_cards_vooc_fold_scenes();
    test_cards_grid_scenes();
    // Scratch-leasing page falls back cleanly to 1-row stack strips without conflicting with its own paint Lease.
    {
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 8500);
        ui.push_menu(Menu::Share, 8510);
        CHECK_EQ(ui.capture_needs_scratch(), true);
        test_screen(ui, "share_fallback", 8600);
        ui.on_button(Button::Back, ButtonEvent::Short, 8700);
        CHECK_EQ(ui.capture_needs_scratch(), false);
    }
    // Every string any page or submenu draws must only use glyphs of the font it is drawn with.
    for (int m = 0; m < static_cast<int>(Menu::Count); m++) {
        ui.goto_page(static_cast<uint8_t>(Page::Lines), 9000);
        ui.push_menu(static_cast<Menu>(m), 9001);
        for (int st = 0; st < 4; st++) {                      // idle, negotiating, active, failed
            g_stub.fc_state = st;
            ui.tick(9100 + st * 300);
        }
        g_stub.fc_state = 0;
    }
    ui.goto_page(0, 9900);
    CHECK_EQ(k2::g_missing_glyphs, 0u);
    test_switch_exact();
    test_repaint_opaque();
    test_pc_link_icon();
    test_rail_reading_order();
    // Entering and leaving the ring updates both rails and the RowList pixel-accurately against render_for_capture. Browsing
    // shows no focus tint in the body; re-entering lights the remembered row again (the screen it left).
    {
        auto focus_px = [] {   // the focus tint inside the body, clear of both rails in every rotation
            int n = 0;
            for (int y = 20; y < 220; y++)
                for (int x = 20; x < 220; x++) n += g_panel[y * 240 + x] == kFocusT;
            return n;
        };
        Ui ring_ui;
        ring_ui.init(0);
        ring_ui.open_place(bench::Place::K2, 100);                   // Settings (RowList) entered
        while (ring_ui.painting()) ring_ui.tick(110);
        ring_ui.on_button(Button::Plus, ButtonEvent::Short, 112);    // the cursor off row 0
        while (ring_ui.painting()) ring_ui.tick(114);
        CHECK_EQ(ring_ui.ring_view(), false);
        test_screen(ring_ui, "ring_k2_entered", 120);
        CHECK_EQ(focus_px() > 0, true);
        const std::vector<uint16_t> entered(g_panel, g_panel + 240 * 240);
        ring_ui.on_button(Button::Back, ButtonEvent::Short, 200);    // Leave back to the ring view: browse, no focus
        while (ring_ui.painting()) ring_ui.tick(210);
        CHECK_EQ(ring_ui.ring_view(), true);
        test_screen(ring_ui, "ring_k2_left", 220);
        CHECK_EQ(focus_px(), 0);
        ring_ui.on_button(Button::Ok, ButtonEvent::Short, 300);      // Re-enter Settings (active rails + RowList)
        while (ring_ui.painting()) ring_ui.tick(310);
        CHECK_EQ(ring_ui.ring_view(), false);
        test_screen(ring_ui, "ring_k2_reentered", 320);
        CHECK_EQ(std::equal(entered.begin(), entered.end(), g_panel), true);
    }
    return test_report("test_ui_capture");
}
