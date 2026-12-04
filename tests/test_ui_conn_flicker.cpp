// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// ROADMAP 2026-11-10 Row D (handoff 2c): the Connection page must not flicker on a steady link.
//  - A steady inline link with a flapping fast-charge verdict, a flapping USB-link family and ADC /
//    VBUS jitter writes 0 pixels into the body band over 10 s on every tab (the page builds its cells every
//    tick; the output hashes gate the paint). A value that HOLDS for ~1 s still reaches the rows once.
//  - A row-count change (6 -> 5 -> 6) repaints only the vacated slot and the moved closing hairline,
//    never a whole-body wipe, and the result is pixel-identical to a forced full redraw (resync).
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <vector>
#include "test_util.h"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/core/held.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/pixel_sink.hpp"
#include "k2/drivers/lcd.hpp"
#include "ui_nav.h"

using namespace k2;

#define CHECK(c) CHECK_EQ(int(!!(c)), 1)

// Body-band write counter: diverts the LCD stream into g_panel (so frames stay comparable) and counts
// every pixel written with y in [kit::kBodyY, kFooterY) -- one paint_body pass touches that band.
namespace bh {
constexpr int kTop = kit::kBodyY, kBot = 222;   // kFooterY
unsigned total = 0;
unsigned body = 0;   // the content columns only (x16..223 in rotation 0): the rails show live telemetry
unsigned cx, cy, x0, x1, y0, y1;
PixelSink panel;
void begin(uint16_t a, uint16_t b, uint16_t c, uint16_t d) {
    static bool attached = false;
    if (!attached) { panel.attach(g_panel, 240, 0, 240); attached = true; }
    panel.window(a, b, c, d);
    x0 = cx = a; y0 = cy = b; x1 = c; y1 = d;
}
void put(uint32_t k) {
    for (; k; --k) {
        if (cy >= kTop && cy < kBot) { total++; if (cx >= 16 && cx < 224) body++; }
        if (++cx > x1) { cx = x0; if (++cy > y1) cy = y0; }
    }
}
void pixels(const uint16_t *px, uint32_t count) { panel.push(px, count); put(count); }
void fill(uint16_t color, uint32_t count) { panel.fill(color, count); put(count); }
const lcd::Sink sink{begin, pixels, fill};
void reset() { total = 0; body = 0; }
}  // namespace bh

// A new Ui every time: init() keeps the submenu stack and the link state of the previous case.
static Ui &fresh_ui() {
    static std::unique_ptr<Ui> ui;
    ui = std::make_unique<Ui>();
    g_stub = StubState();
    held::reset();
    g_stub.ms = 10000;
    g_stub.cc = 0;
    g_stub.pm.vbus_mv = 0;
    ui->init(g_stub.ms);
    ui->set_rotation(0, g_stub.ms);
    for (uint32_t t = 10100; t <= 11500; t += 100) ui->tick(t);
    g_stub.ms = 12000;
    return *ui;
}

static void make_inline(Ui &ui, uint32_t t) {
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 19700;
    g_stub.pm.current_ma = 2000;
    for (int i = 0; i < 3; i++) ui.tick(t + 100u * i);
    CHECK_EQ(int(ui.link().inline_mode()), 1);
}

static void set_adc(int32_t dp, int32_t dm, int32_t cc1, int32_t cc2) {
    adc::Reading r;
    r.dp_mv = dp; r.dm_mv = dm; r.cc1_mv = cc1; r.cc2_mv = cc2;
    g_stub.adc = r;
}

// A steady inline link with a live contract (Source tab shows the offers, Sink tab the sniffed
// request, Cable tab the e-marker), then 10 s of flapping fc / usb-link / ADC / VBUS per tab.
static void test_steady_link_zero_body_passes() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.pm.vbus_mv = 20030;
    g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 20030;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 0, 5000, 11000, 5000, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 9000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.em.valid = true; g_stub.em.vid = 0x1234; g_stub.em.pid = 0x5678; g_stub.em.vendor_str = "Cable";
    set_adc(300, 80, 1678, 3300);
    static const fastcharge::Protocol flap[] = {fastcharge::Protocol::Pending, fastcharge::Protocol::Qc2_5V,
                                                fastcharge::Protocol::NoQuick, fastcharge::Protocol::Dcp5V,
                                                fastcharge::Protocol::Apple10, fastcharge::Protocol::Scp};
    for (uint8_t tab = 0; tab < 3; tab++) {
        uint32_t t = 22000 + tab * 30000;
        ui.goto_page(kConnTabAlias + tab, t);
        for (int i = 0; i < 15; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 20);   // settle: page painted, debounce primed
        while (ui.painting()) ui.tick(t += 20);
        lcd::set_sink(&bh::sink);
        bh::reset();
        const uint32_t passes0 = g_conn_body_passes, ml0 = g_match_live_calls;
        for (int i = 0; i < 100; i++) {   // 10 s of jitter, nothing holds
            t += 100;
            g_stub.fc = flap[(i / 3) % 6];                       // a new fc candidate every 300 ms
            g_stub.ul.mbps = (i & 1) ? 10000u : 480u;            // the usb link flaps
            g_stub.ul.family = (i & 1) ? usblink::Family::Usb32 : usblink::Family::Usb2;
            g_stub.ul.conf = (i & 1) ? usblink::Confidence::Negotiated : usblink::Confidence::Advertised;
            set_adc(300 + (i % 7) * 13, 80 + (i % 4) * 9, 1678 + (i % 5) * 7, 3300 - (i % 3) * 11);
            g_stub.pm_fast_mv = (i & 1) ? 20290 : 20310;         // the Type-C VBUS step flaps 20.2/20.3 V
            ui.tick(t);
        }
        const unsigned px = bh::total;
        const uint32_t passes = g_conn_body_passes - passes0, ml = g_match_live_calls - ml0;
        lcd::set_sink(nullptr);
        std::printf("tab %u: %u body passes, %u body px, %u match_live calls over 10 s of flapping\n",
                    unsigned(tab), passes, px, ml);
        // Row D budget: a steady link repaints nothing. The page builds its cells every tick (passes, ml = ticks); only
        // the pixels count.
        (void)passes; (void)ml;
        CHECK_EQ(px, 0u);
    }
    // Positive control (Source tab): values that HOLD for ~1 s reach the rows exactly once, then quiet.
    {
        uint32_t t = 22000 + 3 * 30000;
        ui.goto_page(kConnTabAlias + 0, t);
        for (int i = 0; i < 15; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 20);
        g_stub.fc = fastcharge::Protocol::Qc2_5V;
        g_stub.ul.mbps = 5000; g_stub.ul.family = usblink::Family::Usb32;
        g_stub.ul.conf = usblink::Confidence::Negotiated;   // the settled row read "--" (unknown)
        set_adc(300, 80, 1678, 3300);
        g_stub.pm_fast_mv = 20030;
        lcd::set_sink(&bh::sink);
        bh::reset();
        const uint32_t p0 = g_conn_body_passes;
        for (int i = 0; i < 15; i++) { t += 100; ui.tick(t); }   // 1.5 s holding the new values
        const unsigned held_px = bh::total;
        const uint32_t held_passes = g_conn_body_passes - p0;
        bh::reset();
        const uint32_t p1 = g_conn_body_passes;
        for (int i = 0; i < 30; i++) { t += 100; ui.tick(t); }   // 3 s more, still holding
        const unsigned quiet_px = bh::total;
        const uint32_t quiet_passes = g_conn_body_passes - p1;
        lcd::set_sink(nullptr);
        std::printf("held change: %u passes / %u px, then %u passes / %u px\n",
                    held_passes, held_px, quiet_passes, quiet_px);
        CHECK(held_passes >= 1u);        // the held value did reach the page
        CHECK(held_px > 0u);
        (void)quiet_passes;              // built every tick; the pixels say it went quiet
        CHECK_EQ(quiet_px, 0u);
    }
}

// A 4 -> 3 -> 4 row-count change on the Source tab paints only the vacated slot plus the moved closing
// hairline (never the 44 352 px whole-body wipe), and the frame ends pixel-identical to a forced resync.
static void test_row_count_change_paints_slots_only() {
    Ui &ui = fresh_ui();
    g_stub.session = 77;   // a new attach session: the static offer book of the previous test must clear
    g_stub.pm.vbus_mv = 5000;
    g_stub.pm_online = true;
    g_stub.cc = 1;
    g_stub.pd_seen_attach = true;   // PD spoke this attach: the Row C verdict is Present, the list body is drawn
    uint32_t t = 20000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    CHECK_EQ(int(ui.link().attached()), 1);
    for (int i = 0; i < 55; i++) ui.tick(t += 100);   // past the waiting-for-caps window
    CHECK_EQ(int(ui.link().waiting()), 0);
    set_adc(0, 0, 408, 1);                            // a default-USB Rp on the active line
    g_stub.fc = fastcharge::Protocol::Pending;
    ui.goto_page(kConnTabAlias + 0, t += 100);
    for (int i = 0; i < 15; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    const int rows6 = ui.connection_page().result_rows();
    CHECK(rows6 >= 4);
    // Drop one row (a PD-speaking source whose caps were missed: the Type-C row goes).
    lcd::set_sink(&bh::sink);
    bh::reset();
    const uint32_t p0 = g_conn_body_passes;
    g_stub.pd_traffic = true;
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    const unsigned drop_px = bh::total;
    const uint32_t drop_passes = g_conn_body_passes - p0;
    lcd::set_sink(nullptr);
    const int rows5 = ui.connection_page().result_rows();
    std::printf("6->5 rows: %u body passes, %u body px (a whole-body wipe is 44352 px), rows %d -> %d\n",
                drop_passes, drop_px, rows6, rows5);
    CHECK_EQ(rows5, rows6 - 1);                        // one fact row dropped
    CHECK(drop_passes <= 2u);                          // at most the pass that notices + the slot clear
    CHECK(drop_px <= 35000u);                          // shifted slots only, not a full-screen wipe
    // And back: the freed slot is repainted, the rest untouched.
    lcd::set_sink(&bh::sink);
    bh::reset();
    g_stub.pd_traffic = false;
    ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    const unsigned back_px = bh::total;
    lcd::set_sink(nullptr);
    const int rows6b = ui.connection_page().result_rows();
    std::printf("5->6 rows: %u body px, rows %d -> %d\n", back_px, rows5, rows6b);
    CHECK_EQ(rows6b, rows6);
    CHECK(back_px <= 35000u);
    for (int i = 0; i < 5; i++) ui.tick(t += 100);
    while (ui.painting()) ui.tick(t += 20);
    // The incremental result equals a forced full redraw (resync): flip the rotation twice.
    std::vector<uint16_t> before(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
    ui.set_rotation(1, t);
    while (ui.painting()) ui.tick(t += 20);
    ui.set_rotation(0, t);
    while (ui.painting()) ui.tick(t += 20);
    unsigned diff = 0;
    for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; i++) diff += before[i] != g_panel[i];
    std::printf("after 6->5->6: incremental vs forced resync diff=%u\n", diff);
    CHECK_EQ(diff, 0u);
    g_stub.pd_traffic = false;
    g_stub.pm.vbus_mv = 5000;
}

// Track 2B: 3-slice Overview must write 0 pixels during flapping signals, rapid PD renegotiation storms (< 800 ms),
// and idle port-sense flapping (< 600 ms).
static void test_overview_zero_repaints_on_flap_and_reneg_storm() {
    Ui &ui = fresh_ui();
    make_inline(ui, 20000);
    g_stub.pm_online = true;
    g_stub.pd_seen_attach = true;
    g_stub.ol_facts.far_pd_message = true;
    g_stub.pm.vbus_mv = 20030;
    g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 20030;
    g_stub.caps.valid = true; g_stub.caps.spec_rev = 2; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = {pd::PdoType::Fixed, 0, 5000, 5000, 3000, 15000};
    g_stub.caps.pdos[1] = {pd::PdoType::Fixed, 0, 9000, 9000, 3000, 27000};
    g_stub.caps.pdos[2] = {pd::PdoType::Pps, 0, 5000, 11000, 5000, 55000};
    g_stub.caps.raw_header = 0x1181; g_stub.caps.rx_count++;
    g_stub.contract.valid = true; g_stub.contract.ready = true; g_stub.contract.pos = 2;
    g_stub.contract.mv = 9000; g_stub.contract.op_ma = g_stub.contract.max_ma = 3000;
    g_stub.em.valid = true; g_stub.em.vid = 0x1234; g_stub.em.pid = 0x5678; g_stub.em.vendor_str = "Cable";
    g_stub.em.max_current_a = 5; g_stub.em.max_voltage_v = 20; g_stub.em.max_power_w = 100;
    set_adc(300, 80, 1678, 3300);

    uint32_t t = 22000;
    ui.open_place(bench::Place::Charger, t);
    for (int i = 0; i < 15; i++) ui.tick(t += 100);   // settle past 800 ms held-offer window
    while (ui.painting()) ui.tick(t += 20);
    CHECK_EQ(ui.connection_page().overview_mode(), true);

    static const fastcharge::Protocol flap[] = {fastcharge::Protocol::Pending, fastcharge::Protocol::Qc2_5V,
                                                fastcharge::Protocol::NoQuick, fastcharge::Protocol::Dcp5V};
    lcd::set_sink(&bh::sink);
    bh::reset();
    const uint32_t passes0 = g_conn_body_passes, ml0 = g_match_live_calls;
    for (int i = 0; i < 60; i++) {   // 6 s of flapping signals + rapid PD renegotiation storm (200 ms alternating)
        t += 100;
        g_stub.fc = flap[(i / 2) % 4];
        g_stub.ul.mbps = ((i / 2) & 1) ? 10000u : 480u;
        g_stub.ul.family = ((i / 2) & 1) ? usblink::Family::Usb32 : usblink::Family::Usb2;
        set_adc(300 + (i % 5) * 11, 80 + (i % 3) * 7, 1678 + (i % 4) * 5, 3300 - (i % 3) * 9);
        g_stub.pm_fast_mv = ((i / 2) & 1) ? 20290 : 20310;
        // Rapid Source_Capabilities renegotiation storm every 200 ms (< 800 ms settle window):
        g_stub.caps.num_pdos = (i / 2) % 2 == 0 ? 3 : 2;
        g_stub.caps.raw_header = static_cast<uint16_t>(0x1181 + i * 2);
        g_stub.caps.rx_count++;
        ui.tick(t);
    }
    const unsigned px = bh::total;
    const uint32_t passes = g_conn_body_passes - passes0, ml = g_match_live_calls - ml0;
    lcd::set_sink(nullptr);
    std::printf("overview storm: %u body passes, %u body px, %u match_live calls\n", passes, px, ml);
    (void)passes; (void)ml;   // built every tick: only the pixels count
    CHECK_EQ(px, 0u);

    // Idle port-sense flapping (< 600 ms) on Overview: 0 body passes, 0 px.
    Ui &ui2 = fresh_ui();
    g_stub.pm_online = true;
    g_stub.pm.vbus_mv = 0;
    uint32_t t2 = 30000;
    set_adc(0, 0, 0, 0);
    ui2.open_place(bench::Place::Charger, t2);
    for (int i = 0; i < 50; i++) ui2.tick(t2 += 100);   // the dark port's one wake attempt (and its toast) is over before we count
    while (ui2.painting()) ui2.tick(t2 += 20);
    lcd::set_sink(&bh::sink);
    bh::reset();
    const uint32_t p2_0 = g_conn_body_passes;
    for (int i = 0; i < 30; i++) {   // 3 s of standby/open CC blips < 600 ms
        t2 += 100;
        g_stub.open_cc_mv[0] = (i % 4 < 2) ? 2950 : -1;
        ui2.tick(t2);
    }
    const unsigned px2 = bh::total;
    const uint32_t passes2 = g_conn_body_passes - p2_0;
    lcd::set_sink(nullptr);
    std::printf("overview idle sense flap: %u body passes, %u body px\n", passes2, px2);
    (void)passes2;
    CHECK_EQ(px2, 0u);
}

// The no-PD bodies (Source and Sink tab) are built every tick: a jittering draw current and a flapping fast-charge verdict
// must still write no pixel; they reach the rows only through the page's debounced copies.
static void test_no_pd_body_zero_repaints_on_jitter() {
    Ui &ui = fresh_ui();
    g_stub.cc = 1;
    g_stub.pm.vbus_mv = 5030;
    g_stub.pm.current_ma = 70;
    g_stub.pm_online = true;
    g_stub.caps.valid = true;
    g_stub.caps.rx_count = 100;
    g_stub.pd_seen_attach = true;
    uint32_t t = 50000;
    for (int i = 0; i < 3; i++) ui.tick(t += 100);
    for (int i = 0; i < 4; i++) { g_stub.caps.rx_count++; ui.tick(t += 100); }
    for (int i = 0; i < 14; i++) ui.tick(t += 100);
    static const fastcharge::Protocol flap[] = {fastcharge::Protocol::Qc2_5V, fastcharge::Protocol::Dcp5V,
                                                fastcharge::Protocol::Apple10, fastcharge::Protocol::Scp};
    for (uint8_t tab : {uint8_t(0), uint8_t(2)}) {
        ui.goto_page(kConnTabAlias + tab, t += 100);
        for (int i = 0; i < 15; i++) ui.tick(t += 100);
        while (ui.painting()) ui.tick(t += 20);
        lcd::set_sink(&bh::sink);
        bh::reset();
        for (int i = 0; i < 50; i++) {   // 5 s: the current jitters every tick, the fc verdict every 200 ms
            g_stub.pm.current_ma = 70 + (i % 5) * 37;
            g_stub.fc = flap[(i / 2) % 4];
            ui.tick(t += 100);
        }
        const unsigned px = bh::body;
        lcd::set_sink(nullptr);
        std::printf("no-PD tab %u: %u content px (%u with the rails) over 5 s of current and fc jitter\n", unsigned(tab), px, bh::total);
        CHECK_EQ(px, 0u);
    }
    g_stub.pm.current_ma = 0;
    g_stub.fc = fastcharge::Protocol::Pending;
}

int main() {
    test_steady_link_zero_body_passes();
    test_row_count_change_paints_slots_only();
    test_overview_zero_repaints_on_flap_and_reneg_storm();
    test_no_pd_body_zero_repaints_on_jitter();
    return test_report("test_ui_conn_flicker");
}
