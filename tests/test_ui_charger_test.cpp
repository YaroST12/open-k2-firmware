// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include <array>
#include <algorithm>
#include <cctype>
#include <map>
#include <set>
#include <cstring>
#include "k2/pd/pdtrace.hpp"
#include <string>
#include "tier.hpp"
#include "test_util.h"
#include "k2/core/held.hpp"
#include "k2/core/scratch.hpp"
#include "fake_lcd.h"
#include "ui_stubs.h"
#include "k2/ui/ui.hpp"
#include "k2/ui/uiprefs.hpp"
#include "k2/ui/capture.hpp"
#include "fake_remote_backend.hpp"
#include "k2/pd/pd_source.hpp"
#include "k2/pd/emk_spoof.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/pd/ra_guard.hpp"
#include "k2/pd/boot_ra.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/chargertest/step_label.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/chargertest/run_events.hpp"
#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/report_card_hw.hpp"
#include "k2/ui/ui_style.hpp"
#include "k2/ui/text.hpp"
#include "k2/ui/trunc.hpp"
#include "overlap_log.h"
#include "k2/ui/ui_widgets.hpp"
#include "k2/ui/blend.hpp"
#include "k2/ui/spec_text.hpp"
#include "k2/ui/run_layout.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/ui/run_view.hpp"
#include "k2/ui/ui_viewport.hpp"
#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <string_view>
#include <vector>

using namespace k2;
namespace ct = charger_test;
using A = ct::Algorithm;
static constexpr uint8_t kPdOnly[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::PdLow)};   // Cmd::ChargerUnits payload
static void fixture() {
    g_stub = {}; pd::set_fake(0);
    stub_cards_reset();   // no card from an earlier test: Review's "Last result" row exists only where a test saves one
    g_stub.pm_online = true; g_stub.pm.vbus_mv = 5000;
    g_stub.fc_answers = true;   // a legacy unit only gets a row once the charger answered its handshake
    g_stub.caps.valid = true; g_stub.caps.num_pdos = 1; g_stub.caps.active_cc = 1; g_stub.caps.spec_rev = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.raw_header = 0x1181;
}
static void press(Ui& ui, Button b, uint32_t now = 1200) { ui.on_button(b, ButtonEvent::Short, now); }
// The algorithm part of the draft selection: charger_test_selection() also carries the deep-sweep flags (bit 31 PPS, bit 30
// AVS) and the level (bits 28..29), which are Options, not algorithms.
static uint32_t algos(const Ui& ui) { return ui.charger_test_selection() & 0x0FFFFFFFu; }
static void move(Ui& ui, unsigned n, uint32_t now = 1200) { for (unsigned i = 0; i < n; ++i) press(ui, Button::Plus, now); }
static void top(Ui& ui, uint32_t now = 1200) { for (unsigned i = 0; i < ct::kMaxSteps; ++i) press(ui, Button::Minus, now); }
static void settle(Ui& ui, uint32_t now = 1200) {
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(now);
    CHECK_EQ(ui.painting(), false);
}
static void open(Ui& ui) {
    ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
    if (ui.context().screen.x != 16) std::fprintf(stderr, "OPEN screen x=%d expected=16 content=%d\n", ui.context().screen.x, ui.context().content.w);
}
constexpr int kTestsStage = 0, kCableStage = 2, kReviewStage = 4;
constexpr int kCustomStage = 14;   // Stage::Custom, the per-family / per-algorithm list under the Tests list's "Custom..."
// Review rows, the page's first screen: Tests, Depth and Spoof open their pickers, START has the cursor, "Last result" once there is one.
constexpr int kTestsRow = 0, kDepthRow = 1, kSpoofRow = 2, kStartRow = 3, kLastRow = 4;
// Tests list rows: 0 All tests, 1 PD only, 2 Legacy only, 3 Vendor modes, 4 Custom...
constexpr int kAllRow = 0, kPdRow = 1, kLegacyRow = 2, kVendorRow = 3, kCustomRow = 4;
// OK on a Review row, from Review or from a picker (BACK closes it first).
static void open_row(Ui& ui, int row, uint32_t now = 1200) {
    for (int i = 0; i < 4 && ui.charger_test_stage() != kReviewStage; ++i) press(ui, Button::Back, now);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    top(ui, now); move(ui, row, now); press(ui, Button::Ok, now); settle(ui, now);
}
static void tests(Ui& ui, uint32_t now = 1200) {   // the Tests list, on the pick in force
    if (ui.charger_test_stage() != kTestsStage) open_row(ui, kTestsRow, now);
    CHECK_EQ(ui.charger_test_stage(), kTestsStage);
}
// "All tests" picked: a pick returns to Review with the cursor on START.
static void review(Ui& ui, uint32_t now = 1200) {
    tests(ui, now); top(ui, now); press(ui, Button::Ok, now); settle(ui, now);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
}
static void cable(Ui& ui, uint32_t now = 1200) {   // "All tests" picked, then the identity list, on the one in force
    review(ui, now); open_row(ui, kSpoofRow, now);
    CHECK_EQ(ui.charger_test_stage(), kCableStage);
}
// Custom list rows (the families in run order): 0 Huawei/Honor, 1 Samsung, 2 OPPO/vivo, 3 Xiaomi/Redmi, 4 USB PD,
// 5 QC/UFCS, 6 Done (back to Review). Short OK toggles a family, long OK opens its entries.
constexpr int kFamHuawei = 0, kFamSamsung = 1, kFamOppo = 2, kFamXiaomi = 3, kFamPd = 4, kFamQc = 5, kFamDone = 6;
static void custom(Ui& ui, uint32_t now = 1200) {   // open the Custom list
    tests(ui, now); top(ui, now); move(ui, kCustomRow, now); press(ui, Button::Ok, now); settle(ui, now);
    CHECK_EQ(ui.charger_test_stage(), kCustomStage);
}
static void long_ok(Ui& ui, uint32_t now = 1200) { ui.on_button(Button::Ok, ButtonEvent::Long, now); }
// Open a family's entries from the Custom list (long OK on its row).
static void open_group(Ui& ui, int family, uint32_t now = 1200) {
    top(ui, now); move(ui, family, now); long_ok(ui, now); settle(ui, now);
    CHECK_EQ(ui.charger_test_stage(), 1);
}
static void custom_done_review(Ui& ui, uint32_t now = 1200) {   // from the Custom list: Done returns to Review
    top(ui, now); move(ui, kFamDone, now); press(ui, Button::Ok, now); settle(ui, now);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
}
// Only VIVO armed (a short legacy run): clear the five toggleable families, open OPPO's entries, pick the
// fifth one, then Back, Done and Review.
static void only_vivo_review(Ui& ui, uint32_t now = 1200) {
    custom(ui, now);
    for (int fam : {kFamHuawei, kFamSamsung, kFamOppo, kFamPd, kFamQc}) { top(ui, now); move(ui, fam, now); press(ui, Button::Ok, now); }
    CHECK_EQ(algos(ui), 0u);
    open_group(ui, kFamOppo, now); move(ui, 4, now); press(ui, Button::Ok, now);   // OPPO group: Next, VOOC, SVOOC, SVOOC65, VIVO
    CHECK_EQ(algos(ui), ct::bit(A::Vivo));
    press(ui, Button::Back, now);
    custom_done_review(ui, now);
}
constexpr uint32_t kPdMask = ct::kDefaultAlgorithms & (ct::kPdFixedAlgorithms | ct::kPpsAlgorithms);
constexpr uint32_t kLegacyMask = ct::kDefaultAlgorithms & ~(ct::kPdFixedAlgorithms | ct::kPpsAlgorithms);
constexpr int kRefuseStage = 12;   // Stage::Refuse, the Ra guard's refusal of a spoof START
constexpr int kWaitStage = 13;     // Stage::Waiting, START's wait for the charger (never blocks the UI)
constexpr int kRunningStage = 5;   // Stage::Running
constexpr int kResumeStage = 9;    // Stage::Resume
constexpr int kRefuseY = k2::runlay::kRefuseRowsY;      // the Refuse stage's answer rows start here (under the alert band and its two lines)
// Cable rows (the one identity list): 0 Off, 1..7 the seven built-in chips (ids 1, 2, 4, 8..11), 8.. the saved clones.
constexpr int kOffRow = 0, kBuiltinRow = 1, kSavedRow = 8;
// Pick a row of the identity list: it selects the choice and returns to Review (nothing is armed).
static void pick_row(Ui& ui, int row, uint32_t now = 1200) {
    top(ui, now); move(ui, row, now); press(ui, Button::Ok, now); settle(ui, now);
}
// START is two OK presses on Review. The first opens the confirmation ("OK again within 5 s"): nothing is touched, no Rd,
// no identity, no guard. The second confirms it: the guard, the identity, then the Rd and the wait for the charger as the
// LAST stage before the tests; a START that needs the Rd sits in Waiting and goes on by itself, one that does not
// (VBUS already up) starts the run at once.
static void start_press(Ui& ui, uint32_t now = 1200) { press(ui, Button::Ok, now); }
static void confirm_press_nowait(Ui& ui, uint32_t now = 1200) { press(ui, Button::Ok, now); }
// The run's journal is written in pieces, one file per tick (the Runner waits for it in Baseline): ticks until the header and the
// meta record are on flash. Returns the ticks it took.
static unsigned settle_arm(Ui& ui, uint32_t now) {
    unsigned n = 0;
    while (g_stub.journal_arm_open && n < 400) { ui.tick(now); ++n; }
    return n;
}
// What the main loop does while START waits: the PD engine's service() every pass and the UI tick every 20 ms.
// `hook(t)` runs before each tick (a charger answering at a given time). g_wait_end = the time the wait left Waiting.
static uint32_t g_wait_end = 0;
static void finish_wait(Ui& ui, uint32_t now, void (*hook)(uint32_t) = nullptr, uint32_t limit = 40000) {
    uint32_t t = now;
    while (ui.charger_test_stage() == kWaitStage && t < now + limit) {
        t += 20;
        fusb302::service();
        if (hook) hook(t);
        ui.tick(t);
    }
    g_wait_end = t;
}
// The confirming press, then the wait out: the run (or a refusal on Review) is what the caller sees next.
static void confirm_press(Ui& ui, uint32_t now = 1200) {
    confirm_press_nowait(ui, now);
    finish_wait(ui, now);
}
// Both presses and the wait: the whole START.
static void start_run(Ui& ui, uint32_t now = 1200) {
    start_press(ui, now);
    confirm_press(ui, now + 100);
}
// Nothing of START has reached the hardware: no Rd, no Ra, no identity, no e-marker scan.
static void nothing_armed_stub() {
    CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.rd_run_changes, 0);
    CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.scans, 0);
}
static void no_operations() {
    CHECK_EQ(g_stub.requests + g_stub.releases + g_stub.fc_starts + g_stub.fc_retargets, 0);
    CHECK_EQ(g_stub.rescans + g_stub.scans + g_stub.lib_saves + g_stub.spoof_arms, 0);
}
static void read_results(Ui& ui) {
    using namespace remote;
    const auto& runner = ui.charger_test_results();
    const auto state = runner.state();
    const auto revision = runner.revision();
    const auto index = runner.index();
    const auto* storage = runner.steps().data();
    const auto requests = g_stub.requests, releases = g_stub.releases, fc_starts = g_stub.fc_starts;
    Fake backend;
    backend.test_results = charger_test_snapshot(runner, ui.charger_test_selection(), ui.charger_test_stage());
    std::array<uint8_t, 64> req{0xA5, 0x4B, 0x0B, 42, 1, 2}, rsp{};
    CHECK_EQ(handle_request(req, backend, rsp), true);
    CHECK_EQ(rsp[4], 0); CHECK_EQ(rsp[5], 42);
    CHECK_EQ(rsp[15], static_cast<uint8_t>(state));
    req[4] = 10;
    for (unsigned n = 0; n < 4; ++n) {
        req[7 + n] = runner.run_id() >> (n * 8);
        req[11 + n] = revision >> (n * 8);
    }
    for (unsigned n = 0; n < runner.steps().size(); ++n) {
        req[6] = n;
        CHECK_EQ(handle_request(req, backend, rsp), true);
        CHECK_EQ(rsp[4], 0);
        CHECK_EQ(rsp[19], n);
    }
    CHECK_EQ(runner.state(), state); CHECK_EQ(runner.revision(), revision); CHECK_EQ(runner.index(), index);
    CHECK_EQ(runner.steps().data() == storage, true);
    CHECK_EQ(g_stub.requests, requests); CHECK_EQ(g_stub.releases, releases); CHECK_EQ(g_stub.fc_starts, fc_starts);
    CHECK_EQ(backend.fc_calls + backend.releases + backend.resets + backend.store_calls, 0);
}
static void test_confirmation_and_capture() {
    fixture(); Ui ui; open(ui);
    CHECK_EQ(ui.list_state().count, 4);   // Tests, Depth, Spoof, START (no run to view yet)
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);   // the OEM units come first in the default order: keep the timeline short
    review(ui);
    start_press(ui, 1300);
    CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.requests, 0);
    ui.tick(6500); // confirmation expires
    start_press(ui, 6600);
    CHECK_EQ(ui.charger_test_busy(), false);
    ui.on_button(Button::Ok, ButtonEvent::Short, 6700);
    CHECK_EQ(ui.charger_test_busy(), true);
    CHECK_EQ(g_stub.requests, 0);
    read_results(ui); // active baseline: remote retrieval cannot request the first target
    CHECK_EQ(capture_begin(ui), true);
    for (int n = 0; n < kCaptureStrips; ++n) capture_strip(ui, n, 7000 + n * 100);
    capture_end(ui, 9500);
    CHECK_EQ(g_stub.requests, 0); // screenshot rendering cannot advance or start the runner
    // The Pd unit detaches and attaches before its first row: tick until the first request.
    uint32_t now = 6800;
    for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.requests, 1); CHECK_EQ(g_stub.last_confirmed, true);
    read_results(ui); // requesting
    CHECK_EQ(ui.trigger({1, 5000, 1000}, now + 100, true).err, pd::Err::Busy);
    CHECK_EQ(ui.run_action(Action::PdRescan, now + 100), false);
    CHECK_EQ(g_stub.rescans, 0);
    const int fc_stops = g_stub.fc_stops;   // an fc reset never ends a run silently (2026-12-08); stop is the explicit way
    CHECK_EQ(ui.run_action(Action::FcReset, now + 100), false);
    CHECK_EQ(g_stub.fc_stops, fc_stops);
    CHECK_EQ(ui.charger_test_busy(), true);
    ui.goto_page(static_cast<uint8_t>(Page::Home), now + 200);
    CHECK_EQ(g_stub.releases > 0, true);
    read_results(ui); // releasing
    for (now += 300; now <= 400000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    read_results(ui); // finished stopped results
}
static void test_fake_offers_refused() {
    fixture(); Ui ui; open(ui);
    ui.debug_fake_pdos(7, 1100);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1200);
    review(ui, 1300);
    start_press(ui, 1400);
    start_press(ui, 1500);
    CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.requests, 0);
    CHECK_EQ(g_stub.fc_starts, 0);
    ui.debug_fake_pdos(0, 1600);
}
static void test_group_selection_and_empty_refusal() {
    fixture(); Ui ui; open(ui);
    custom(ui); CHECK_EQ(ui.charger_test_cursor(), 0);
    move(ui, kFamPd); long_ok(ui);   // long OK opens the family's entries (the USB PD family has two: PD fixed, PPS)
    CHECK_EQ(ui.charger_test_stage(), 1); CHECK_EQ(ui.list_state().count, 2);
    press(ui, Button::Ok);           // the first entry, PD fixed, off
    CHECK_EQ(ui.charger_test_selection() & ct::bit(A::Pd2Fixed), 0);
    press(ui, Button::Ok); CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    move(ui, 1); CHECK_EQ(ui.list_state().offset, 0);
    press(ui, Button::Ok);           // PPS off
    CHECK_EQ(ui.charger_test_selection() & ct::kPpsAlgorithms, 0);
    press(ui, Button::Ok); CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    long_ok(ui);                     // long OK on an entry page toggles the whole group
    CHECK_EQ(ui.charger_test_selection() & (ct::kPdFixedAlgorithms | ct::kPpsAlgorithms), 0);
    long_ok(ui); CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_stage(), kCustomStage); CHECK_EQ(ui.charger_test_cursor(), kFamPd);
    // Short OK on a family toggles all of it: clear every family that can be toggled (Xiaomi rides the PD unit).
    top(ui);
    for (const int f : {kFamHuawei, kFamSamsung, kFamOppo, kFamPd, kFamQc}) { top(ui); move(ui, f); press(ui, Button::Ok); }
    CHECK_EQ(algos(ui), 0);
    top(ui); move(ui, kFamDone); press(ui, Button::Ok);   // Done: Review
    CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    start_press(ui, 1300); start_press(ui, 1400);
    CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(ui.charger_test_results().run_id(), 0);
    no_operations();
    tests(ui); top(ui); move(ui, kAllRow); press(ui, Button::Ok);   // the "All tests" preset brings the defaults back
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
}
// Long OK on a Custom family opens its entries; on an entries page it toggles the whole group: all selected -> none,
// otherwise -> all of it.
static void test_long_ok_toggles_a_group() {
    fixture(); Ui ui; open(ui);
    const auto long_ok = [&] { ui.on_button(Button::Ok, ButtonEvent::Long, 1200); };
    const uint32_t qc = ct::bit(A::Qc2) | ct::bit(A::Qc3) | ct::bit(A::Qc3Plus);
    tests(ui); top(ui); move(ui, kLegacyRow); long_ok();      // a Tests preset row: long OK does nothing at all
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms); CHECK_EQ(ui.charger_test_stage(), 0);
    custom(ui);
    top(ui); move(ui, kFamQc); long_ok();                     // on a family row long OK opens its entries
    CHECK_EQ(ui.charger_test_stage(), 1); CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    long_ok();                                                // inside the entries: all on -> all off
    CHECK_EQ(ui.charger_test_selection() & qc, 0); CHECK_EQ(ui.charger_test_stage(), 1);
    press(ui, Button::Ok);                                    // the first entry, QC2, back on
    CHECK_EQ(ui.charger_test_selection() & qc, ct::bit(A::Qc2));
    long_ok();                                                // some on -> all on
    CHECK_EQ(ui.charger_test_selection() & qc, qc);
    long_ok(); CHECK_EQ(ui.charger_test_selection() & qc, 0);
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_cursor(), kFamQc);
    top(ui); move(ui, kFamDone); long_ok();                   // the Done row ignores a long OK
    CHECK_EQ(ui.charger_test_stage(), kCustomStage); CHECK_EQ(ui.charger_test_selection() & qc, 0);
    top(ui); move(ui, kFamXiaomi); long_ok();                 // Xiaomi has no entries of its own: long OK ignored
    CHECK_EQ(ui.charger_test_stage(), kCustomStage); CHECK_EQ(ui.charger_test_selection() & qc, 0);
    // Class B (20 V) belongs to the QC group: it was on by default and went off with the group.
    CHECK_EQ(ui.charger_test_selection() & (ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB)), 0);
    top(ui); move(ui, kFamQc); long_ok(); long_ok();          // open the QC entries, then the whole group, Class B included, on
    CHECK_EQ(ui.charger_test_selection() & (ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB)),
             ct::bit(A::Qc2ClassB) | ct::bit(A::Qc3ClassB));
    no_operations();
}
static emlib::Entry saved(unsigned seq) {
    const uint32_t v[5] = {0xFF00A041, 0x1800203C, 123, seq << 16, 0x00182052};
    emlib::Entry e;
    e.seq = seq; e.version = 1; e.rec = emrec::make(v, 2);
    std::snprintf(e.name.data(), e.name.size(), "Host identity %u", seq);
    return e;
}
// Option B: at rotation 0 the content surface sits kOx px in from the panel edge (the button strip is on the left); every
// content-relative x below is shifted by it. PANEL[] reads the panel in content coordinates.
static const int kOx = compute_layout(orientation_for(0).edge, kSlotCenters, kSlotLens, kPanelThickness).twin_content.x;
#define PANEL (g_panel + kOx)
static const Surface kContent0 = {int16_t(kOx), 0, kTwinContentW, kTwinContentH};
// Kit RowList look: rows of kit::kRowH from `y0` (the body top), the 16 px text at kit::kTextX, the marker at kit::kMarkX, the
// focus rail x 0..2. A focused row with a note opens kit::kFocusExtra more (`open` = that row; the rows below it shift down).
static int row_top(int row, int open = -1, int y0 = kit::kBodyY) {
    return y0 + row * kit::kRowH + (open >= 0 && row > open ? kit::kFocusExtra : 0);
}
static int wizard_text_y(int row, int open = -1, int y0 = kit::kBodyY) {
    return row_top(row, open, y0) + kit::row_text_y(kit::kRowH, kSmall.height);
}
constexpr int kSavedRoom = kit::kTailX - 40 - 8 - kit::kTextX;   // a saved clone's name: the room before the dim "saved" tail
constexpr int kNoTailRoom = kTwinContentW - ListView::kBarW - kit::kTextX;   // a row with no rating column and no tail: up to the scroll lane
constexpr int kNextPillRoom = kit::kTailX - pill_width(text_cells("NEXT")) - kit::kTailGap - kit::kTextX;   // room beside a NEXT pill
// The Results best line as the page draws its text: a kind or FC word's cells are blank (the kit badge sits on them), a 2-letter
// word ("PD", "Mi") takes a third cell when the 25-cell line has one to spare.
[[maybe_unused]] static std::string best_shown(const std::string &line) {
    std::string out;
    size_t spare = line.size() < 25 ? 25 - line.size() : 0;
    for (size_t at = 0; at <= line.size();) {
        const size_t e = std::min(line.find(' ', at), line.size());
        const std::string w = line.substr(at, e - at);
        if (kit::kind_of_word(w) != kit::OfferKind::None || !kit::fc_badge_word(w).empty()) {
            size_t cells = w.size();
            if (cells < 3 && spare) { cells = 3; spare--; }
            out.append(cells, ' ');
        } else {
            out += w;
        }
        if (e < line.size()) out += ' ';
        at = e + 1;
    }
    return out;
}

static void check_text_at(const Font& font, int y, std::string_view text, uint16_t color, uint16_t bg, int x0 = kit::kTextX) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    gfx_text(kContent0, font, x0, y, text, color, bg);
    unsigned diff = 0;
    int first = -1;
    for (int yy = y; yy < y + font.height; ++yy)
        for (int x = x0; x < x0 + text_width(font, text); ++x)
            if (PANEL[yy * LCD_WIDTH + x] != bg &&
                actual[yy * LCD_WIDTH + kOx + x] == bg) {
                if (first < 0) first = yy * LCD_WIDTH + kOx + x;
                ++diff;
            }
    if (diff) std::fprintf(stderr, "  text '%.*s' at x=%d y=%d differs first x=%d y=%d got=%04x want=%04x\n",
                           int(text.size()), text.data(), x0, y, first % LCD_WIDTH, first / LCD_WIDTH,
                           actual[first], PANEL[(first / LCD_WIDTH) * LCD_WIDTH + first % LCD_WIDTH - kOx]);
    if (diff && text.size() <= 40) {
        int best = 0x7fffffff, best_y = y, best_x = x0;
        for (int cy = std::max(0, y - 30); cy <= std::min(239, y + 30); ++cy) {
          for (int cx = std::max(0, x0 - 32); cx <= std::min<int>(kTwinContentW - text_width(font, text), x0 + 32); ++cx) {
            std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> expected;
            std::copy_n(actual.data(), expected.size(), expected.begin());
            std::copy(expected.begin(), expected.end(), g_panel);
            gfx_text(kContent0, font, cx, cy, text, color, bg);
            int n = 0;
            for (int yy = cy; yy < cy + font.height; ++yy)
                for (int x = cx; x < cx + text_width(font, text); ++x)
                    if (PANEL[yy * LCD_WIDTH + x] != bg &&
                        actual[yy * LCD_WIDTH + kOx + x] == bg) ++n;
            std::copy(expected.begin(), expected.end(), g_panel);
            if (n < best) { best = n; best_x = cx; best_y = cy; }
          }
        }
        std::fprintf(stderr, "    best nearby x=%d y=%d differing ink=%d\n", best_x, best_y, best);
    }
    CHECK_EQ(diff, 0);
    std::copy(actual.begin(), actual.end(), g_panel);
}
// A list row's text (16 px, cut to `width` px as the kit does: the room before the tail / column; `open` = the focused row
// when it shows a note; `x0` = kit::text_x of the list: kTextX when it has markers).
static void check_row_text(int row, std::string_view text, uint16_t color, uint16_t bg, int open = -1,
                           int width = kit::kTailX - kit::kTextX, int y0 = kit::kBodyY, int x0 = kit::kTextX) {
    char buf[kFitBuf];
    check_text_at(kSmall, wizard_text_y(row, open, y0), fit_data(kSmall, text, width, buf), color, bg, x0);   // the expected cut, not a copy check
}
// The focused row's note line (12 px dim, under the text).
static void check_row_note(int row, std::string_view note, int y0 = kit::kBodyY) {
    char buf[kFitBuf];
    check_text_at(kLabelFont, row_top(row, -1, y0) + kit::kNoteDy, fit_text(kLabelFont, note, kit::kNoteMaxPx, buf), kOnFocusDim, kFocusFill);
}
// A marker (radio, box, tick) is "on" when its 8 x 8 interior holds ink over the row ground; off, the interior is all ground.
static void check_radio(int row, bool on, int open = -1, uint16_t ground = kBg, int y0 = kit::kBodyY) {
    unsigned ink = 0;
    for (int y = 2; y < 10; ++y)
        for (int x = 2; x < 10; ++x)
            ink += PANEL[(row_top(row, open, y0) + 7 + y) * LCD_WIDTH + kit::kMarkX + x] != ground;
    CHECK_EQ(ink != 0, on);
}
// A list row's tail pill as the kit draws it: a kPillH-high rounded fill whose right edge is kit::kTailX, the 12 px tag
// inside (`open` = the focused row when it shows a note, which shifts the rows below it).
static void check_row_pill(int row, std::string_view tag, uint16_t color, uint16_t tint, int open = -1, int y0 = kit::kBodyY) {
    const int pw = pill_width(text_cells(tag));
    const int16_t px0 = static_cast<int16_t>(kit::kTailX - pw);
    const int y = row_top(row, open, y0);
    const int16_t py = static_cast<int16_t>(y + 1 + (kit::kRowH - 1 - kPillH) / 2);
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    gfx_fill(kContent0, px0, py, pw, kPillH, tint);
    gfx_text(kContent0, kLabelFont, px0 + 4, py + 1, tag, color, tint);
    unsigned diff = 0;
    for (int yy = y; yy < y + kit::kRowH; ++yy)
        for (int x = px0; x < kit::kTailX; ++x)
            if (actual[yy * LCD_WIDTH + kOx + x] != PANEL[yy * LCD_WIDTH + x]) {
                if (diff == 0)
                    std::fprintf(stderr, "  pill '%.*s' row %d first x=%d y=%d got=%04x want=%04x\n",
                                 int(tag.size()), tag.data(), row, kOx + x, yy,
                                 actual[yy * LCD_WIDTH + kOx + x], PANEL[yy * LCD_WIDTH + x]);
                ++diff;
            }
    CHECK_EQ(diff, 0);
    std::copy(actual.begin(), actual.end(), g_panel);
}
static void test_selection_and_focus_rendering() {
    fixture(); g_stub.lib = {saved(1), saved(2)};
    Ui ui; open(ui); tests(ui); ui.tick(1200); settle(ui, 1200);
    // The Tests list: the focused first row is open (its note), the rail is lit; the preset in force has its radio on.
    check_row_text(kAllRow, "All tests", kText, kFocusFill, kAllRow, 150);
    check_radio(kAllRow, true, kAllRow, kFocusFill);
    CHECK_EQ(PANEL[(row_top(kAllRow) + 4) * LCD_WIDTH + 1], kFocus);
    check_row_note(kAllRow, "PD, QC, UFCS, vendor modes");
    check_row_text(kPdRow, "PD only", kText, kBg, kAllRow, 150); check_radio(kPdRow, false, kAllRow);
    check_row_text(kLegacyRow, "Legacy only", kText, kBg, kAllRow, 150);
    check_row_text(kCustomRow, "Custom...", kText, kBg, kAllRow, 150); check_radio(kCustomRow, false, kAllRow);
    top(ui, 1220); move(ui, kPdRow, 1220); ui.tick(1220); settle(ui, 1220);
    check_row_text(kAllRow, "All tests", kText, kBg, kPdRow, 150); check_radio(kAllRow, true, kPdRow);
    check_row_text(kPdRow, "PD only", kText, kFocusFill, kPdRow, 150); check_radio(kPdRow, false, kPdRow, kFocusFill);
    press(ui, Button::Ok, 1230); ui.tick(1230); settle(ui, 1230);   // a preset pick selects and returns to Review
    CHECK_EQ(algos(ui), kPdMask); CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    tests(ui, 1235); ui.tick(1240); settle(ui, 1240);   // the list opens on the preset in force, now with its radio on
    CHECK_EQ(ui.charger_test_cursor(), kPdRow);
    check_radio(kPdRow, true, kPdRow, kFocusFill); check_radio(kAllRow, false, kPdRow);
    press(ui, Button::Minus, 1245); press(ui, Button::Ok, 1245);   // back to the defaults
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    tests(ui, 1246); ui.tick(1250); settle(ui, 1250);
    check_radio(kAllRow, true, kAllRow, kFocusFill);
    custom(ui, 1255); ui.tick(1255); settle(ui, 1255);   // the families: Box3 markers, the focused one open with its note
    check_row_text(kFamHuawei, "Huawei/Honor", kText, kFocusFill, kFamHuawei, 120); check_radio(kFamHuawei, true, kFamHuawei, kFocusFill);
    move(ui, kFamPd, 1260); ui.tick(1260); settle(ui, 1260);
    check_row_text(kFamPd, "USB PD", kText, kFocusFill, kFamPd, 100); check_radio(kFamPd, true, kFamPd, kFocusFill);
    check_row_text(kFamXiaomi, "Xiaomi/Redmi", kDim, kBg, kFamPd, 120);   // mirrors the PD selection, no count of its own
    check_radio(kFamXiaomi, true, kFamPd);
    press(ui, Button::Ok, 1300); ui.tick(1300); settle(ui, 1300);   // a short OK toggles the family
    check_radio(kFamPd, false, kFamPd, kFocusFill); check_radio(kFamXiaomi, false, kFamPd);
    long_ok(ui, 1310); ui.tick(1310); settle(ui, 1310);             // a long OK opens its entries
    CHECK_EQ(ui.charger_test_stage(), 1);
    check_row_text(0, "PD fixed", kText, kFocusFill, 0, 150); check_radio(0, false, 0, kFocusFill);
    move(ui, 1, 1350); ui.tick(1350); settle(ui, 1350);
    check_row_text(1, "PPS", kText, kFocusFill, 1, 150); check_radio(1, false, 1, kFocusFill);
    press(ui, Button::Ok, 1400); ui.tick(1400); settle(ui, 1400);
    check_radio(1, true, 1, kFocusFill); check_radio(0, false, 1);
    open_row(ui, kSpoofRow, 1450); ui.tick(1500); settle(ui, 1500);
    CHECK_EQ(ui.charger_test_stage(), kCableStage);
    check_row_text(kOffRow, "Off (real cable)", kText, kFocusFill, kOffRow, kNoTailRoom);
    check_radio(kOffRow, true, kOffRow, kFocusFill);
    move(ui, kSavedRow, 1800); press(ui, Button::Ok, 1800);   // pick the first saved clone: selects and returns to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    open_row(ui, kSpoofRow, 1850); ui.tick(1900); settle(ui, 1900);             // the list opens on the cable in force: clone 1
    CHECK_EQ(ui.charger_test_cursor(), kSavedRow);
    const int off = ui.list_state().offset;
    check_row_text(kSavedRow - off, "Host identity 1", kText, kFocusFill, kSavedRow, kSavedRoom);
    check_radio(kSavedRow - off, true, kSavedRow, kFocusFill);
    if (off == 0) {
        check_row_text(kOffRow, "Off (real cable)", kText, kBg, kSavedRow, kNoTailRoom);
        check_radio(kOffRow, false, kSavedRow);
    }
    no_operations();   // picking arms nothing: no spoof, no scan, no save
}

static void test_long_identity_rendering() {
    fixture();
    auto identity = saved(1);
    std::snprintf(identity.name.data(), identity.name.size(), "ABCDEFGHIJKLMNOPQRSTUVWX");
    g_stub.lib = {identity};
    Ui ui; open(ui); cable(ui);
    move(ui, kSavedRow); press(ui, Button::Ok);   // the pick returns to Review; the list opens with the cursor on the clone
    open_row(ui, kSpoofRow, 1250); ui.tick(1300); settle(ui, 1300);
    CHECK_EQ(ui.charger_test_stage(), 2);
    // External names yield the tail and use the full no-tail lane; fit_data keeps clipping counted.
    constexpr int kRoom = kTwinContentW - ListView::kBarW - kit::kTextX;
    const int vis = kSavedRow - ui.list_state().offset;
    check_row_text(vis, "ABCDEFGHIJKLMNOPQRSTUVWX", kText, kFocusFill, kSavedRow, kRoom);
    for (uint8_t r = 0; r < rotations(); ++r) {
        ui.set_rotation(r, 1300); settle(ui, 1300);
        const Rect box = compute_layout(orientation_for(r).edge, kSlotCenters, kSlotLens, kPanelThickness).twin_content;
        const int x = box.x + kit::kTextX * box.w / kTwinContentW;
        const int y = box.y + wizard_text_y(vis) * box.h / 240;
        uint16_t lut[16], line[240];
        make_blend_lut(kText, kFocusFill, lut);
        for (int row = 0; row < kSmall.height; ++row) {
            char fit[kFitBuf];
            const int n = render_row(kSmall, fit_data(kSmall, "ABCDEFGHIJKLMNOPQRSTUVWX", kRoom, fit), row, lut, line, 240);
            CHECK_EQ(std::equal(line, line + n, g_panel + (y + row) * LCD_WIDTH + x), true);
        }
        std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> expected;
        std::copy_n(g_panel, expected.size(), expected.begin());
        CHECK_EQ(capture_begin(ui), true);
        for (int strip = 0; strip < kCaptureStrips; ++strip) {
            const uint16_t *pixels = capture_strip(ui, strip, 1300);
            CHECK_EQ(std::equal(pixels, pixels + kCaptureStripPixels,
                                expected.begin() + strip * kCaptureStripPixels), true);
        }
        capture_end(ui, 1300);
    }
    press(ui, Button::Back, 1400);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    CHECK_EQ(g_stub.spoof_arms, 0);
    no_operations();
}
// One identity list: picking only selects. Nothing is armed until START, the Review page shows the choice, and the
// library is never written.
static void test_cable_pick_only_selects_and_start_arms() {
    fixture(); g_stub.lib = {saved(1), saved(2)}; const auto before = g_stub.lib;
    Ui ui; open(ui); cable(ui);
    CHECK_EQ(ui.list_state().count, kSavedRow + 2);
    CHECK_EQ(ui.charger_test_cable_info().choice == ctcable::Choice{}, true);   // the default is Off
    pick_row(ui, kSavedRow + 1);
    CHECK_EQ(ui.charger_test_stage(), 4);   // the pick returns to Review
    CHECK_EQ((ui.charger_test_cable_info().choice == ctcable::Choice{ctcable::Kind::Saved, 2}), true);
    CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.spoof_on, false);
    open_row(ui, kSpoofRow); CHECK_EQ(ui.charger_test_cursor(), kSavedRow + 1);   // the list opens on the pick
    pick_row(ui, kOffRow); CHECK_EQ(ui.charger_test_cable_info().choice == ctcable::Choice{}, true);
    open_row(ui, kSpoofRow);
    pick_row(ui, kBuiltinRow + 1);
    CHECK_EQ((ui.charger_test_cable_info().choice == ctcable::Choice{ctcable::Kind::Builtin, 2}), true);
    open_row(ui, kSpoofRow);
    pick_row(ui, kSavedRow + 1);
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1300);   // leaving the page arms nothing either
    CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_arms, 0);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1400);
    cable(ui, 1500); pick_row(ui, kSavedRow + 1, 1500);   // the pick goes on to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    start_press(ui, 1600);                        // the first OK only opens the confirmation: the clone is not armed yet
    CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_arms, 0);
    confirm_press(ui, 1700);                      // the second arms the chosen clone: the guard cannot judge in the stub, it goes on
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == before[1].rec, true);
    CHECK_EQ(g_stub.spoof_arms, 1);
    CHECK_EQ(g_stub.cable_limits.max_mv, 20000); CHECK_EQ(g_stub.cable_limits.max_ma, 3000);
    CHECK_EQ(g_stub.lib.size(), before.size());
    for (unsigned i = 0; i < before.size(); ++i) {
        CHECK_EQ(g_stub.lib[i].rec == before[i].rec, true); CHECK_EQ(g_stub.lib[i].name == before[i].name, true);
    }
    CHECK_EQ(g_stub.scans + g_stub.lib_saves + g_stub.requests + g_stub.fc_starts, 0);
}
// START with Off disarms whatever is armed: a spoof armed from Tools (or the remote) goes with the START, the pick
// (Off) takes over and arms nothing.
static void test_start_with_off_disarms_a_tools_spoof() {
    fixture(); g_stub.lib = {saved(1)};
    g_stub.spoof_on = true; g_stub.spoof_record = g_stub.lib[0].rec; ++g_stub.spoof_generation;
    Ui ui; open(ui); review(ui); start_run(ui, 1300);
    CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_disarms, 1); CHECK_EQ(g_stub.spoof_arms, 0);
}
static void test_cable_page_never_writes_flash() {
    // The "Try QC after PD" row is gone: every unit detaches on its own, so the cable page has no
    // preference to store. Moving around and pressing OK on its rows never writes flash.
    fixture(); g_stub.prefs = {}; g_stub.prefs_sets = 0;
    Ui ui; open(ui); cable(ui); move(ui, 3); press(ui, Button::Ok);
    CHECK_EQ(g_stub.prefs_sets, 0);
    open_row(ui, kSpoofRow); move(ui, 1); press(ui, Button::Ok);
    CHECK_EQ(g_stub.prefs_sets, 0);
    CHECK_EQ(g_stub.prefs.qc_after_pd, false);
}
// The refusals now come on START, where the identity is armed; each leaves nothing armed.
static void test_spoof_refusals_and_shared_busy() {
    for (unsigned mode = 0; mode < 9; ++mode) {
        fixture(); g_stub.lib = {saved(1)}; Ui ui; open(ui); cable(ui); pick_row(ui, kSavedRow);
        if (mode == 0) g_stub.lib.clear();
        if (mode == 1) g_stub.lib[0].rec[0] ^= 1;
        if (mode == 3) g_stub.fc_state = static_cast<int>(fc::State::Active);
        if (mode == 4) g_stub.fc_scanning = true;
        if (mode == 5) g_stub.sink.held = true;
        if (mode == 6) g_stub.sink.epr_mode = true;
        if (mode == 7) g_stub.ident.state = pd::IdState::Running;
        if (mode == 8) g_stub.sink.state = pd::SinkState::Aborting;
        CHECK_EQ(ui.charger_test_stage(), 4);   // the pick went on to Review
        if (mode == 2) { g_stub.inl = true; g_stub.link_inline = true; }   // after the page's own ticks, which recompute the link state
        start_run(ui, 1300);
        CHECK_EQ(g_stub.spoof_on, false);
        CHECK_EQ(g_stub.spoof_arms, mode == 1 ? 1 : 0);   // a damaged record reaches the driver, which refuses it; the rest stop before it
        if (mode >= 3) CHECK_EQ(ui.spoof_busy(), true);
        CHECK_EQ(g_stub.scans + g_stub.lib_saves + g_stub.requests + g_stub.fc_starts, 0);
    }
}
static void test_confirmation_bound_to_exact_proposal() {
    for (unsigned mode = 0; mode < 12; ++mode) {
        fixture(); Ui ui; open(ui); review(ui); start_press(ui, 1300);
        if (mode == 0) ++g_stub.session;
        if (mode == 1) ++g_stub.caps.pdos[0].raw;
        if (mode == 2) g_stub.caps.spec_rev = 1;
        if (mode == 3) g_stub.caps.active_cc = 2;
        if (mode == 4) g_stub.caps.epr_partial = true;
        if (mode == 5) g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
        if (mode == 6) g_stub.power_chip = power::Chip::Ina228;
        if (mode == 7) g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 2};
        if (mode == 8) { g_stub.spoof_on = true; ++g_stub.spoof_generation; }
        if (mode == 9) g_stub.pd_traffic = true;
        if (mode == 10) ui.set_rotation(1, 1400);
        if (mode == 11) {
            press(ui, Button::Minus, 1400); press(ui, Button::Plus, 1450);
        }
        ui.tick(1500); start_press(ui, 1600);
        CHECK_EQ(ui.charger_test_busy(), false);
        press(ui, Button::Ok, 1700); CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(g_stub.requests, 0); CHECK_EQ(g_stub.spoof_arms, 0);
    }
    fixture(); Ui repeated; open(repeated); review(repeated); start_press(repeated, 1300);
    ++g_stub.caps.rx_count; g_stub.caps.raw_header ^= 1u << 9;
    repeated.tick(1400); press(repeated, Button::Ok, 1500);
    CHECK_EQ(repeated.charger_test_busy(), true); // identical offers don't invalidate on MessageID alone

    fixture(); Ui wrap; open(wrap); review(wrap, 0xffffec78u); start_press(wrap, 0xffffec78u);
    press(wrap, Button::Ok, 0xffffff00u);
    CHECK_EQ(wrap.charger_test_busy(), true); // a deadline of zero is still an active confirmation
}
static void test_skip_results_and_deselection() {
    fixture(); g_stub.fc_answers = false; Ui ui; open(ui); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (uint32_t t = 1500; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6); CHECK_EQ(ui.charger_test_results().steps().size(), 4);
    for (const auto& s : ui.charger_test_results().steps()) {   // the stub's fast-charge source never answers: every VIVO level times out
        CHECK_EQ(s.verdict, ct::Verdict::Fail); CHECK_EQ(s.reason, ct::Reason::Timeout);
    }
    CHECK_EQ(g_stub.requests + g_stub.releases, 0);   // legacy rows never talk PD
    CHECK_EQ(g_stub.rescans + g_stub.scans + g_stub.lib_saves + g_stub.spoof_arms, 0);
    read_results(ui);
    top(ui); press(ui, Button::Ok); CHECK_EQ(ui.charger_test_stage(), 7);   // the grid has no separator rows: line 0 is a unit, OK opens its steps
    move(ui, 1); press(ui, Button::Ok); CHECK_EQ(ui.charger_test_stage(), 7);   // a step's OK is a toast, the list stays
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_stage(), 6);
    press(ui, Button::Back);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
    CHECK_EQ(algos(ui), ct::bit(A::Vivo));
    CHECK_EQ(g_stub.requests + g_stub.releases, 0);
    CHECK_EQ(g_stub.rescans + g_stub.scans + g_stub.lib_saves + g_stub.spoof_arms, 0);
}
static void test_navigation_and_stop_controls() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        fixture(); Ui ui; open(ui); review(ui); start_press(ui, 1300);
        if (mode == 0) press(ui, Button::Back, 1400);
        if (mode == 1) press(ui, Button::Plus, 1400);
        if (mode == 2) ui.goto_page(static_cast<uint8_t>(Page::Home), 1400);
        if (mode == 3) ui.on_button(Button::Plus, ButtonEvent::Long, 1400);
        no_operations();
        if (mode < 2) {
            start_press(ui, 1500); CHECK_EQ(ui.charger_test_busy(), false);
        }
    }
    for (unsigned mode = 0; mode < 4; ++mode) {
        fixture(); Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t now = 1500;   // the Pd unit detaches and attaches first: tick until its first request
        for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
        CHECK_EQ(g_stub.requests, 1);
        if (mode == 0) press(ui, Button::Back, now);
        if (mode == 1) {   // OK is free while running: nothing stops until BACK
            press(ui, Button::Ok, now);
            CHECK_EQ(g_stub.releases, 0);
            press(ui, Button::Back, now);
        }
        if (mode == 2) ui.on_button(Button::Back, ButtonEvent::Long, now);   // straight to the Meter: leaving stops the run
        if (mode == 3) CHECK_EQ(ui.on_button(Button::Back, ButtonEvent::Hold, now), UiAction::None);   // stops the run, no reboot
        CHECK_EQ(g_stub.releases, 1); CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(ui.spoof_busy(), true);
        for (const uint32_t end = now + 20000; now <= end && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.requests, 1);
    }
}
// Soak 2026-12-04: an Unsafe run (VBUS left above 5 V after the release) refused START and `pd attach` until a host `pd release`.
// BACK on it now ends it: the sink is asked once more, the run stops, START works again.
static void test_back_ends_an_unsafe_run() {
    fixture(); Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1500;
    for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.requests, 1);
    press(ui, Button::Back, now);   // the stop's release; the source never follows it
    g_stub.pm.vbus_mv = g_stub.pm_fast_mv = 9000; g_stub.pm_fast_set = true;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok; g_stub.sink.pos = 2; g_stub.sink.mv = 9000;
    g_stub.sink.held = true;
    for (const uint32_t end = now + 12000; now <= end; now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Unsafe));
    CHECK_EQ(ui.charger_test_busy(), true);
    CHECK_EQ(g_stub.cmd_detaches, 1);   // the last resort: the CC opened (the run's own ownership is not a refusal), and the run keeps the line
    CHECK_EQ(g_stub.run_owner, true);
    const int releases = g_stub.releases;
    press(ui, Button::Back, now); ui.tick(now + 100);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Stopped));
    CHECK_EQ(int(ui.charger_test_results().reason()), int(ct::Reason::Release));
    CHECK_EQ(g_stub.releases > releases, true);
}
static bool footer_says(std::string_view text, uint16_t color);
static bool footer_shows(std::string_view text, uint16_t color = kText);
static bool view_says(Ui& ui, std::string_view text);
static bool chip_says(std::string_view words);
static std::string_view toast_says(Ui& ui);
static void test_full_help_text() {
    // Each stage's copy: the focused row opens a 12 px dim note under its text; the footer says what is picked.
    fixture(); Ui ui; open(ui); tests(ui); ui.tick(1200);
    static constexpr const char* kPresetNote[] = {"PD, QC, UFCS, vendor modes", "PD fixed, PPS, EPR, Xiaomi",
                                                  "QC, UFCS, vendor modes", "Huawei, Samsung, OPPO, vivo"};
    for (int r = 0; r < rotations(); ++r) {
        top(ui, 1210); move(ui, kAllRow + r, 1210); ui.tick(1210 + r); settle(ui, 1210 + r);
        check_row_note(kAllRow + r, kPresetNote[r]);
    }
    top(ui, 1220); move(ui, kCustomRow, 1220); ui.tick(1220); settle(ui, 1220);
    CHECK_EQ(view_says(ui, "Picked: All tests"), true);   // the remote's message; the screen raises no summary
    press(ui, Button::Ok, 1230); ui.tick(1230); settle(ui, 1230);   // Custom...
    CHECK_EQ(ui.charger_test_stage(), kCustomStage);
    CHECK_EQ(view_says(ui, ""), true);   // no "6 of 6 families on" summary (the tails count)
    top(ui, 1240); move(ui, kFamXiaomi, 1240); ui.tick(1240); settle(ui, 1240);
    check_row_note(kFamXiaomi, "Runs in PD. Nothing to toggle");   // Xiaomi / Redmi rides the PD unit
    move(ui, 1, 1250); long_ok(ui, 1250); ui.tick(1250); settle(ui, 1250);    // USB PD's entries
    CHECK_EQ(ui.charger_test_stage(), 1);
    check_row_note(0, "Fixed offers: SPR + EPR");
    move(ui, 1, 1260); ui.tick(1260); settle(ui, 1260);
    check_row_note(1, "PPS + SPR/EPR AVS offers");
    no_operations();
}
static void test_first_menu_and_pd_bundles() {
    fixture(); Ui ui; open(ui); custom(ui); open_group(ui, kFamPd);
    press(ui, Button::Ok);   // the first entry: PD fixed off
    CHECK_EQ(ui.charger_test_selection() & ct::kPdFixedAlgorithms, 0);
    CHECK_EQ(ui.charger_test_selection() & ct::kPpsAlgorithms, ct::kPpsAlgorithms);
    const auto selected = ui.charger_test_selection();
    ui.goto_page(static_cast<uint8_t>(Page::Home), 1400);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1500);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
    CHECK_EQ(ui.charger_test_selection(), selected);
    custom(ui, 1600); open_group(ui, kFamPd, 1600); move(ui, 1, 1600); press(ui, Button::Ok, 1600);   // PPS off too
    CHECK_EQ(ui.charger_test_selection() & (ct::kPdFixedAlgorithms | ct::kPpsAlgorithms), 0);
    no_operations();
}
// The four presets of the Tests list: OK picks and returns to Review, the list opens on the pick in force, and a mix that is no
// preset has its radio on "Custom...".
static void test_tests_list_presets() {
    fixture(); Ui ui; open(ui); tests(ui); ui.tick(1200);
    CHECK_EQ(ui.list_state().count, 5);
    CHECK_EQ(kPdMask & kLegacyMask, 0); CHECK_EQ(kPdMask | kLegacyMask, ct::kDefaultAlgorithms);   // two halves of "All tests"
    CHECK_EQ(kPdMask != 0 && kLegacyMask != 0, true);
    CHECK_EQ(kLegacyMask & ct::bit(A::Qc2ClassB), ct::bit(A::Qc2ClassB));   // Class B rides with the legacy half
    // "Vendor modes": the OEM D+/D- families only (no PD, no QC / UFCS), a subset of "Legacy only".
    constexpr uint32_t kVendorMask = ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc) | ct::bit(A::Vooc) |
                                     ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) | ct::bit(A::Vivo);
    CHECK_EQ(kVendorMask & ~kLegacyMask, 0);
    CHECK_EQ(kVendorMask & (ct::bit(A::Qc2) | ct::bit(A::Ufcs)), 0);
    {
        Ui v; open(v); tests(v); v.tick(1200);
        top(v); move(v, kVendorRow); press(v, Button::Ok);
        CHECK_EQ(algos(v), kVendorMask); CHECK_EQ(v.charger_test_stage(), kReviewStage); CHECK_EQ(v.charger_test_cursor(), kStartRow);
        tests(v); v.tick(1300); settle(v, 1300);
        CHECK_EQ(v.charger_test_cursor(), kVendorRow);   // the list opens on the pick
        check_row_text(kVendorRow, "Vendor modes", kText, kFocusFill, kVendorRow, 150);
        check_radio(kVendorRow, true, kVendorRow, kFocusFill); check_radio(kLegacyRow, false, kVendorRow);
    }
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    top(ui); move(ui, kPdRow); press(ui, Button::Ok);
    CHECK_EQ(algos(ui), kPdMask); CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    tests(ui); CHECK_EQ(ui.charger_test_cursor(), kPdRow);
    move(ui, 1); press(ui, Button::Ok);
    CHECK_EQ(algos(ui), kLegacyMask);
    tests(ui); CHECK_EQ(ui.charger_test_cursor(), kLegacyRow);
    ui.tick(1300); settle(ui, 1300);
    check_radio(kLegacyRow, true, kLegacyRow, kFocusFill); check_radio(kPdRow, false, kLegacyRow);
    top(ui); move(ui, kAllRow); press(ui, Button::Ok);
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    // The same preset again changes nothing (no toggle: a preset is a choice, not a switch).
    tests(ui); press(ui, Button::Ok);
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms); CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    // A hand-made mix is no preset: the radio moves to "Custom...".
    custom(ui, 1400); open_group(ui, kFamPd, 1400); press(ui, Button::Ok, 1400);   // PD fixed off
    press(ui, Button::Back); press(ui, Button::Back);
    CHECK_EQ(ui.charger_test_stage(), 0); CHECK_EQ(ui.charger_test_cursor(), kCustomRow);
    CHECK_EQ(algos(ui) != ct::kDefaultAlgorithms, true);
    ui.tick(1500); settle(ui, 1500);
    check_radio(kCustomRow, true, kCustomRow, kFocusFill); check_radio(kAllRow, false, kCustomRow);
    no_operations();
}
// The page opens on Review with the cursor on START. OK on Tests, Depth and Spoof opens the picker on the pick in force; BACK without a
// pick returns to that row, a pick to START; BACK on Review leaves the page.
static void test_review_is_the_first_page() {
    fixture(); Ui ui; open(ui);
    const auto at = [&](int stage, int row) { CHECK_EQ(ui.charger_test_stage(), stage); CHECK_EQ(ui.charger_test_cursor(), row); };
    const auto ok_word = [&] { return std::string_view(ui.labels().b[int(Button::Ok)].shrt); };
    at(kReviewStage, kStartRow); CHECK_EQ(ui.list_state().count, 4);
    CHECK_EQ(ok_word() == "Start", true);
    top(ui); at(kReviewStage, kTestsRow);
    for (const int row : {kTestsRow, kDepthRow, kSpoofRow}) {
        CHECK_EQ(ok_word() == "Open", true);
        CHECK_EQ(ui.charger_test_view().confirming, false);
        press(ui, Button::Plus); at(kReviewStage, row + 1);
    }
    open_row(ui, kTestsRow); at(kTestsStage, kAllRow);
    move(ui, 2); press(ui, Button::Back); at(kReviewStage, kTestsRow);   // no pick: nothing changed
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);
    open_row(ui, kDepthRow); CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    press(ui, Button::Back); settle(ui); CHECK_EQ(ui.menu() == Menu::Count, true); at(kReviewStage, kDepthRow);
    open_row(ui, kSpoofRow); at(kCableStage, kOffRow);   // the fixture's stored identity
    move(ui, 1); press(ui, Button::Back); at(kReviewStage, kSpoofRow);
    CHECK_EQ(ui.context().cables.selected() == ctcable::Choice{}, true);
    open_row(ui, kSpoofRow); move(ui, 1); press(ui, Button::Ok); at(kReviewStage, kStartRow);
    // Any other row disarms START, and OK there never starts anything
    press(ui, Button::Ok); CHECK_EQ(ui.charger_test_view().confirming, true);
    press(ui, Button::Minus); CHECK_EQ(ui.charger_test_view().confirming, false); at(kReviewStage, kSpoofRow);
    press(ui, Button::Plus); at(kReviewStage, kStartRow);
    no_operations();
    press(ui, Button::Back); settle(ui);
    CHECK_EQ(ui.page() == Page::ChargerTest && ui.menu() == Menu::Count, false);   // left
}
// Tests opens Custom, which opens a family's entries; BACK retreats one level at a time, Custom's Done returns to START.
static void test_back_chain() {
    fixture(); Ui ui; open(ui);
    custom(ui); press(ui, Button::Back);
    CHECK_EQ(ui.charger_test_stage(), kTestsStage); CHECK_EQ(ui.charger_test_cursor(), kCustomRow);
    custom(ui); open_group(ui, kFamPd);
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_stage(), kCustomStage); CHECK_EQ(ui.charger_test_cursor(), kFamPd);
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_stage(), kTestsStage);
    press(ui, Button::Back); CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kTestsRow);
    custom(ui); open_group(ui, kFamSamsung); press(ui, Button::Back);   // a Group page returns to Custom, whose Done ends it
    top(ui); move(ui, kFamDone);
    CHECK_EQ(std::string_view(ui.labels().b[int(Button::Ok)].shrt) == "Done", true);
    press(ui, Button::Ok);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
    no_operations();
}
// Review's table rows sit from the body top at the kit pitch (the page's no-alert layout); y of row i's text line.
static int review_row_y(int i) { return kit::kBodyY + i * kit::kRowH + kit::row_text_y(kit::kRowH, kSmall.height); }
// A Review row that opens: the key at x6, the value at x54, the dim `tail` right-aligned before the chevron. Focused: the list focus.
static void check_review_open_row(int row, std::string_view key, std::string_view value, std::string_view tail, bool lit = false,
                                  uint16_t color = kText) {
    const int y = review_row_y(row);
    const uint16_t bg = lit ? kFocusFill : kBg, dim = lit ? kOnFocusDim : kDim;
    char buf[kFitBuf];
    check_text_at(kSmall, y, key, dim, bg, 6);
    check_text_at(kSmall, y, fit_data(kSmall, value, 16 * kSmall.adv, buf), color, bg, 54);
    if (!tail.empty()) check_text_at(kSmall, y, tail, dim, bg, kit::kOpenChevronX - text_width(kSmall, tail));
    CHECK_EQ(PANEL[(row_top(row) + 13) * LCD_WIDTH + 1], lit ? kFocusBar : kBg);
    unsigned chevron = 0;
    for (int dy = 1; dy < kit::kRowH; ++dy)
        for (int x = kit::kTailX - 6; x < kit::kTailX; ++x) chevron += PANEL[(row_top(row) + dy) * LCD_WIDTH + x] == dim;
    CHECK_EQ(chevron, 18u);
}
// Review's Spoof row is the identity the START presents ("Xiaomi 6A": the name, the rating its dim tail; a clone's name whole). The
// armed state is not part of the line: it is on the identity list (the ARMED pill) and in the Refuse / Waiting stages.
static void check_review_spoof(std::string_view text, uint16_t color, bool clone = false) {
    const size_t at = clone ? std::string_view::npos : text.find(' ');
    check_review_open_row(kSpoofRow, "Spoof", text.substr(0, at), at == std::string_view::npos ? std::string_view{} : text.substr(at + 1), false, color);
}
// The face name of a built-in chip ("Xiaomi 6A" -> "Xiaomi"): the rating is the dim second column of its row.
static std::string face_name(std::string_view label) { return std::string(label.substr(0, label.find(' '))); }
static void test_review_shows_the_armed_identity() {
    fixture(); Ui ui; open(ui);
    cable(ui); pick_row(ui, kBuiltinRow + 1);                // the pick returns to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    ui.tick(1300);
    const std::string label(emrec::builtin_info(2).label);
    check_review_spoof(label, kText);                        // selected, not armed
    start_press(ui, 1400);                                   // the first OK: the confirmation, the identity stays unarmed
    CHECK_EQ(g_stub.spoof_on, false);
    ui.tick(1500);
    check_review_spoof(label, kText);
    confirm_press(ui, 1600);                                 // the second OK arms the identity and the run starts
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_arms, 1);
}
// ONE armed marker, ONE list: an identity armed on Tools -> Spoof shows ARMED on the Spoof page and on the wizard's Cable
// step while it is the pick, with the same names and the same colours. Both lists are kit rows: the name at x28 (kCaution
// for the armed row), the rating in the second column, the pill at the tail. On the Spoof list a different pick splits
// the marks: the pick wears NEXT, the identity answering now wears CURR (the Spoof view keeps ARMED only).
static void test_armed_marker_is_shared_with_tools_spoof() {
    fixture(); Ui ui; open(ui);
    const std::string name = face_name(emrec::builtin_info(2).label);
    ui.push_menu(Menu::Spoof, 1300);
    ui.tick(1310); settle(ui, 1310);
    constexpr int kSpoofY = SpoofPage::kListY;
    check_row_text(0, "Off (real cable)", kText, kFocusFill, -1, kNoTailRoom, kSpoofY);   // the default selection, the cursor row
    press(ui, Button::Plus, 1320); press(ui, Button::Plus, 1330);               // the second built-in chip
    press(ui, Button::Ok, 1340);                                                // Spoof arms at once
    CHECK_EQ(g_stub.spoof_on, true);
    ui.tick(1350); settle(ui, 1350);
    check_row_text(2, name, kCaution, kFocusFill, -1, kit::kCol2X - kit::kTextX, kSpoofY);
    check_row_pill(2, "ARMED", kCaution, kCautionT, -1, kSpoofY);                // the Spoof view: ARMED only, never CURR/NEXT
    ui.on_button(Button::Back, ButtonEvent::Short, 1400);                       // back to the charger test
    ui.tick(1410); settle(ui, 1410);
    cable(ui, 1500); ui.tick(1510); settle(ui, 1510);                                             // the cursor starts on the identity in force
    check_row_text(kBuiltinRow + 1, name, kCaution, kFocusFill, kBuiltinRow + 1, kit::kCol2X - kit::kTextX);   // the same row, the same colour
    check_row_pill(kBuiltinRow + 1, "ARMED", kCaution, kCautionT, kBuiltinRow + 1);   // pick == armed: ARMED on the Spoof list too
    // Picking another identity on the wizard only selects: the armed row wears CURR, the pick NEXT.
    pick_row(ui, kBuiltinRow + 2, 1600);
    CHECK_EQ(ui.charger_test_stage(), 4);
    open_row(ui, kSpoofRow, 1650); ui.tick(1660); settle(ui, 1660);
    CHECK_EQ(ui.charger_test_stage(), 2); CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow + 2);
    CHECK_EQ(g_stub.spoof_arms, 1);
    check_row_text(kBuiltinRow + 1, name, kCaution, kBg, kBuiltinRow + 2, kit::kCol2X - kit::kTextX);
    check_row_pill(kBuiltinRow + 1, "CURR", kCaution, kDimT, kBuiltinRow + 2);
    check_row_text(kBuiltinRow + 2, face_name(emrec::builtin_info(4).label), kOk, kFocusFill, kBuiltinRow + 2, kit::kCol2X - kit::kTextX);
    check_row_pill(kBuiltinRow + 2, "NEXT", kOk, kOkT, kBuiltinRow + 2);
}
// The footer message line (what a refused START says) as the panel shows it.
static bool footer_says(std::string_view text, uint16_t color) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    // Option B: the message is the floating toast pill over the bottom of the content surface. Draw the same pill on a copy
    // of the panel and compare the whole panel: identical means the pill (frame, fill, words) is already there.
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    unsigned diff = 0;
    for (const bool top : {false, true}) {   // Review's pill floats at the top (over the table), the other stages' at the bottom
        draw_toast_at(kContent0, footer_tone_of(color), text, top);
        diff = 0;
        for (size_t i = 0; i < actual.size(); ++i) diff += actual[i] != g_panel[i];
        std::copy(actual.begin(), actual.end(), g_panel);   // look without touching
        if (diff == 0) return true;
    }
    return false;
}
static bool view_says(Ui& ui, std::string_view text) {
    const auto view = ui.charger_test_view();
    return std::string_view(view.message, view.message_len) == text;
}
// The toast a Steps row's OK raised (top-anchored, 30 cells at most); read it before it lapses.
static std::string_view toast_says(Ui& ui) {
    const auto& toast = ui.context().toast;
    return std::string_view(toast.text, toast.len);
}
// OK on the focused Steps row, one tick: the toast's words (a copy; the toast lapses after kToastDefaultMs).
static std::string ok_toast(Ui& ui, uint32_t& t) {
    press(ui, Button::Ok, t += 100);
    std::string said(toast_says(ui));
    ui.tick(t += 20);
    return said;
}
// A START refused for a busy tool says which one and what to do, never a bare "tool busy" (hardware 2026-11-07: the scripted
// START was refused that way and nothing on the screen said why). The refusal opens no confirmation and touches nothing.
static void test_busy_refusal_names_the_cause_and_the_way_out() {
    struct Cause { const char* text; void (*set)(); };
    static const Cause causes[] = {
        {"QC trigger on. Stop it", [] { g_stub.fc_state = static_cast<int>(fc::State::Active); }},
        {"QC trigger on. Stop it", [] { g_stub.fc_scanning = true; }},
        {"Holding PD. Release it", [] { g_stub.sink.held = true; }},
        {"EPR contract on. Exit it", [] { g_stub.sink.epr_mode = true; }},
        {"Identifying. Wait", [] { g_stub.ident.state = pd::IdState::Running; }},
        {"Requesting PD. Wait", [] { g_stub.sink.state = pd::SinkState::Aborting; }},
    };
    for (const auto& cause : causes) {
        fixture(); Ui ui; open(ui); review(ui);
        cause.set();
        start_press(ui, 1300);
        ui.tick(1400);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(footer_says(cause.text, kCaution), true);
        CHECK_STR(ui.busy_reason(), cause.text);   // packed: compare decoded
        nothing_armed_stub();
    }
}
// A spoof armed on Tools -> Spoof is the user's while the run presents it: however the run ends, the identity stays armed.
// A run that starts with "Off" disarms it at START (the pick takes over; Off arms nothing), however the run ends, and
// Review says plain "Off". A run's own identity is gone at its end, Review shows it as chosen but no longer armed.
static void arm_tools_spoof(Ui& ui) {
    ui.push_menu(Menu::Spoof, 1300); ui.tick(1310);
    press(ui, Button::Plus, 1320); press(ui, Button::Plus, 1330);
    press(ui, Button::Ok, 1340);                         // the second built-in chip, armed at once
    CHECK_EQ(g_stub.spoof_on, true);
    ui.on_button(Button::Back, ButtonEvent::Short, 1400); ui.tick(1410);
}
static void test_tools_spoof_survives_a_runs_end() {
    const std::string label(emrec::builtin_info(2).label);
    for (unsigned variant = 0; variant < 6; ++variant) {
        const unsigned how = variant % 3;          // done, BACK mid-run, the page left mid-run
        const bool presents = variant >= 3;        // the run presents the Tools identity itself / the choice is Off
        fixture(); Ui ui; open(ui);
        arm_tools_spoof(ui);                       // Tools -> Spoof arms AND selects the identity
        if (presents) { review(ui, 1500); ui.tick(1510); check_review_spoof(label, kText); }
        else {
            cable(ui, 1500); pick_row(ui, kOffRow, 1500);
            if (ui.charger_test_stage() != 4) { top(ui, 1500); press(ui, Button::Ok, 1500); }
            ui.tick(1510); check_review_spoof("Off", kText);
        }
        start_press(ui, 1600); confirm_press(ui, 1700);
        CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(g_stub.ra_on, presents);          // the Ra mode belongs to the run; Off never turns it on
        if (!presents) { CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_disarms, 1); }   // START with Off disarmed the Tools spoof
        uint32_t now = 1800;
        if (how == 1 || how == 2) { for (int i = 0; i < 20; ++i, now += 100) ui.tick(now); }
        if (how == 1) press(ui, Button::Back, now);
        if (how == 2) ui.goto_page(static_cast<uint8_t>(Page::Home), now);
        for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.spoof_on, presents); if (presents) CHECK_EQ(g_stub.spoof_disarms, 0); else CHECK_EQ(g_stub.spoof_disarms >= 1, true);   // presented: still answering / Off: disarmed at START
        CHECK_EQ(g_stub.ra_on, false);
        ui.goto_page(static_cast<uint8_t>(Page::Home), now + 100);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now + 200);
        review(ui, now + 300); ui.tick(now + 400);
        if (presents) check_review_spoof(label, kText);
        else check_review_spoof("Off", kText);
    }
    { // a suspended run abandoned on the Resume page leaves the presented spoof alone too
        fixture(); g_stub.self_powered = true;
        g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
        Ui ui; open(ui); arm_tools_spoof(ui);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui, 1500);
        start_press(ui, 1600); confirm_press(ui, 1700);
        CHECK_EQ(ui.charger_test_busy(), true);
        uint32_t now = 1800;
        const auto passes = [&] { unsigned n = 0; for (const auto& s : ui.charger_test_results().steps()) n += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail; return n; };
        for (; now <= 60000 && passes() < 1; now += 100) ui.tick(now);
        g_stub.pm.vbus_mv = 0;
        for (const uint32_t end = now + 1000; now < end; now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        press(ui, Button::Back, now);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_disarms, 0);
    }
}
// Results longer than the 8 visible lines: [+]/[-] move the selection one line at a time and the view scrolls only when
// the selection would leave it (the same rule as the other list pages), so the highlight is never stuck on the top line.
static void test_results_selection_moves_and_view_follows_it() {
    fixture();
    const unsigned fixed_mv[] = {5000, 9000, 12000, 15000, 20000};
    g_stub.caps.num_pdos = 6;
    for (unsigned i = 0; i < 5; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 300);
    g_stub.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 100);
    Ui ui; open(ui); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const int lines = ui.list_state().count;
    ui.tick(1000000); settle(ui, 1000000);
    CHECK_EQ(ui.charger_test_cursor(), 0); CHECK_EQ(ui.list_state().offset, 0);
    CHECK_EQ(lines > ui.list_state().visible, true);   // the case under test: more lines than the grid shows (it scrolls by pixel height)
    uint32_t t = 1000100;
    std::vector<int> stops{0};   // one press per row: a wrapped row's later lines are no stop of their own
    for (int n = 1; n < lines; ++n) {
        const int was = ui.list_state().offset, shown = ui.list_state().visible;
        press(ui, Button::Plus); ui.tick(t += 100); settle(ui, t);
        const int i = ui.charger_test_cursor();
        if (i == stops.back()) break;   // the last row
        CHECK_EQ(i > stops.back() && i <= stops.back() + 2, true);
        stops.push_back(i);
        const auto s = ui.list_state();
        CHECK_EQ(i >= s.offset && i < s.offset + s.visible, true);                   // the selected line is always on screen
        if (i < was + shown) CHECK_EQ(s.offset, was);                                // scrolls only when it would leave the view
        CHECK_EQ(s.offset >= was, true);
    }
    CHECK_EQ(stops.back() >= lines - 2, true);
    for (int n = int(stops.size()) - 2; n >= 0; --n) {
        const int was = ui.list_state().offset, i = stops[size_t(n)];
        press(ui, Button::Minus); ui.tick(t += 100); settle(ui, t);
        CHECK_EQ(ui.charger_test_cursor(), i);
        const auto s = ui.list_state();
        CHECK_EQ(i >= s.offset && i < s.offset + s.visible, true);
        CHECK_EQ(s.offset <= was, true);                                             // and never scrolls down going up
    }
    CHECK_EQ(ui.list_state().offset, 0);
}
// The Results list repaints incrementally (one slot per changed line). After every scroll the panel must equal a forced
// full repaint of the same state, so no chip fragment of an earlier line may survive at its slot.
static void settle_ms(Ui& ui, uint32_t& t) { for (int i = 0; i < 4; ++i) { t += 100; ui.tick(t); } settle(ui, t); }   // the scrollbar thumb glides 160 ms
static unsigned panel_diff_vs_forced_repaint(Ui& ui, uint32_t now) {
    std::vector<uint16_t> incremental(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
    ui.render_for_capture(now);
    unsigned diff = 0;
    int first = -1;
    for (unsigned i = 0; i < incremental.size(); ++i)
        if (incremental[i] != g_panel[i]) {
            if (first < 0) first = static_cast<int>(i);
            ++diff;
        }
    if (diff) std::fprintf(stderr, "  forced repaint first x=%d y=%d incremental=%04x forced=%04x\n",
                           first % LCD_WIDTH, first / LCD_WIDTH, incremental[first], g_panel[first]);
    return diff;
}
static void results_incremental_repaint_matches_forced(uint8_t rot) {
    fixture();
    const unsigned fixed_mv[] = {5000, 9000, 12000, 15000, 20000};
    g_stub.caps.num_pdos = 6;
    for (unsigned i = 0; i < 5; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 300);
    g_stub.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 100);
    Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
    const int lines = ui.list_state().count;
    CHECK_EQ(lines > 8, true);
    CHECK_EQ(panel_diff_vs_forced_repaint(ui, t), 0u);
    for (int i = 1; i < lines; ++i) {
        press(ui, Button::Plus, t); settle_ms(ui, t);
        const unsigned diff = panel_diff_vs_forced_repaint(ui, t);
        if (diff) printf("  results scroll down line %d: %u pixels differ\n", i, diff);
        CHECK_EQ(diff, 0u);
    }
    for (int i = lines - 2; i >= 0; --i) {
        press(ui, Button::Minus, t); settle_ms(ui, t);
        const unsigned diff = panel_diff_vs_forced_repaint(ui, t);
        if (diff) printf("  results scroll up line %d: %u pixels differ\n", i, diff);
        CHECK_EQ(diff, 0u);
    }
}
static void test_results_incremental_repaint_matches_forced() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) results_incremental_repaint_matches_forced(rot);
}
// Abort a run with BACK at several points and watch the Results page while the runner winds down: every tick that
// changes a result line must leave the panel equal to a forced repaint.
static void test_results_update_matches_forced() {
    for (uint32_t abort_at = 1500; abort_at <= 60000; abort_at += 7300) {
        fixture();
        const unsigned fixed_mv[] = {5000, 9000, 12000, 15000, 20000};
        g_stub.caps.num_pdos = 6;
        for (unsigned i = 0; i < 5; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 300);
        g_stub.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 100);
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t < abort_at && ui.charger_test_busy(); t += 100) ui.tick(t);
        press(ui, Button::Back, t);
        for (int i = 0; i < 400 && ui.charger_test_stage() == 6; ++i) {
            t += 50; ui.tick(t);
            if (ui.charger_test_stage() != 6) break;
            const unsigned diff = panel_diff_vs_forced_repaint(ui, t);
            if (diff) printf("  abort_at %u tick %d: %u pixels differ\n", abort_at, i, diff);
            CHECK_EQ(diff, 0u);
            if (i % 9 == 0) { press(ui, Button::Plus, t); }
        }
    }
}
static void test_pps_wire_headroom_note() {
    fixture();
    g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[1] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 60);
    Ui ui; open(ui); review(ui);
    CHECK_EQ(footer_says("PPS 21V on a 20V cable", kText), true);   // the Review footer (Info tone)
    no_operations();
}
// The rows of text a pill lies on: first and last panel row of every run of inked rows it touches, from the page without it.
struct Under { int pill0 = -1, pill1 = -1, ink0 = -1, ink1 = -1; };
static Under under_pill(const std::vector<uint16_t>& with, const std::vector<uint16_t>& page) {
    Under u;
    const auto at = [](const std::vector<uint16_t>& f, int x, int y) { return f[static_cast<size_t>(y) * LCD_WIDTH + static_cast<size_t>(x)]; };
    int x0 = LCD_WIDTH, x1 = -1;
    for (int y = 0; y < LCD_HEIGHT; ++y)
        for (int x = 0; x < LCD_WIDTH; ++x)
            if (at(with, x, y) != at(page, x, y)) {
                if (u.pill0 < 0) u.pill0 = y;
                u.pill1 = y;
                x0 = std::min(x0, x); x1 = std::max(x1, x);
            }
    if (u.pill0 < 0) return u;
    const auto inked = [&](int y) {
        if (y < 0 || y >= LCD_HEIGHT) return false;
        int lo = LCD_WIDTH, hi = -1;
        for (int x = x0 + 2; x <= x1 - 2; ++x) if (at(page, x, y) != kBg) { lo = std::min(lo, x); hi = x; }
        if (hi < 0) return false;
        for (int x = lo; x <= hi; ++x) if (at(page, x, y) != at(page, lo, y)) return true;   // one colour across: a rule or a fill, no text
        return hi - lo < 100;
    };
    int a = u.pill0, b = u.pill1;
    while (a <= b && !inked(a)) ++a;
    while (b >= a && !inked(b)) --b;
    while (inked(a - 1)) --a;
    while (inked(b + 1)) ++b;
    u.ink0 = a; u.ink1 = b;
    return u;
}
static std::vector<uint16_t> panel_copy() { return {g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT}; }
// Review's note lies over the Tests row (hardware 2026-12-24: the row's lowest pixels showed under it): it covers the row's words
// whole, and what goes on the wire when it lapses is its own band.
static void test_review_pill_covers_its_row() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture();
        g_stub.caps.num_pdos = 2;
        g_stub.caps.pdos[1] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 60);
        Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050); review(ui);
        uint32_t t = 2000;
        CHECK_EQ(ui.context().toast.drawn, true);
        const auto with = panel_copy();
        for (int i = 0; i < 40; ++i) ui.tick(t += 100);
        CHECK_EQ(ui.context().toast.active(t), false);
        const Under u = under_pill(with, panel_copy());
        std::printf("  review rot %u: pill %d..%d over text %d..%d\n", rot, u.pill0, u.pill1, u.ink0, u.ink1);
        CHECK_EQ(u.pill0 >= 0 && u.ink0 >= u.pill0 && u.ink1 <= u.pill1, true);
    }
}
// The pass that takes a Review pill off renders the pill's rows, not the page (hardware 2026-12-24: 36,990 px, 2.5 s after START armed).
static void test_review_pill_close_renders_its_rows() {
    for (uint8_t rot = 0; rot < rotations(); ++rot)
        for (const bool armed : {true, false}) {
            fixture();
            g_stub.caps.num_pdos = 2;
            g_stub.caps.pdos[1] = pd::decode_pdo(0xc0000000 | (210u << 17) | (50u << 8) | 60);
            Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050); review(ui);
            uint32_t t = 2000;
            if (armed) {
                for (int i = 0; i < 40; ++i) ui.tick(t += 100);
                press(ui, Button::Ok, t += 100);
            }
            ui.tick(t += 20); settle(ui, t);
            CHECK_EQ(ui.context().toast.drawn, true);
            unsigned long worst = 0, wire = 0;
            for (int i = 0; i < 80 && ui.context().toast.until_ms != 0; ++i) {
                const unsigned long px0 = g_lcd_render_px, w0 = g_lcd_wire_px;
                ui.tick(t += 50);
                if (g_lcd_render_px - px0 > worst) { worst = g_lcd_render_px - px0; wire = g_lcd_wire_px - w0; }
            }
            std::printf("  review rot %u %s: the close renders %lu px, %lu on the wire\n", rot, armed ? "armed" : "note", worst, wire);
            CHECK_EQ(worst <= 2 * LCD_WIDTH * 26, true);
        }
}
// A self-powered K2 says on Review, in one line, that the run keeps VBUS up; a HID-powered one keeps its old note.
static void test_self_powered_review_note() {
    for (unsigned self = 0; self < 2; ++self) {
        fixture(); g_stub.self_powered = self != 0;
        Ui ui; open(ui); review(ui);
        if (self) CHECK_EQ(footer_says("Self-powered. VBUS stays up", kText), true);
        else CHECK_EQ(ui.charger_test_view().message_len, 0);   // the default Review footer is empty: no fixed warning toast
    }
}
constexpr int kReviewRuleY = kit::kBodyY + 5 * kit::kRowH, kReviewCellY = kReviewRuleY + 2, kReviewCellH = 48;   // the smaller START (2026-12-15)
// The START ticket as the kit draws it with the hint under it: compared over the cell's rows on a copy of the panel.
static bool start_cell_says(std::string_view hint) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> keep;
    std::copy_n(g_panel, keep.size(), keep.begin());
    kit::ActionCell ref;
    ref.init(kContent0, kReviewCellY, kReviewCellH);
    ref.draw_idle("START", hint, nullptr, true);
    unsigned diff = 0;
    for (int y = kReviewCellY; y < kReviewCellY + kReviewCellH; ++y)
        for (int x = 0; x < LCD_WIDTH; ++x) diff += keep[y * LCD_WIDTH + x] != g_panel[y * LCD_WIDTH + x];
    std::copy(keep.begin(), keep.end(), g_panel);
    return diff == 0;
}
// Review carries no alert band and no warning lines (user decision 2026-11-21): the other port is START's hint only. The table
// starts at the body top, the rule and the 64 px ticket follow, and no amber is painted above the ticket (the Tests row is text).
// The idle footer is empty: "Check the other port" only repeated the fixed warning, so no toast rides on a bare Review.
// A fresh draft sweeps every 100 mV; Review names the step beside the level at Deep (the QC3, UFCS and SCP sweeps), and says nothing
// of it below Deep (no sweep runs there; the PPS / AVS sweeps are PD Spec's since 2026-12-19).
static void dump_screen(const char* name);
static void test_review_names_the_sweep_step() {
    fixture();
    {
        Ui ui; open(ui);
        CHECK_EQ(unsigned(ui.charger_test_sweep_depth()), unsigned(ctsweep::Depth::Step100));
        CHECK_EQ(ui.charger_test_set_sweep_depth(ctsweep::kDepthCount), false);
        CHECK_EQ(ui.charger_test_set_sweep_depth(uint8_t(ctsweep::Depth::Phone)), false);   // retired 2026-12-19
        CHECK_EQ(unsigned(ui.charger_test_sweep_depth()), unsigned(ctsweep::Depth::Step100));
    }
    struct Case { ct::Level level; ctsweep::Depth depth; const char* text; const char* step; };
    static const Case cases[] = {
        {ct::Level::Deep, ctsweep::Depth::Step200, "Deep", "200mV"},
        {ct::Level::Deep, ctsweep::Depth::Step20, "Deep", "20mV"},
        {ct::Level::Deep, ctsweep::Depth::Step100, "Deep", "100mV"},
        {ct::Level::Medium, ctsweep::Depth::Step20, "Medium", ""},   // no sweep below Deep: no step
    };
    for (const auto& c : cases) {
        Ui ui; open(ui);
        ui.charger_test_set_level(uint8_t(c.level));
        ui.charger_test_set_sweep_depth(uint8_t(c.depth));
        review(ui);
        check_review_open_row(kDepthRow, "Depth", c.text, c.step);
        char name[40]; std::snprintf(name, sizeof name, "sweep_review_%s_rot0", *c.step ? c.step : "none");
        for (char* p = name; *p; ++p) if (*p == ' ') *p = '_';
        dump_screen(name);   // K2_DUMP: the Depth value, the walk of the other three rotations below
        for (uint8_t rot = 1; rot < rotations(); ++rot) {
            ui.set_rotation(rot, 1300); settle(ui, 1300);
            name[std::strlen(name) - 1] = char('0' + rot);
            dump_screen(name);
        }
    }
}
static void test_review_carries_the_other_port_warning() {
    static_assert(kit::kBodyY + 5 * kit::kRowH <= kReviewRuleY && kReviewCellY + kReviewCellH <= kFooterY, "five rows, rule, ticket");
    for (unsigned mode = 0; mode < 2; ++mode) {
        fixture(); g_stub.self_powered = mode == 1;
        Ui ui; open(ui); review(ui);
        for (int y = kit::kBodyY; y < kReviewRuleY; ++y)
            for (int x = 0; x < 208; ++x) CHECK_EQ(PANEL[y * LCD_WIDTH + x] != kCaution, true);   // no band, no amber text
        check_text_at(kSmall, review_row_y(0), "Tests", kDim, kBg, 6);
        check_text_at(kSmall, review_row_y(1), "Depth", kDim, kBg, 6);
        check_text_at(kSmall, review_row_y(2), "Spoof", kDim, kBg, 6);
        check_text_at(kSmall, review_row_y(3), "Peak", kDim, kBg, 6);
        check_text_at(kSmall, review_row_y(4), "Power", kDim, kBg, 6);
        check_text_at(kSmall, review_row_y(4), mode ? "From the charger" : "K2 on USB", kText, kBg, 54);
        CHECK_EQ(start_cell_says("Other port must be empty"), true);   // START's hint is the one reminder
        CHECK_EQ(start_cell_says("something else"), false);
        CHECK_EQ(ui.charger_test_view().message_len == (mode ? 27 : 0), true);   // empty, or the self-powered note
        if (mode == 1) CHECK_EQ(footer_says("Self-powered. VBUS stays up", kText), true);
        no_operations();
    }
    // One confirm per run: START arms (CONFIRM), the second OK starts; the warning asks for nothing more.
    fixture(); Ui ui; open(ui); review(ui);
    start_press(ui, 1300);
    CHECK_EQ(ui.charger_test_stage(), 4);      // armed, still on Review: nothing started
    CHECK_EQ(ui.charger_test_busy(), false);
    confirm_press(ui, 1400);
    CHECK_EQ(ui.charger_test_busy(), true);    // the single confirm starts it
}
// The latch policy (user decision 2026-11-15): a CC level, a foreign VBUS level or a rise nothing caused is no evidence of a device
// on the other port, so none of them refuses a run (hardware: a USB-A charger with nothing plugged in reads ~1.75 V on CC2); a load
// beyond the K2's own supply or a Request the K2 did not send is, and still does. The real pd::Link runs inside the Ui here.
static void set_lines(int cc1, int cc2);
static void ticks_for(Ui& ui, uint32_t& t, uint32_t ms) { for (uint32_t end = t + ms; t < end; t += 100) { fusb302::service(); ui.tick(t); } }
static void test_phantom_evidence_does_not_refuse_a_run_but_a_load_does() {
    for (unsigned mode = 0; mode < 4; ++mode) {
        fixture();
        if (mode == 0) set_lines(3300, 1750);                       // a floating CC2 on a bare USB-A charger
        if (mode == 1) { set_lines(3300, 3300); g_stub.pm.vbus_mv = 5100; }   // a foreign VBUS level, no current
        if (mode == 2) { set_lines(1600, 1600); }   // both lines pulled to a sink-like level, nothing flowing
        if (mode == 3) g_stub.pm.current_ma = 1500;                 // a real load beyond the K2's own supply
        Ui ui; open(ui);
        uint32_t t = 1200;
        ticks_for(ui, t, k2::pd::kInlineQuietMs + 3000);
        review(ui, t); start_run(ui, t + 100);
        if (mode == 3) CHECK_EQ(ui.charger_test_busy(), false);
        else CHECK_EQ(ui.charger_test_busy(), true);
    }
}
// The card of a self-powered run records it (cable flags bit 2), a HID-powered one does not.
static void test_self_powered_run_is_on_the_card() {
    for (unsigned self = 0; self < 2; ++self) {
        fixture(); stub_cards_reset(); g_stub.self_powered = self != 0;
        Ui ui; open(ui); only_vivo_review(ui);   // only VIVO: a short legacy run
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        std::array<uint16_t, 8> nums{};
        const size_t n = report_card::hw::numbers(nums);
        CHECK_EQ(n, 1);
        report_card::Card c;
        CHECK_EQ(n && report_card::hw::get(nums[0], c), true);
        CHECK_EQ((c.cable.flags & report_card::kCableSelfPowered) != 0, self != 0);
    }
}
// A card save that finds the scratch arena held (a stream between two loop passes) is retried on the next tick, not lost.
namespace k2::report_card::hw { extern int k2_stub_card_busy; }
static void test_card_save_retried_when_scratch_held() {
    fixture(); stub_cards_reset();
    report_card::hw::k2_stub_card_busy = 2;
    Ui ui; open(ui); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    for (int i = 0; i < 5; ++i) ui.tick(t += 100);
    CHECK_EQ(report_card::hw::k2_stub_card_busy, 0);
    std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
}
// The driver's cable reading is per session (every unit attach and source Hard Reset drops it); the run keeps what it read, so the
// card names the cable the charger's own SOP' query was answered by even when the run ends in a session that never read one.
static void test_a_cable_read_once_stays_with_the_run() {
    fixture(); stub_cards_reset();
    g_stub.cable_limits.max_mv = 50000; g_stub.cable_limits.max_ma = 5000; g_stub.cable_limits.observed = true;
    Ui ui; open(ui); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.cable_limits = {};   // the next session read nothing
    for (uint32_t t = 1500; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    std::array<uint16_t, 8> nums{};
    const size_t n = report_card::hw::numbers(nums);
    report_card::Card c;
    CHECK_EQ(n &&  report_card::hw::get(nums[0], c), true);
    CHECK_EQ((c.cable.flags & report_card::kCableObserved) != 0, true);
    CHECK_EQ(c.cable.max_mv, 50000);
    CHECK_EQ(c.cable.max_ma, 5000);
    // the provenance record says the same: an e-marker the charger saw, and this build
    std::array<uint8_t, k2::provenance::kBytes> rec{};
    k2::provenance::Prov p;
    CHECK_EQ(n && report_card::hw::prov_of(nums[0], rec) && k2::provenance::decode(rec, p), true);
    CHECK_EQ(int(p.seen), int(k2::provenance::Seen::Emarker));
    CHECK_EQ(p.max_a, 5); CHECK_EQ(p.max_v, 50);
    CHECK_EQ(p.fw.iter, 3u);
}
// Review's "Last result": no row before any run or card. After a run it is that run, still in RAM ("In memory"): OK opens its Results and
// BACK comes back. After a reboot it is the charger's saved card ("Saved"): OK opens that card's results over Review.
static void check_last_row(std::string_view tail, std::string_view note, bool lit);
static void test_review_last_result_names_its_source() {
    fixture();
    Ui ui; open(ui); only_vivo_review(ui); ui.tick(1300);
    CHECK_EQ(ui.charger_test_view().rows, 4);   // START is the last row
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    for (int i = 0; i < 5; ++i) ui.tick(t += 100);
    CHECK_EQ(ui.charger_test_stage(), 6);
    press(ui, Button::Back, t += 100); ui.tick(t += 100);
    custom(ui, t += 100); CHECK_EQ(algos(ui), ct::bit(A::Vivo));   // the pick is kept
    custom_done_review(ui, t);
    for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_view().rows, 5);   // Last result below START
    dump_screen("review_last_start");
    press(ui, Button::Plus, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_cursor(), kLastRow);
    CHECK_EQ(ui.charger_test_view().confirming, false);
    dump_screen("review_last_focused");
    press(ui, Button::Ok, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    CHECK_EQ(ui.menu() == Menu::Count, true); CHECK_EQ(ui.charger_test_stage(), 6);   // the run in RAM: its Results
    CHECK_EQ(ui.charger_test_busy(), false);
    press(ui, Button::Back, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
    press(ui, Button::Plus, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
    CHECK_EQ(int(report_card::hw::rename(nums[0], "BENCH BRICK")), int(report_card::Err::Ok));
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    check_last_row("In memory", "BENCH BRICK", true);
    // Another charger: the run in RAM is not its own. No card of it either, so the row names the last card kept.
    const auto same = g_stub.caps;
    g_stub.caps.num_pdos = 2; g_stub.caps.pdos[1] = pd::decode_pdo(0x0002D12C); ++g_stub.session;
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    check_last_row("Saved", "BENCH BRICK", true);
    g_stub.caps = same; ++g_stub.session;
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    check_last_row("In memory", "BENCH BRICK", true);
    {   // after a reboot the RAM run is gone: the saved card
        Ui boot; open(boot);
        CHECK_EQ(boot.charger_test_view().rows, 5); CHECK_EQ(boot.charger_test_cursor(), kStartRow);
        press(boot, Button::Plus); for (int i = 0; i < 60; ++i) boot.tick(t += 20);
        check_last_row("Saved", "BENCH BRICK", true);
        press(boot, Button::Ok, t += 100); for (int i = 0; i < 60 && boot.painting(); ++i) boot.tick(t += 20);
        CHECK_EQ(boot.menu() == Menu::Cards, true); CHECK_EQ(boot.charger_test_busy(), false);
        dump_screen("review_last_opened");
        press(boot, Button::Back, t += 100); for (int i = 0; i < 60 && boot.painting(); ++i) boot.tick(t += 20);
        CHECK_EQ(boot.menu() == Menu::Count, true);
        CHECK_EQ(boot.charger_test_stage(), kReviewStage); CHECK_EQ(boot.charger_test_cursor(), kLastRow);
        press(boot, Button::Minus, t += 100); CHECK_EQ(boot.charger_test_cursor(), kStartRow);
    }
    stub_cards_reset();   // the card deleted, the run still in RAM: it opens, and the row says it is not saved
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_view().rows, 5);
    check_last_row("In memory", "Not saved to a card", true);
}
// The same with the card deleted before Review ever showed the row: the run in RAM still opens from there.
static void test_review_last_result_without_its_card() {
    fixture();
    Ui ui; open(ui); only_vivo_review(ui); ui.tick(1300);
    CHECK_EQ(ui.charger_test_view().rows, 4);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    for (int i = 0; i < 5; ++i) ui.tick(t += 100);
    CHECK_EQ(ui.charger_test_stage(), 6);
    stub_cards_reset();
    press(ui, Button::Back, t += 100);
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage);
    CHECK_EQ(ui.charger_test_view().rows, 5);
    press(ui, Button::Plus, t += 100);
    for (int i = 0; i < 60; ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_cursor(), kLastRow);
    check_last_row("In memory", "Not saved to a card", true);
    press(ui, Button::Ok, t += 100);
    for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    CHECK_EQ(ui.charger_test_stage(), 6);
}
// The row under START: "Last result", which one it opens as the dim tail, whose it is as the note while it has the focus.
static void check_last_row(std::string_view tail, std::string_view note, bool lit) {
    constexpr int y0 = kReviewCellY + kReviewCellH + 4;
    const uint16_t bg = lit ? kFocusFill : kBg;
    check_row_text(0, "Last result", kText, bg, lit ? 0 : -1, 110, y0);
    check_text_at(kSmall, wizard_text_y(0, lit ? 0 : -1, y0), tail, lit ? kOnFocusDim : kDim, bg, kit::kTailX - text_width(kSmall, tail));
    if (lit) check_row_note(0, note, y0);
}
// Review's status pill (a refusal or a hint: "No VBUS. START wakes it") floats over the table at the top, never over the focused row: with
// Last result focused its note (the card's name) stayed under a bottom pill for as long as the status lasted (hardware 2026-12-20: OnePlus
// 68W released after idle, an amber "no source" band over "OPPO 68W N2"). Four rotations; the focused row is found by its fill, and what the
// pill changed on the panel (the same screen after it lapsed) must lie outside it.
static void test_review_status_never_covers_the_focused_row() {
    struct Case { const char* words; int32_t vbus_mv; bool pdo1_contract; FooterTone tone; };
    const Case cases[] = {
        {"No VBUS. START wakes it", 0, false, FooterTone::Info},          // no source: START wakes it, no blocker
        {"VBUS 8.5 V on a 5V contract", 8470, true, FooterTone::Caution},   // a blocker
    };
    for (const Case& cs : cases) {
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            fixture();
            Ui ui; open(ui); only_vivo_review(ui); ui.tick(1300);
            start_press(ui, 1300); press(ui, Button::Ok, 1400);
            uint32_t t = 1500;
            for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
            for (int i = 0; i < 5; ++i) ui.tick(t += 100);
            {   // a long name: Last result carries it as the note under the focused row (hardware: "OPPO 68W N2")
                std::array<uint16_t, 8> nums{};
                CHECK_EQ(report_card::hw::numbers(nums) >= 1u, true);
                CHECK_EQ(int(report_card::hw::rename(nums[0], "OPPO SuperVOOC 120W")), int(report_card::Err::Ok));
            }
            press(ui, Button::Back, t += 100); ui.tick(t += 100);
            custom(ui, t += 100); custom_done_review(ui, t);
            ui.set_rotation(rot, t += 50);
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            press(ui, Button::Plus, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            CHECK_EQ(ui.charger_test_cursor(), kLastRow);   // Last result focused
            // the finished run left the source dark (no Rd at its end): bring VBUS up first, so the status below is a change the band reports
            g_stub.pm.vbus_mv = g_stub.pm_fast_mv = 5000; g_stub.pm_fast_set = true;
            for (int i = 0; i < 40; ++i) ui.tick(t += 20);
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> ref;   // the row before any status: its whole fill, note included
            std::copy_n(g_panel, ref.size(), ref.begin());
            if (cs.pdo1_contract) { g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = 1; g_stub.sink.mv = 5000; }
            g_stub.pm.vbus_mv = g_stub.pm_fast_mv = cs.vbus_mv; g_stub.pm_fast_set = true;
            for (int i = 0; i < 40; ++i) ui.tick(t += 20);
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            const auto& toast = ui.context().toast;
            CHECK_EQ(toast.active(t), true);
            CHECK_STR(std::string(toast.view()).c_str(), cs.words);
            CHECK_EQ(int(toast.tone), int(cs.tone));
            CHECK_EQ(toast.top, true);
            std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> with, without;
            std::copy_n(g_panel, with.size(), with.begin());
            { char nm[48]; std::snprintf(nm, sizeof nm, "review_band_%d_r%u", int(&cs - cases), unsigned(rot)); dump_screen(nm); }
            for (int i = 0; i < 400 && toast.active(t); ++i) ui.tick(t += 20);   // the pill lapses (the status stays: its signature holds)
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            std::copy_n(g_panel, without.size(), without.begin());
            // the focused row: the bounding box of its fill, from the screen before the status
            int x0 = LCD_WIDTH, y0 = LCD_HEIGHT, x1 = -1, y1 = -1;
            const Surface scr = ui.context().screen;   // the content area in panel pixels: the rails keep their own fills
            for (int y = scr.y; y < scr.y + scr.h; ++y)
                for (int x = scr.x; x < scr.x + scr.w; ++x)
                    if (ref[size_t(y) * LCD_WIDTH + size_t(x)] == kFocusT) { x0 = std::min(x0, x); x1 = std::max(x1, x); y0 = std::min(y0, y); y1 = std::max(y1, y); }
            CHECK_EQ(x1 > x0 && y1 > y0, true);
            unsigned changed = 0, in_row = 0, wiped = 0;
            for (int y = y0; y <= y1; ++y)
                for (int x = x0; x <= x1; ++x) wiped += without[size_t(y) * LCD_WIDTH + size_t(x)] != ref[size_t(y) * LCD_WIDTH + size_t(x)];
            CHECK_EQ(wiped, 0u);           // and the row is whole again once the pill lapsed
            for (int y = 0; y < LCD_HEIGHT; ++y)
                for (int x = 0; x < LCD_WIDTH; ++x)
                    if (with[size_t(y) * LCD_WIDTH + size_t(x)] != without[size_t(y) * LCD_WIDTH + size_t(x)]) {
                        ++changed;
                        in_row += x >= x0 && x <= x1 && y >= y0 && y <= y1;
                    }
            CHECK_EQ(changed > 0, true);   // the pill is on the panel
            CHECK_EQ(in_row, 0u);          // and not over the focused row
            if (cs.vbus_mv == 0 && rot < 2) {   // leaving Review with the pill up: the next stage's wipe takes it (renders for the review)
                ui.tick(t += 20);
                g_stub.pm.vbus_mv = g_stub.pm_fast_mv = 5000;   // a fresh status: raised again
                for (int i = 0; i < 20; ++i) ui.tick(t += 20);
                open_row(ui, kSpoofRow, t += 100); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
                char nm[48]; std::snprintf(nm, sizeof nm, "review_band_left_r%u", unsigned(rot)); dump_screen(nm);
            }
        }
    }
}
// The status pill is at the foot, where it covers nothing; it moves to the top as the cursor reaches Last result (that row opens into the
// foot) and back when it leaves. At every row the focused row stays free, and what the pill covered comes back whole.
static void test_review_status_moves_off_the_focused_row() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture(); stub_cards_reset();
        Ui ui; open(ui); only_vivo_review(ui); ui.tick(1300);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        for (int i = 0; i < 5; ++i) ui.tick(t += 100);
        press(ui, Button::Back, t += 100);
        g_stub.pm.vbus_mv = g_stub.pm_fast_mv = 5000; g_stub.pm_fast_set = true;   // the run left the source dark: no status of the page's own
        ui.set_rotation(rot, t += 50);
        for (int i = 0; i < 100; ++i) ui.tick(t += 100);
        CHECK_EQ(ui.charger_test_view().rows, 5); CHECK_EQ(ui.context().toast.active(t), false);
        top(ui, t); for (int i = 0; i < 60; ++i) ui.tick(t += 2);
        for (const int step : {0, 1, 1, 1, 1, -1, -1}) {
            ui.context().toast.show(FooterTone::Info, "No VBUS. START wakes it", t, 5000, ui.charger_test_cursor() == kLastRow);
            for (int i = 0; i < 60; ++i) ui.tick(t += 2);
            if (step) press(ui, step > 0 ? Button::Plus : Button::Minus, t += 20);
            for (int i = 0; i < 60; ++i) ui.tick(t += 2);
            const int row = ui.charger_test_cursor();
            CHECK_EQ(ui.context().toast.active(t), true);
            unsigned fill = 0, whole = 0;   // the focused row's own ground, with the pill and without
            for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) fill += g_panel[i] == kFocusT;
            if (row == kLastRow || row == kSpoofRow) { char nm[48]; std::snprintf(nm, sizeof nm, "review_pill_row%d_r%u", row, unsigned(rot)); dump_screen(nm); }
            const bool at_top = ui.context().toast.top;
            CHECK_EQ(at_top, row == kLastRow);
            for (int i = 0; i < 60; ++i) ui.tick(t += 100);   // lapsed
            CHECK_EQ(ui.context().toast.active(t), false);
            for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) whole += g_panel[i] == kFocusT;
            CHECK_EQ(fill, whole);
            const std::vector<uint16_t> inc(g_panel, g_panel + LCD_WIDTH * LCD_HEIGHT);
            ui.repaint(t); for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 2);
            unsigned diff = 0;
            for (size_t i = 0; i < inc.size(); ++i) diff += inc[i] != g_panel[i];
            CHECK_EQ(diff, 0u);
        }
    }
    stub_cards_reset();
}
// Q5 (user 2026-12-15): Review never names the rows a full plan drops; Tests counts only the rows that run. The worst all-units
// Deep list (test_worst_deep_plan_drops_on_purpose's) keeps kMaxSteps rows and drops the rest; the count stays in the preview.
static void test_review_counts_only_rows_that_run() {
    fixture();
    g_stub.caps.num_pdos = 11; g_stub.caps.epr = true;
    for (unsigned i = 1; i < 7; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(0xc0000000 | ((3000u + 3000u * i) / 100 << 17) | (50u << 8) | 100);
    for (unsigned i = 7; i < 11; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(0xD0000000 | (480u << 17) | (150u << 8) | 140);
    g_stub.cable_limits.max_mv = 50000; g_stub.cable_limits.max_ma = 5000; g_stub.cable_limits.observed = true;
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui);
    uint32_t t = 1300;
    for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
    const auto p = ui.charger_test_view().preview;
    CHECK_EQ(unsigned(p.dropped), 0u);   // the worst Deep list fits the table since the PD sweeps left (2026-12-19)
    CHECK_EQ(unsigned(p.total) <= unsigned(ct::kMaxSteps), true);
    char want[8]; std::snprintf(want, sizeof want, "%u", unsigned(p.runnable));
    CHECK_EQ(unsigned(p.runnable) + p.skipped <= unsigned(p.total), true);   // the rest: the kinds never offered
    check_review_open_row(kTestsRow, "Tests", "All tests", want);
}
static void test_vsafe5_review() {
    {
        fixture(); g_stub.pm.vbus_mv = 5269;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); CHECK_EQ(ui.charger_test_busy(), false);
        press(ui, Button::Ok, 1400); CHECK_EQ(ui.charger_test_busy(), true);
        no_operations();
    }
    {
        fixture(); g_stub.pm.vbus_mv = 4600;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(footer_says("VBUS not safe 5V", kCaution), true);
        no_operations();
    }
}
// The START preflight's refusal is a footer message on screen only; the log must carry it too (one [TEST] line with the
// reason in the on-screen words and the VBUS reading), so a remote START (tools/ct_start.py) can print why the run id
// stayed 0 - a source already elevated under the PDO 1 contract (7.7 V on the splitter's other port) refuses the START.
static void test_preflight_refusal_is_logged() {
    {
        fixture(); g_stub.pm.vbus_mv = 7700;   // above vSafe5V, and up (>= kStartVbusMv): no Rd wait, refused on the first OK
        Ui ui; open(ui); review(ui);
        g_stub.log_text.clear();
        start_press(ui, 1300);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(footer_says("VBUS not safe 5V", kCaution), true);
        CHECK_EQ(g_stub.log_text.find("[TEST] preflight refused: VBUS not safe 5V (7700 mV)") != std::string::npos, true);
        no_operations();
    }
    {
        fixture(); g_stub.pm.vbus_mv = 5000;   // a safe 5 V source: the START goes on, no refusal is logged
        Ui ui; open(ui); review(ui);
        g_stub.log_text.clear();
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(g_stub.log_text.find("preflight refused") == std::string::npos, true);
    }
}
// (B5, pattern shared-bus-split; the B5 run of 2026-11-10 read VBUS 8.47 V under a PDO 1 contract):
// with the sink holding a contract at PDO 1 and VBUS outside vSafe5V, the START's preflight refuses WrongVoltage -
// the footer names the measured level and the log line says "VBUS 8.5 V on a 5 V contract (shared bus)", which
// ct_start.py prints when the run id stays 0.
static void test_preflight_wrong_voltage_under_pdo1_contract_is_logged() {
    fixture(); g_stub.pm.vbus_mv = 8470;
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;   // PS_RDY at PDO 1
    Ui ui; open(ui); review(ui);
    g_stub.log_text.clear();
    start_press(ui, 1300);   // VBUS is up (>= kStartVbusMv): no Rd wait, refused on the first OK
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(view_says(ui, "VBUS 8.5 V on a 5V contract"), true);
    CHECK_EQ(ui.context().toast.view() == "VBUS 8.5 V on a 5V contract", true);
    CHECK_EQ(g_stub.log_text.find("[TEST] preflight refused: VBUS 8.5 V on a 5 V contract (shared bus)") != std::string::npos, true);   // red today
    no_operations();
}
// Row B item 6 (red): the [TEST] state-change line keeps the state's full name in the format string - today the
// state rides a %s, which the device binlog cuts at 12 bytes ("[TEST] Detach charg", "[TEST] Initializin").
static void test_state_change_log_keeps_the_full_state_name_in_the_format() {
    fixture(); Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    g_stub.log_fmts.clear();
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(g_stub.log_fmts.find("[TEST] %s %s\n") == std::string::npos, true);        // red today
    CHECK_EQ(g_stub.log_fmts.find("[TEST] Detach charger %s\n") != std::string::npos, true);   // red today
    CHECK_EQ(g_stub.log_fmts.find("[TEST] Complete %s\n") != std::string::npos, true);         // red today
}
// Bits 31 / 30 of the draft selection were the PPS / AVS sweeps; they left the charger test for PD Spec (user 2026-12-19) and read 0 at
// every level.
static void test_pd_sweep_selection_bits_are_retired() {
    fixture(); Ui ui; open(ui);
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        CHECK_EQ(ui.charger_test_set_level(uint8_t(l)), true);
        CHECK_EQ(ui.charger_test_selection() & (3u << 30), 0u);
    }
}
// The SCP deep sweep is bit 27 of the draft selection on the wire; the level sets it (Deep on, Medium off).
static void test_scp_sweep_is_a_selection_bit() {
    fixture(); Ui ui; open(ui);
    ui.charger_test_set_level(uint8_t(ct::Level::Medium));
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 0u);
    CHECK_EQ(ui.charger_test_set_scp_sweep(true), false);   // Deep only (user 2026-12-19): refused below Deep
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 0u);
    CHECK_EQ(ui.charger_test_set_scp_sweep(false), true);
    ui.charger_test_set_level(uint8_t(ct::Level::Deep));
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 1u << 27);
    CHECK_EQ(ui.charger_test_set_scp_sweep(false), true);
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 0u);
    CHECK_EQ(ui.charger_test_set_scp_sweep(true), true);
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 1u << 27);
}
// The Huawei entries end with the SCP deep sweep's own line at Deep (user 2026-12-08, Deep only 2026-12-19): OK toggles it (bit 27),
// its note names the step. Below Deep the line is not there.
static void test_scp_sweep_row_in_the_huawei_entries() {
    fixture(); Ui ui; open(ui);
    ui.charger_test_set_level(uint8_t(ct::Level::Deep));
    custom(ui); open_group(ui, kFamHuawei, 1300); ui.tick(1300);
    CHECK_EQ(ui.charger_test_stage(), 1);
    move(ui, 2, 1310); ui.tick(1310);
    dump_screen("ct_group_scp_sweep");   // K2_DUMP render
    check_row_text(2, "SCP sweep", kText, kFocusFill, 2, 150);
    check_row_note(2, "Every 100mV, no load");   // the default depth
    press(ui, Button::Ok, 1320); ui.tick(1320);
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 0u);
    press(ui, Button::Ok, 1330); ui.tick(1330);
    CHECK_EQ(ui.charger_test_selection() & (1u << 27), 1u << 27);
    CHECK_EQ(ct::scp_sweep_points(ctsweep::Depth::Step100, 36000), 66u);   // 4.5-11 V every 100 mV
    CHECK_EQ(ct::scp_sweep_points(ctsweep::Depth::Step200, 36000), 34u);
}
// User decision 2026-11-15: the default run is the Medium level; the draft carries the level in bits 28..29 (bits 31 / 30, the
// retired PD sweeps, read 0).
static void test_the_default_run_is_medium() {
    fixture(); Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_selection() >> 28, 0u);                   // Medium, no sweep
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    CHECK_EQ(ui.charger_test_selection() >> 28, 0x2u);                 // level 2, no PD sweep bit
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
    CHECK_EQ(ui.charger_test_selection() >> 28, 0x1u);
    CHECK_EQ(ui.charger_test_set_level(3), false);                     // no such level
    // The SVOOC ceiling stage follows the level (Medium and Deep, not Light); a usb-a waiver survives Medium and Deep and is dropped at Light.
    CHECK_EQ(ui.charger_test_svooc_cap(), 0u);                         // Light: off
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    CHECK_EQ(ui.charger_test_svooc_cap(), 1u);                         // Deep: on
    CHECK_EQ(ui.charger_test_set_svooc_cap(2), true);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    CHECK_EQ(ui.charger_test_svooc_cap(), 2u);                         // Deep again: the usb-a waiver stays
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium)), true);
    CHECK_EQ(ui.charger_test_svooc_cap(), 2u);                         // Medium: on, the waiver stays too
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
    CHECK_EQ(ui.charger_test_svooc_cap(), 0u);                         // Light: off (detection only)
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium)), true);
    CHECK_EQ(ui.charger_test_svooc_cap(), 1u);                         // Medium: on (the OPPO test runs its guarded trigger)
}
// The Tests list's preset counters are the tests that preset would make at the chosen depth (the list in hand, else a nominal one),
// not the unit entries ("PD only 2" at every depth).
static void check_preset_tails(Ui& ui, bool with_caps) {
    using A = ct::Algorithm;
    constexpr uint32_t kPdMask = ct::kPdFixedAlgorithms | ct::kPpsAlgorithms;
    const uint32_t masks[4] = {ct::kDefaultAlgorithms, ct::kDefaultAlgorithms & kPdMask, ct::kDefaultAlgorithms & ~kPdMask,
                               ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc) | ct::bit(A::Vooc) | ct::bit(A::SuperVooc) |
                               ct::bit(A::SuperVooc65) | ct::bit(A::Vivo)};
    unsigned prev_pd = 0;
    for (const auto l : {ct::Level::Light, ct::Level::Medium, ct::Level::Deep}) {
        CHECK_EQ(ui.charger_test_set_level(uint8_t(l)), true);
        tests(ui); top(ui); ui.tick(1210); settle(ui, 1210);
        ct::Input in; in.cap_mv = ui.context().cap_mv;
        const auto o = ct::with_level({}, l);
        unsigned pd_n = 0;
        for (int r = 0; r < rotations(); ++r) {
            ct::Options p = o; p.selected = masks[r];
            const unsigned want = ct::planned_tests(with_caps ? g_stub.caps : pd::SourceCaps{}, p, in);
            char t[8]; std::snprintf(t, sizeof t, "%u", want);
            const int x0 = kit::kTailX - text_width(kSmall, t);
            check_text_at(kSmall, wizard_text_y(kAllRow + r, kAllRow), t, kDim, kBg, x0);   // All tests is focused and open
            if (r == 1) pd_n = want;
            // Review's count is the same plan as the list's "All tests N" (the defaults are selected): one rule, with or without a list
            if (r == 0) CHECK_EQ(unsigned(ui.charger_test_view().preview.runnable), want);
        }
        // The nominal source offers a PPS range and four fixed levels to walk; the lone 5 V offer of the fixture has nothing more to test.
        // Deep adds no PD rows (the PPS / AVS sweeps are PD Spec's): PD only grows from Light to Medium.
        CHECK_EQ(with_caps || l == ct::Level::Deep ? pd_n >= prev_pd : pd_n > prev_pd, true);
        if (!with_caps && l == ct::Level::Medium) CHECK_EQ(pd_n > 2, true);   // the old entry count
        prev_pd = pd_n;
    }
}
static void dump_screen(const char* name);
// An explicit unit list (the remote START's) changes what the plan runs: the list's counter and Review's follow it.
static void test_preset_counts_follow_the_unit_list() {
    fixture(); g_stub.caps = {}; Ui ui; open(ui);
    ui.charger_test_set_level(uint8_t(ct::Level::Medium));
    tests(ui); top(ui); ui.tick(1210); settle(ui, 1210);
    ct::Input in; in.cap_mv = ui.context().cap_mv;
    const auto o = ct::with_level({}, ct::Level::Medium);
    const unsigned all = ct::planned_tests(pd::SourceCaps{}, o, in);
    CHECK_EQ(unsigned(ui.charger_test_view().preview.runnable), all);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    top(ui); ui.tick(1220); settle(ui, 1220);
    ct::Options p = o; p.units = {};
    for (const uint8_t u : kPdOnly) p.units.add(ct::Unit(u));
    const unsigned want = ct::planned_tests(pd::SourceCaps{}, p, in);
    CHECK_EQ(want < all, true);   // the list narrows the plan
    CHECK_EQ(unsigned(ui.charger_test_view().preview.runnable), want);
    char t[8]; std::snprintf(t, sizeof t, "%u", want);
    check_text_at(kSmall, wizard_text_y(kAllRow, kAllRow), t, kDim, kBg, kit::kTailX - text_width(kSmall, t));
    fixture(); g_stub.caps = {}; Ui rv; open(rv); review(rv, 1500);   // Review with no list read: the nominal plan's counts
    dump_screen("review_nolist");
}
static void test_preset_counts_follow_the_depth() {
    fixture(); Ui ui; open(ui);
    ui.charger_test_set_level(uint8_t(ct::Level::Medium));
    check_preset_tails(ui, true);
    fixture(); g_stub.caps = {}; Ui nui; open(nui);   // no list yet: the nominal one
    check_preset_tails(nui, false);
    // The screens at each depth, in all four rotations (a settled frame each: the no-truncation walk runs on it).
    static constexpr const char* kDepthName[] = {"light", "medium", "deep"};
    for (int rot = 0; rot < rotations(); ++rot) {
        const uint32_t t = 1300 + 10 * rot;
        CHECK_EQ(nui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
        nui.set_rotation(uint8_t(rot), t); top(nui, t); nui.tick(t + 1); settle(nui, t + 1);
        static constexpr ct::Level kLv[] = {ct::Level::Light, ct::Level::Medium, ct::Level::Deep};
        for (int d = 0; d < 3; ++d) {   // the level as the settings page sets it: Light, Medium, Deep
            if (d) { nui.charger_test_set_level(uint8_t(kLv[d])); nui.tick(t + 2 + d); settle(nui, t + 2 + d); }
            char name[40]; std::snprintf(name, sizeof name, "tests_%s_r%d", kDepthName[d], rot);
            dump_screen(name);
        }
    }
}
// Review (step 3/3): the Level row sits above START. START keeps the opening focus; MINUS reaches Level, whose OK cycles
// Medium -> Deep -> Light -> Medium (next_level), the Tests row's step count follows the level, and the footer says what the
// level does. PLUS goes back to START, whose OK opens the confirmation as before.
static void dump_screen(const char* name);
// The amber range chip's line: the blank columns between its kind badge (the PPS fill) and the label strip's "+S" mark in kCaution (a
// folded sweep: the caution tone), -1 when there is no such line. The rows scanned are the chip body (the first run of kCautionT rows);
// the mark sits left of the chip, in the label strip, right of the badge.
static int amber_chip_sweep_gap() {
    int y0 = -1, y1 = -1;
    for (int y = 0; y < LCD_HEIGHT; ++y) {   // the first run of chip rows; the footer's own tone (a caution count) is a later run
        int n = 0;
        for (int x = 0; x < LCD_WIDTH; ++x) n += PANEL[y * LCD_WIDTH + x] == kCautionT;
        if (n >= 100) { if (y0 < 0) y0 = y; y1 = y; }
        else if (y0 >= 0) break;
    }
    if (y0 < 0) return -1;
    int fill_x0 = LCD_WIDTH;
    for (int x = 0; x < LCD_WIDTH; ++x)
        if (PANEL[y0 * LCD_WIDTH + x] == kCautionT && x < fill_x0) fill_x0 = x;
    int first_mark = LCD_WIDTH, last_badge = -1;
    for (int y = y0; y <= y1; ++y)
        for (int x = 0; x < fill_x0; ++x) {
            const uint16_t c = PANEL[y * LCD_WIDTH + x];
            if (c == kCaution && x < first_mark) first_mark = x;
            if (c == kit::kKindFill[unsigned(kit::OfferKind::Pps)] && x > last_badge) last_badge = x;
        }
    return first_mark < LCD_WIDTH && last_badge >= 0 && first_mark > last_badge ? first_mark - last_badge - 1 : -1;
}
// The level lives on the Scan setup page (Review's Depth row opens it): it sets the plan (Light < Medium < Deep) and shows on Review.
static void test_level_shows_on_review() {
    fixture();
    g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300);                                       // 9 V 3 A
    g_stub.caps.pdos[2] = pd::decode_pdo(0xC0000000u | (210u << 17) | (33u << 8) | 100u);           // PPS 3.3-21 V 5 A
    g_stub.vbus_ceiling_mv = 36000;
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
    const unsigned medium = ui.charger_test_view().preview.runnable;
    CHECK_EQ(ui.charger_test_selection() >> 28, 0u);
    ui.charger_test_set_level(uint8_t(ct::Level::Deep)); settle(ui);
    CHECK_EQ(ui.charger_test_selection() >> 28, 0x2u);                             // Deep: level 2 (no PD sweep bits)
    const unsigned deep = ui.charger_test_view().preview.runnable;
    CHECK_EQ(unsigned(ui.charger_test_view().preview.total) >= deep, true);
    ui.charger_test_set_level(uint8_t(ct::Level::Light)); settle(ui);
    CHECK_EQ(ui.charger_test_selection() >> 28, 0x1u);                             // Light
    const unsigned light = ui.charger_test_view().preview.runnable;
    std::printf("[tests-depth] runnable: Light %u, Medium %u, Deep %u\n", light, medium, deep);
    CHECK_EQ(light < medium && medium < deep, true);
    // Review: Depth is a row that opens ("Light"; at Deep the sweeps' step is its tail); OK on START opens the confirmation.
    review(ui); ui.tick(1300);
    check_review_open_row(kDepthRow, "Depth", "Light", {});
    ui.charger_test_set_level(uint8_t(ct::Level::Deep));
    for (uint32_t t = 1320; t <= 1600; t += 20) ui.tick(t);
    check_review_open_row(kDepthRow, "Depth", "Deep", "100mV");
    press(ui, Button::Ok, 1610); settle(ui, 1610);
    CHECK_EQ(ui.charger_test_view().confirming, true);
    press(ui, Button::Back);
    ui.charger_test_set_level(uint8_t(ct::Level::Medium)); settle(ui);
    CHECK_EQ(ui.charger_test_view().preview.runnable, medium);
}
// Results keeps Running's run strip with no clock: done/total, then pass / caution (amber, only when any) / fail / skip (no
// The entries the "Skipped" lines list, counted off a host Layout of the finished grid (not by skipped_count, the code under test):
// a unit's line its chips, the words row its words.
static unsigned listed_skips(std::span<const ct::Step> steps) {
    result_layout::Layout l;
    result_layout::OemNotes oem;
    oem.headers = false;
    oem.vooc_watts = true;   // these runs have no ceiling stage: every VOOC level reads not tested
    result_layout::build(l, steps, oem);
    unsigned n = 0;
    for (size_t r = 0; r < l.row_count; ++r) {
        const auto& row = l.rows[r];
        char dec[sizeof row.label];
        const bool words = row.part != result_layout::Part::Unrun && strpack::unpack(row.label, dec) == "Skipped";
        for (unsigned i = row.first; i < unsigned(row.first) + row.count; ++i)
            n += words || (row.part == result_layout::Part::Unrun && l.tokens[i].chip && !l.tokens[i].glue);
    }
    return n;
}
static void check_results_strip(Ui& ui) {
    const auto& r = ui.charger_test_results();
    unsigned pass = 0, fail = 0, caution = 0, skip = 0;
    for (const auto& s : r.steps()) {
        skip += s.verdict == ct::Verdict::Skip && !result_layout::advertised(s) && !result_layout::never_offered(s);
        const bool c = result_layout::caution(s, r.sweep_view());
        caution += c; pass += s.verdict == ct::Verdict::Pass && !c; fail += s.verdict == ct::Verdict::Fail;
    }
    const auto work = result_layout::run_progress(r.steps());
    const unsigned n[4] = {pass, caution, fail, skip};
    const auto sl = runview::strip_layout(work.done, work.total, n, kContent0.w, false);
    CHECK_EQ(int(sl.glyph_x[1] >= 0), int(caution > 0));
    StrBuf<16> t;
    t.put_u32(work.done).put_char('/').put_u32(work.total);
    check_text_at(sl.tier == 3 ? kLabelFont : kSmall, runlay::kStripY + (sl.tier == 3 ? 3 : 0), t.view(), kText, kBg, runlay::kMargin);
    static constexpr uint16_t kInks[4] = {kOk, kCaution, kError, kDim};
    const Font& f = sl.tier ? kLabelFont : kSmall;
    for (int i = 0; i < 4; ++i) {
        if (sl.glyph_x[i] < 0) continue;
        t.clear(); t.put_u32(n[i]);
        check_text_at(f, runlay::kStripY + (sl.tier ? 3 : 0), t.view(), n[i] ? kInks[i] : kDim, kBg, sl.num_x[i]);
    }
}
static void test_results_strip_is_runnings() {
    for (unsigned kind = 0; kind < 3; ++kind) {
        fixture();
        g_stub.caps.spec_rev = kind == 0 ? 1 : 2;
        if (kind == 2) g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 1};
        Ui ui; open(ui); only_vivo_review(ui);   // only VIVO
        ct::legacy_tune_set(uint8_t(ct::LegacyKnob::QuietMs), ct::kLegacyQuietMs);   // chatter is seen by the PD-quiet wait (default 0 skips it)
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        g_stub.source_revision = {.valid = true, .rev_major = 3, .rev_minor = 2};
        // The charger keeps talking PD after the Legacy attach: one try, one longer retry, then every row of the unit skips.
        g_stub.pd_chatter = true;
        for (uint32_t t = 1500; t <= 120000; t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        // Results keeps Running's strip with no clock: done/total at x6, then each counter's verdict glyph and its count, where
        // strip_layout puts them (a count of 0 dim). The run had no pass and no fail, and all four steps of the unit are skips: "4".
        check_results_strip(ui);
        const auto work = result_layout::run_progress(ui.charger_test_results().steps());
        const unsigned n[4] = {0, 0, 0, 4};
        CHECK_EQ(ui.charger_test_results().steps().size(), 4u);
        check_text_at(kSmall, runlay::kStripY, "4", kDim, kBg, runview::strip_layout(work.done, work.total, n, kContent0.w, false).num_x[3]);
        no_operations();
        ct::legacy_tune_reset();
    }
}
// A finished run of a six-PDO source (five fixed levels and a PPS range), the Results page on screen, rotation 0.
static void six_pdo_fixture() {
    fixture();
    const unsigned fixed_mv[] = {5000, 9000, 12000, 15000, 20000};
    g_stub.caps.num_pdos = 6;
    for (unsigned i = 0; i < 5; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(((fixed_mv[i] / 50) << 10) | 300);
    g_stub.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 100);
}
static void finished_results(Ui& ui, uint32_t& t) {
    open(ui); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
}
// The Results grid is the run's: what the live link says (the Xiaomi SVID, the Mi auth, a source unplugged) adds no line and
// changes nothing after the run ended: its lines, its cursor bounds, the Steps a press opens (user 2026-12-10: no Mi Turbo fact).
static void test_results_grid_is_frozen_at_run_end() {
    static constexpr uint8_t kUfcsOnly[] = {uint8_t(ct::Unit::Ufcs)};
    const auto finished = [](Ui& u, uint32_t& t) {
        open(u); CHECK_EQ(u.charger_test_set_units(kUfcsOnly), true); review(u);
        start_press(u, 1300); press(u, Button::Ok, 1400);
        for (t = 1500; t <= 900000 && u.charger_test_busy(); t += 100) u.tick(t);
        CHECK_EQ(u.charger_test_stage(), 6);
        u.tick(t); t += 200; u.tick(t); t += 200;
        settle(u, t);
    };
    six_pdo_fixture(); Ui plain; uint32_t t;
    finished(plain, t);
    const int plain_lines = plain.list_state().count;
    six_pdo_fixture(); g_stub.vdm.xiaomi = true; g_stub.sink.xiaomi_authed = true;
    Ui ui;
    finished(ui, t);
    const int xiaomi_lines = ui.list_state().count;
    CHECK_EQ(xiaomi_lines, plain_lines);   // the live Xiaomi facts add no row
    g_stub.vdm.xiaomi = false; g_stub.sink.xiaomi_authed = false;   // the charger goes away
    ui.tick(t + 100); t += 200;
    CHECK_EQ(ui.list_state().count, xiaomi_lines);
    press(ui, Button::Ok, t); t += 200; ui.tick(t);     // opens the unit's Steps (a rebuild of the grid on the way back)
    CHECK_EQ(ui.charger_test_stage(), 7);
    press(ui, Button::Back, t); t += 200; ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    settle(ui, t);
    CHECK_EQ(ui.list_state().count, xiaomi_lines);
}
// The Results grid (kit ResultGrid from y 32): the focused unit lights the 54 px label strip (3 px rail + tint) and its first
// verdict cell is a flat pass fill.
static void test_results_grid_rows_rail_and_footer() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    CHECK_EQ(ui.list_state().count > 8, true);
    constexpr int kTop = k2::runlay::kResGridY;
    CHECK_EQ(PANEL[(kTop - 2) * LCD_WIDTH + 100] == kRule && PANEL[(kTop - 1) * LCD_WIDTH + 100] == kRule, true);   // the 2 px rule over the grid
    CHECK_EQ(PANEL[kTop * LCD_WIDTH + 1] == kFocus, true);                                           // rail on the focused row
    CHECK_EQ(PANEL[kTop * LCD_WIDTH + 30] == kFocusFill, true);                                         // and its tint
    CHECK_EQ(PANEL[kTop * LCD_WIDTH + kit::kResultLabelW] == kBg, true);                            // no label rule: white space
    CHECK_EQ(PANEL[(kTop + 1) * LCD_WIDTH + kit::kResultLabelW + 2] == kOkT, true);                        // a passing cell: the flat pass fill
    move(ui, 2); ui.tick(t + 100);
    CHECK_EQ(ui.charger_test_stage(), 6);
}
// A verdict cell is one flat fill with its text centred on it: across the first row's cells the fill never breaks except for the
// 1 px gap between neighbours, and the cells stop short of the right edge.
static void test_results_cells_are_flat_fills() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    unsigned fill = 0, gaps = 0;
    int last_fill = 0, fill_y = k2::runlay::kResGridY;
    for (int y = k2::runlay::kResGridY; y < k2::runlay::kResGridY + 40; ++y) {
        unsigned row_fill = 0;
        int row_last = 0;
        for (int x = kit::kResultLabelW + 1; x < kTwinContentW; ++x) {
            const uint16_t p = PANEL[y * LCD_WIDTH + x];
            if (p == kOkT || p == kError) { ++row_fill; row_last = x; }
        }
        if (row_fill > fill) { fill = row_fill; last_fill = row_last; fill_y = y; }
    }
    // The first unit's 9 V / 12 V rows fail on this stub (VBUS stays 5 V) and the row behind a failed retarget is skipped, which
    // paints no fill: count the gap columns up to the last filled cell only.
    for (int x = kit::kResultLabelW + 1; x < last_fill; ++x) gaps += PANEL[fill_y * LCD_WIDTH + x] == kBg;
    CHECK_EQ(fill > 100, true);
    CHECK_EQ(gaps >= 1 && gaps < 12, true);
    CHECK_EQ(PANEL[fill_y * LCD_WIDTH + kTwinContentW - 1] == kBg || PANEL[fill_y * LCD_WIDTH + kTwinContentW - 1] == kOkT, true);
}
// A source whose converter stops at 19.4 V (the Baseus FH22): VBUS stays at 19.4 V whatever is asked. The PPS 5-21V range then
// plateaus below its top, and the Results screen must say how far it got instead of a red chip:
//   chip amber (tint + a bar under the text), the footer "PPS...: caps 19.4V of 21V" in the caution tone,
//   Steps lead cell amber, Detail band "CAPPED" in amber with "Reached" in place of "Window".
static void test_a_capped_range_reads_amber_and_says_how_far_it_got() {
    fixture();
    g_stub.caps.num_pdos = 3;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.pdos[1] = pd::decode_pdo((400u << 10) | 300);
    g_stub.caps.pdos[2] = pd::decode_pdo(0xc0000000 | (210u << 17) | (33u << 8) | 60);
    g_stub.vbus_ceiling_mv = 19400;   // the converter climbs to what is asked and stops at 19.4 V
    Ui ui; uint32_t t;
    finished_results(ui, t);
    const auto& r = ui.charger_test_results();
    int capped = -1;
    for (size_t i = 0; i < r.steps().size(); ++i)
        if (r.steps()[i].verdict == ct::Verdict::Fail && r.steps()[i].reason == ct::Reason::Capped) capped = static_cast<int>(i);
    CHECK_EQ(capped >= 0, true);
    if (capped < 0) return;
    CHECK_EQ(int(r.steps()[static_cast<size_t>(capped)].measured_mv / 100), 194);
    result_layout::Layout l; result_layout::build(l, r.steps());
    int pps = -1;
    for (size_t i = 0; i < l.rows.size(); ++i) if (!l.rows[i].header && l.rows[i].pd) { pps = static_cast<int>(i); break; }
    CHECK_EQ(pps >= 0, true);   // the PD block: a range line's footer names its kind
    // Focus the PPS row: its footer says how far the converter got, in the caution tone (the chip's own words stay "5-21V 3.2A").
    top(ui, t); settle(ui, t);
    // The chip: an amber tint with the bar under its text (the cursor walks to the PPS line).
    unsigned tint = 0, bar = 0;
    for (int n = 0; n < 24 && tint <= 50; ++n) {
        if (n) { press(ui, Button::Plus); ui.tick(t += 100); settle(ui, t); }
        tint = bar = 0;
        for (int y = k2::runlay::kResGridY; y < kFooterY; ++y)
            for (int x = kit::kResultLabelW + 1; x < 224; ++x) {
                const uint16_t p = PANEL[y * LCD_WIDTH + x];
                tint += p == kPartFill; bar += p == kOnPart;
            }
    }
    CHECK_EQ(tint > 50, true);
    CHECK_EQ(bar > 20, true);
    // Steps of the PPS line (PD leads the grid: its fixed line, then the range line), then OK on the capped step: its toast says how
    // far the range reached, in the caution tone.
    bool capped_toast = false;
    for (unsigned line = 0; line < 4 && !capped_toast; ++line) {
        top(ui, t); move(ui, line, t); settle(ui, t);
        press(ui, Button::Ok); ui.tick(t += 100); settle(ui, t);
        CHECK_EQ(ui.charger_test_stage(), 7);   // Steps
        for (int n = 0; n < 40 && !capped_toast; ++n) {
            const std::string said = ok_toast(ui, t);
            CHECK_EQ(ui.charger_test_stage(), 7);   // OK keeps the list (no Detail page)
            capped_toast = said == "Reached 3.3-19.4V of 21V";
            settle(ui, t);
            if (!capped_toast) { press(ui, Button::Plus); ui.tick(t += 100); settle(ui, t); }
        }
        if (!capped_toast) { press(ui, Button::Back); ui.tick(t += 100); settle(ui, t); }
    }
    CHECK_EQ(capped_toast, true);
}
static void dump_screen(const char* name);
// A pass has no reason and a skipped step never measured anything: the Detail table says "--" (the Window row's placeholder) and the Steps
// row's tail does too, neither a blank cell nor the source's idle voltage in the measured colour.
static void test_a_pass_or_a_skip_reads_as_placeholders() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); CHECK_EQ(ui.painting(), false); };
    const auto& r = ui.charger_test_results();
    const auto mark = [&](ct::Verdict v) {
        for (const auto& s : r.steps()) {
            auto& w = const_cast<ct::Step&>(s);
            w.verdict = v; w.reason = ct::Reason::None; w.detail = 0; w.measured_mv = 12000;
        }
    };
    const auto volt_ink = [&] {
        int n = 0;
        for (int y = kit::kBodyY; y < kFooterY; ++y)
            for (int x = 0; x < kTwinContentW; ++x) n += PANEL[y * LCD_WIDTH + x] == kVolt;   // the rail's own V reading stays out
        return n;
    };
    const auto open_steps = [&] {
        top(ui, t); calm();
        press(ui, Button::Ok); ui.tick(t += 100); calm();
        CHECK_EQ(ui.charger_test_stage(), 7);
        CHECK_EQ(ui.current_opp_rail().title == "STEPS", true);   // the list is called Steps, as its strip and footer say
        top(ui, t); calm();
    };
    mark(ct::Verdict::Pass);
    open_steps();
    CHECK_EQ(volt_ink() > 50, true);   // a measured step keeps its reading
    {   // every pass reads its reading only inside the span it shows; the 12V row does
        bool in12 = false;
        for (int n = 0; n < 8; ++n) {
            const std::string said = ok_toast(ui, t);
            double m = 0, lo = 0, hi = 0;
            const size_t at = said.find(" in ");
            if (at != std::string::npos && std::sscanf(said.c_str(), "%lfV", &m) == 1 && std::sscanf(said.c_str() + at + 4, "%lf-%lfV", &lo, &hi) == 2) {
                CHECK_EQ(m >= lo && m <= hi, true);
                in12 = true;
            }
            CHECK_EQ(ui.context().toast.top, true);
            calm();
            press(ui, Button::Plus); ui.tick(t += 100); calm();
        }
        CHECK_EQ(in12, true);
        top(ui, t); calm();
    }
    CHECK_EQ(ui.charger_test_stage(), 7);   // OK raises the step's toast, the list stays
    calm();
    press(ui, Button::Back); ui.tick(t += 100); calm();
    mark(ct::Verdict::Skip);
    open_steps();
    press(ui, Button::Back); ui.tick(t += 100); calm();   // the way back rebuilds the grid from the marked steps
    open_steps();
    CHECK_EQ(volt_ink(), 0);           // a skipped step shows the placeholder, not 12.0V
    dump_screen("skip_steps");         // K2_DUMP
    CHECK_EQ(ok_toast(ui, t) == "Not run", true);   // a skip with no reason: never a bare "SKIP:"
    dump_screen("skip_toast");
    calm();
    press(ui, Button::Back); ui.tick(t += 100); calm();
    {   // an SCP set the readback never showed: the row ran, so its toast is the engine's words, never "Not run"
        const auto keep = std::vector<ct::Step>(r.steps().begin(), r.steps().end());
        for (const auto& s : r.steps()) {
            auto& w = const_cast<ct::Step&>(s);
            w.group = ct::Group::Scp; w.algorithm = ct::Algorithm::Scp; w.verdict = ct::Verdict::Skip; w.reason = ct::Reason::Request;
            w.detail = uint8_t(fc::Fail::SetIgnored); w.measured_mv = 5008;
        }
        open_steps();
        press(ui, Button::Back); ui.tick(t += 100); calm();   // the way back rebuilds the grid from the SCP rows
        open_steps();
        CHECK_EQ(ok_toast(ui, t) == "Charger ignored the set", true);
        calm();
        press(ui, Button::Back); ui.tick(t += 100); calm();
        for (size_t i = 0; i < keep.size(); ++i) const_cast<ct::Step&>(r.steps()[i]) = keep[i];
    }
    mark(ct::Verdict::Fail);   // a fail whose reading sits inside the band (a timing fail): never "out of" a span that holds it
    open_steps();
    for (int n = 0; n < 8; ++n) {
        const std::string said = ok_toast(ui, t);
        double m = 0, lo = 0, hi = 0;
        const size_t at = said.find(" out of ");
        if (at != std::string::npos && std::sscanf(said.c_str(), "%lfV", &m) == 1 && std::sscanf(said.c_str() + at + 8, "%lf-%lfV", &lo, &hi) == 2)
            CHECK_EQ(m < lo || m > hi, true);
        calm();
        press(ui, Button::Plus); ui.tick(t += 100); calm();
    }
}
// A reading toast ("5.12V in 4.75-5.50V") names the window the verdict judged (charger_test pass_band): never "in" beside a span
// that excludes the reading, never "out of" one that holds it (5 V vSafe5V, QC -2/+3 %, PPS one-sided, legacy +-5 %).
static void test_step_toast_window_agrees_with_the_word() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    settle(ui, t);
    int readings = 0;
    for (unsigned k = 0; k < 12 && readings <= 3; ++k) {   // each row opens its own steps (user, 2026-11-30): walk rows until enough
        top(ui, t); move(ui, k, t); settle(ui, t);
        if (ui.charger_test_cursor() != k) break;
        press(ui, Button::Ok); ui.tick(t += 100); settle(ui, t);
        if (ui.charger_test_stage() != 7) continue;
        const int rows = ui.list_state().count;
        for (int n = 0; n < rows; ++n) {
            const std::string said = ok_toast(ui, t);
            double m = 0, lo = 0, hi = 0;
            char word[8] = {};
            if (std::sscanf(said.c_str(), "%lfV %7s", &m, word) == 2) {
                const bool in = std::string_view(word) == "in";
                const char* span = std::strrchr(said.c_str(), ' ');
                if (span && std::sscanf(span + 1, "%lf-%lfV", &lo, &hi) == 2) {
                    ++readings;
                    CHECK_EQ(lo <= hi, true);
                    CHECK_EQ(m >= lo - 0.005 && m <= hi + 0.005, in);
                }
            }
            settle(ui, t);
            press(ui, Button::Plus); ui.tick(t += 100); settle(ui, t);
        }
        press(ui, Button::Back, t); settle(ui, t);
    }
    CHECK_EQ(readings > 3, true);
}
// Every EPR Enter_Failed reason (pd::epr_fail_name, refused outright or over a listed level) reads whole in the Steps row's note
// and in the step's toast, in all four rotations (a cut fails the run). K2_DUMP: epr_reason2_toast[_rot<r>].
static void test_epr_fail_reasons_fit_the_step_toast() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); CHECK_EQ(ui.painting(), false); };
    const auto& r = ui.charger_test_results();
    unsigned seen = 0;
    for (const unsigned base : {unsigned(ct::kDetailEprFail), unsigned(ct::kDetailEprOfferedRefused)})
        for (unsigned code = 0; code < (base == ct::kDetailEprFail ? 8u : 6u); ++code) {
            for (const auto& s : r.steps()) {
                auto& w = const_cast<ct::Step&>(s);
                w.verdict = ct::Verdict::Skip; w.reason = ct::Reason::EprRefused; w.detail = uint8_t(base + code); w.measured_mv = 0;
            }
            top(ui, t); calm();
            press(ui, Button::Ok); ui.tick(t += 100); calm();
            press(ui, Button::Back); ui.tick(t += 100); calm();   // the way back rebuilds the grid from the marked steps
            top(ui, t); calm();
            press(ui, Button::Ok); ui.tick(t += 100); calm();
            CHECK_EQ(ui.charger_test_stage(), 7);
            top(ui, t); calm();
            const std::string said = ok_toast(ui, t);
            CHECK_EQ(ui.charger_test_stage(), 7);
            char words[40];
            const std::string_view want = k2::strpack::unpack(pd::epr_fail_name(uint8_t(code)), words);
            for (const uint8_t rot : {0, 1, 2, 3}) {
                ui.set_rotation(rot, t); calm();   // a cut in any rotation fails the run (K2_TRUNC_LOG)
                if (code == 2 && base == ct::kDetailEprFail) {
                    char name[40];
                    std::snprintf(name, sizeof name, rot ? "epr_reason2_toast_rot%u" : "epr_reason2_toast", unsigned(rot));
                    dump_screen(name);
                }
            }
            ui.set_rotation(0, t); calm();
            CHECK_EQ(said.ends_with(want), true);   // "Not run: <reason>", or the reason alone past 30 cells
            seen += said.ends_with(want);
            press(ui, Button::Back); ui.tick(t += 100); calm();
        }
    CHECK_EQ(seen, 14u);
}
// Every note a Steps row can show (each reason, engine code and PD kind the tables hold) fits the note box whole, and is painted whole in
// all four rotations. Hardware 2026-12-24: "Skip: VID not OPPO/OnePlus/vi".
static void test_every_step_note_is_shown_whole() {
    std::map<std::string, ct::Step> shapes;
    for (unsigned r = 0; r <= unsigned(ct::Reason::MaxRefused); ++r)
        for (unsigned a = 0; a < unsigned(ct::Algorithm::Count); ++a)
            for (unsigned det = 0; det < 256; ++det)
                for (const uint8_t pos : {uint8_t(0), uint8_t(3), uint8_t(9)})
                    for (const auto v : {ct::Verdict::Pass, ct::Verdict::Fail, ct::Verdict::Skip}) {
                        // The narrow run: every code on a failed step, the other verdicts ("Skip: " goes before the note) at the low codes.
                        if (!wide_run() && (pos == 3 || (v != ct::Verdict::Fail && (pos || det > 24)))) continue;
                        ct::Step s;
                        s.reason = ct::Reason(r);
                        s.algorithm = A(a);
                        s.group = ct::group(s.algorithm);
                        s.verdict = v;
                        s.detail = uint8_t(det);
                        s.pos = pos;
                        s.avs = pos != 0;
                        s.mv = 12000;            // the widest floor a caution prints is two digits
                        s.pdo = (21000u << 16) | 11100u;
                        StrBuf<48> b;
                        const std::string_view note = step_note(b, s, {});
                        if (!note.empty()) shapes.emplace(std::string(note), s);
                    }
    unsigned wide = 0;
    for (const auto& [note, s] : shapes) {
        if (fits_px(kLabelAdv, note.c_str(), kit::kNoteMaxPx)) continue;
        ++wide;
        std::printf("step note too long (%zu cells): \"%s\"\n", note.size(), note.c_str());
    }
    CHECK_EQ(wide, 0u);
    CHECK_EQ(shapes.size() > 100, true);
    CHECK_EQ(shapes.count("VID not OPPO/OnePlus/vivo"), 1u);
    CHECK_EQ(shapes.count("Skip: no VBUS with OPPO cable"), 1u);
    if (wide) return;
    // The page paints them whole: the notes the PD rows can carry, on the Steps page of the run's PD line.
    static constexpr uint8_t kPdOnly[] = {uint8_t(ct::Unit::Pd)};
    six_pdo_fixture(); Ui ui; uint32_t t;
    open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); CHECK_EQ(ui.painting(), false); };
    const auto& r = ui.charger_test_results();
    top(ui, t); calm();
    press(ui, Button::Ok); ui.tick(t += 100); calm();
    static std::set<std::string> drawn;   // every text a frame drew, as it was drawn
    std::set<std::string> done;
    unsigned missing = 0, nth = 0;
    for (const auto& [note, shape] : shapes) {
        if (shape.reason == ct::Reason::ClassAOnly) continue;   // a QC Class B row's, never a PD row's
        if (!wide_run() && nth++ % 8 != 0 && note.size() < 26) continue;   // quick: the two-line notes and every eighth other
        std::set<std::string> want;   // a level and a range word the same reason apart
        for (const auto& s : r.steps()) {
            if (s.group != ct::Group::Pd) continue;
            auto& w = const_cast<ct::Step&>(s);   // the row keeps its own protocol and level
            w.verdict = shape.verdict; w.reason = shape.reason; w.detail = shape.detail; w.measured_mv = 0;
            StrBuf<48> b;
            std::string text(step_note(b, s, {}));
            if (text.empty()) continue;
            text[0] = char(std::toupper(text[0]));
            want.insert(text);
        }
        if (want.empty() || std::includes(done.begin(), done.end(), want.begin(), want.end())) continue;
        done.insert(want.begin(), want.end());
        press(ui, Button::Back); ui.tick(t += 100); calm();   // Back rebuilds the grid over the changed steps
        top(ui, t); calm();
        press(ui, Button::Ok); ui.tick(t += 100); calm();
        CHECK_EQ(ui.charger_test_stage(), 7);
        top(ui, t); calm();
        trunc::set_text_hook([](const Font*, std::string_view s, int, int, int, int, int, int, int, bool, unsigned) { drawn.emplace(s); });
        for (const uint8_t rot : {1, 2, 3, 0}) {
            if (!wide_run() && rot > 1) continue;
            drawn.clear();
            ui.set_rotation(rot, t); calm();
            if (std::any_of(want.begin(), want.end(), [](const std::string& s) { return drawn.count(s) != 0; })) continue;
            if (++missing <= 5) std::printf("step note \"%s\" not drawn whole at rotation %u\n", want.begin()->c_str(), unsigned(rot));
        }
        trunc::set_text_hook(nullptr);
    }
    CHECK_EQ(missing, 0u);
    CHECK_EQ(done.size() > (wide_run() ? 100u : 20u), true);
}
// The Running header's counter beside the bar: executed rows done of executed rows (result_layout::run_progress), the numbers the
// bar draws. A plan-time skip (a level the K2's own ceiling cannot reach) is no work: it is in neither number.
static bool counter_says(std::string_view text) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    gfx_text(kContent0, kSmall, runlay::kMargin, runlay::kStripY, text, kText, kBg);
    unsigned diff = 0;
    for (int y = runlay::kStripY; y < runlay::kStripY + kSmall.height; ++y)
        for (int x = 6; x < 6 + text_width(kSmall, text); ++x) diff += actual[y * LCD_WIDTH + kOx + x] != PANEL[y * LCD_WIDTH + x];
    std::copy(actual.begin(), actual.end(), g_panel);
    return diff == 0;
}
static void test_the_running_counter_counts_executed_rows_like_the_bar() {
    six_pdo_fixture();
    g_stub.vbus_ceiling_mv = 12000;
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    unsigned checked = 0, skips_seen = 0;
    for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) {
        ui.tick(t);
        if (ui.charger_test_stage() != 5 || ui.painting()) continue;
        const auto steps = ui.charger_test_results().steps();
        const auto work = result_layout::run_progress(steps);
        skips_seen += std::count_if(steps.begin(), steps.end(), [](const ct::Step& s) { return s.verdict == ct::Verdict::Skip; }) != 0;
        StrBuf<16> want;
        want.put_u32(work.done).put_char('/').put_u32(work.total);
        CHECK_EQ(counter_says(want.view()), true);
        ++checked;
    }
    CHECK_EQ(checked > 3, true);
    CHECK_EQ(skips_seen > 0, true);   // the run did plan-time skips, or the check above proves nothing
}
// A PD kind the charger never offered (result_layout::never_offered: the "None" row) is no skip: the Results header's skip count
// (and Running's strip) leaves it out (user, 2026-11-28); the row footers keep their own words.
static void test_not_offered_steps_are_not_counted_as_skips() {
    six_pdo_fixture();   // SPR only: the EPR and EPR AVS placeholders are never offered
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
    const auto& r = ui.charger_test_results();
    unsigned pass = 0, fail = 0, caution = 0, skip = 0, none = 0;
    for (const auto& s : r.steps()) {
        const bool c = result_layout::caution(s, r.sweep_view());
        caution += c; pass += s.verdict == ct::Verdict::Pass && !c; fail += s.verdict == ct::Verdict::Fail;
        if (result_layout::never_offered(s)) ++none;
        else skip += s.verdict == ct::Verdict::Skip;
    }
    CHECK_EQ(none > 0, true);   // the fixture has placeholders, or the check below proves nothing
    (void)pass; (void)fail; (void)skip;
    check_results_strip(ui);
}
// The header's S counts the steps not run: a PD offer a Light run listed (result_layout::advertised, a Pass cell) is no skip, the same count as the summary line (charger_summary.py) and the web tally (QA 2026-12-05: "1S" beside "2 skip").
static void test_light_listing_is_not_counted_as_skips() {
    six_pdo_fixture();
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
    const auto& r = ui.charger_test_results();
    unsigned caution = 0, skip = 0, listed = 0;
    for (const auto& s : r.steps()) {
        caution += result_layout::caution(s, r.sweep_view());
        listed += result_layout::noted(s);
        skip += s.verdict == ct::Verdict::Skip && !result_layout::never_offered(s) && !result_layout::noted(s);
    }
    CHECK_EQ(listed > 0, true);   // the Light run listed offers, or the check below proves nothing
    (void)caution; (void)skip;
    check_results_strip(ui);
}
// The UGREEN 65W Light run of 2026-12-23: QC3, SCP (adapter data: 5, 10, 12, 4.5 V) and VIVO. Nothing above 5 V is asked.
static void dump_screen(const char* name);
// The user's Light run (2026-12-23): QC3, SCP with adapter data, VIVO detect. Ends on Results.
static void light_legacy_run(Ui& ui, uint8_t rot, uint32_t& t) {
    fixture();
    g_stub.fc_caps.scp = {.min_mv = 3400, .max_mv = 12000, .min_ma = 1000, .max_ma = 2250, .valid = true};
    constexpr uint8_t units[] = {uint8_t(ct::Unit::Qc3), uint8_t(ct::Unit::Scp), uint8_t(ct::Unit::Vivo)};
    g_stub.fc_start_hook = [](int proto) { g_stub.fc_status_fail = proto == int(fc::Proto::Vivo) ? int(fc::Fail::Detected) : 0; };
    ui.init(0); ui.set_rotation(rot, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
    CHECK_EQ(ui.charger_test_set_units(units), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    bool shot = false;   // K2_DUMP: light_running_rot<r>, the SCP unit running: its levels nobody asks stay on its line, struck
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) {
        ui.tick(t);
        const auto& r = ui.charger_test_results();
        if (shot || r.index() >= r.steps().size() || r.steps()[r.index()].algorithm != ct::Algorithm::Scp || r.state() != ct::State::Holding) continue;
        shot = true;
        for (int i = 0; i < 8; ++i) ui.tick(t += 100);
        char name[32];
        std::snprintf(name, sizeof name, "light_running_rot%u", unsigned(rot));
        dump_screen(name);
    }
    g_stub.fc_start_hook = nullptr;
    g_stub.fc_status_fail = 0;
    CHECK_EQ(ui.charger_test_stage(), 6);
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
}
// The full plan at each level, on a charger that answers PD, SCP and vivo: the head counts what the "Skipped" lines list, whatever
// the rotation. K2_DUMP: full_<level>_rot<r>_p<n>, one frame per screenful of the Results grid.
static void test_full_runs_list_what_the_head_counts() {
    struct Lv { const char* name; ct::Level level; };
    for (const Lv lv : {Lv{"light", ct::Level::Light}, Lv{"medium", ct::Level::Medium}, Lv{"deep", ct::Level::Deep}})
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            fixture();
            g_stub.fc_caps.scp = {.min_mv = 3400, .max_mv = 12000, .min_ma = 1000, .max_ma = 2250, .valid = true};
            g_stub.fc_start_hook = [](int proto) { g_stub.fc_status_fail = proto == int(fc::Proto::Vivo) ? int(fc::Fail::Detected) : 0; };
            Ui ui; uint32_t t = 0;
            ui.init(0); ui.set_rotation(rot, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
            CHECK_EQ(ui.charger_test_set_level(uint8_t(lv.level)), true);
            review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
            for (t = 1500; t <= 1800000 && ui.charger_test_busy(); t += 100) {
                const auto& r = ui.charger_test_results();
                const ctsweep::Live live = r.sweep_live();
                if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
                else if (!r.steps().empty() && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                         (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
                    g_stub.pm.vbus_mv = int(r.steps()[r.index()].mv);
                else g_stub.pm.vbus_mv = r.state() == ct::State::Detach ? 0 : 5000;
                ui.tick(t);
            }
            g_stub.fc_start_hook = nullptr;
            g_stub.fc_status_fail = 0;
            CHECK_EQ(ui.charger_test_busy(), false);
            CHECK_EQ(ui.charger_test_stage(), 6);
            const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); };
            calm();
            if (rot == 0) check_results_strip(ui);   // the strip's positions there are portrait's
            int offset = -1, page = 0;
            for (int i = 0; i < ui.list_state().count; ++i) {
                const auto s = ui.list_state();
                if (s.offset != offset && (offset < 0 || s.offset >= offset + 3 || i + 1 >= s.count)) {
                    offset = s.offset;
                    char name[48];
                    std::snprintf(name, sizeof name, "full_%s_rot%u_p%d", lv.name, unsigned(rot), page++);
                    dump_screen(name);
                }
                press(ui, Button::Plus, t += 100); ui.tick(t += 400); calm();
            }
            char name[48];
            std::snprintf(name, sizeof name, "full_%s_rot%u_end", lv.name, unsigned(rot));
            dump_screen(name);
        }
}
static void test_light_run_unrun_levels() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui ui; uint32_t t = 0;
        light_legacy_run(ui, rot, t);
        char name[32];
        std::snprintf(name, sizeof name, "light_unrun_rot%u", unsigned(rot));
        dump_screen(name);
        check_results_strip(ui);
        if (rot) continue;
        const auto steps = ui.charger_test_results().steps();
        CHECK_EQ(result_layout::skipped_count(steps), 11u);   // steps: QC3 9 / 12 / 9V, SCP 3, VIVO 2, QC3B 3
        CHECK_EQ(listed_skips(steps), 8u);   // the Skipped lines' entries: QC3 9V once, the QC3B family one word
        // What ran stays in its unit's row, green; every level the Light run never asked is struck on a "Skipped" line of its unit
        result_layout::Layout l; result_layout::OemNotes oem; oem.headers = false;
        result_layout::build(l, steps, oem);
        std::string said;
        for (size_t r = 0; r < l.row_count; ++r) {
            const auto& row = l.rows[r];
            if (!row.count) continue;
            char dec[sizeof row.label];
            said += std::string(strpack::unpack(row.label, dec));
            for (unsigned k = row.first; k < unsigned(row.first) + row.count; ++k) {
                const auto& tok = l.tokens[k];
                said += ' ';
                said += tok.text;
                if (tok.chip) CHECK_EQ(int(tok.tone), int(row.part == result_layout::Part::Unrun ? result_layout::Tone::Skip : result_layout::Tone::Pass));
            }
            said += ';';
        }
        CHECK_STR(said.c_str(), "QC3 5V;SCP 5V;VIVO detected;Skipped QC3 9V 12V;Skipped SCP 10V 22.5W 12V 27W 4.5V 10.1W;"
                                "Skipped VIVO 9V 11V;Skipped QC3B;");
        // the watts the adapter claimed stay reachable: the SCP line's Steps, OK on a level
        const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); };
        std::string toast;
        for (unsigned k = 0; k < 20 && toast.find("claimed") == std::string::npos; ++k) {
            top(ui, t); move(ui, k, t); calm();
            press(ui, Button::Ok, t += 100); calm();
            if (ui.charger_test_stage() != 7) continue;
            toast = ok_toast(ui, t);
            settle(ui, t);
            press(ui, Button::Back, t += 100); calm();
        }
        CHECK_EQ(toast.find("22.5W claimed") != std::string::npos, true);
    }
}
// The family Steps pages of a source that offers fixed 5/9/15/20 V, two PPS ranges, SPR AVS and EPR fixed 28 V, behind a converter
// that follows every request (a clean PD-only run with the sweep on): every Results line opened, at the four rotations, plus the
// list scrolled. K2_DUMP=dir writes dir/k2_fam_rot<r>_line<k>[_scrolled].panel (tools/panel2png.py makes the PNGs); without K2_DUMP
// it walks the scenes. The whole truncation walk (every UI test fails on a cut) runs over these screens.
static void family_offer() {
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4};
    fixture();
    g_stub.vbus_ceiling_mv = 36000;
    g_stub.caps.num_pdos = 8; g_stub.caps.epr = true;
    for (unsigned i = 0; i < 8; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
}
// The Results line of the first row called `label`, and what its Steps page must say: how many steps it lists, their tally and the
// place of the first caution among them. -1 line when no such row. Built from the finished run the way the page builds its grid.
// The steps a Results line's Steps page lists, as the page picks them: a PD line the steps behind its chips (result_layout::line_pick),
// any other line its row's (row_has). Built from the finished run the way the page builds its grid.
static std::vector<bool> line_lists(std::span<const ct::Step> steps, const ctsweep::View& view, int line) {
    result_layout::CompactGrid g;
    std::array<result_layout::CompactLine, result_layout::kMaxLines> ln;
    result_layout::OemNotes oem; oem.headers = false;
    const size_t n = result_layout::build_compact(g, result_layout::kGridMetrics, ln, steps, oem, view);
    std::vector<bool> out(steps.size(), false);
    if (line < 0 || size_t(line) >= n) return out;
    const auto& cr = g.rows[ln[size_t(line)].row()];
    const bool pd = cr.kind == result_layout::CompactKind::Pd, folded = cr.kind == result_layout::CompactKind::Collapsed;
    result_layout::LinePick p;
    if (pd) {
        result_layout::RowTokens rt;
        result_layout::row_tokens(g, ln[size_t(line)].row(), steps, view, rt);
        p = result_layout::line_pick(rt, ln[size_t(line)], steps, cr.mv & 1u, cr.part);
    } else if (folded) p = result_layout::collapsed_pick(g, ln[size_t(line)].row(), steps);
    for (size_t i = 0; i < steps.size(); ++i) out[i] = pd || folded ? result_layout::line_has(p, steps, i) : result_layout::row_lists(cr, steps, i);
    return out;
}
// The word a Results line's footer and its Steps page's footer start with: a PD line's kind ("PPS", "AVS", "EPR AVS", "PD"), else the
// row's label. Built from the finished run the way the page builds its grid.
static std::string line_label(std::span<const ct::Step> steps, const ctsweep::View& view, int line) {
    result_layout::CompactGrid g;
    std::array<result_layout::CompactLine, result_layout::kMaxLines> ln;
    result_layout::OemNotes oem; oem.headers = false;
    const size_t n = result_layout::build_compact(g, result_layout::kGridMetrics, ln, steps, oem, view);
    if (line < 0 || size_t(line) >= n) return {};
    const auto& cr = g.rows[ln[size_t(line)].row()];
    char dec[24];
    if (cr.kind == result_layout::CompactKind::Pd) {
        result_layout::RowTokens rt;
        result_layout::row_tokens(g, ln[size_t(line)].row(), steps, view, rt);
        const auto p = result_layout::line_pick(rt, ln[size_t(line)], steps, cr.mv & 1u, cr.part);
        if (cr.part != result_layout::Part::Unrun) return std::string(strpack::unpack(result_layout::line_word(p, steps), dec));
    }
    return std::string(strpack::unpack(result_layout::row_label(g, ln[size_t(line)].row()), dec));
}
struct FamilyPick {
    int line = -1;
    unsigned count = 0;
    int first_caution = -1;
    uint8_t algo = 0, pos = 0;   // the row's own APDO (a range row)
    result_layout::FamilyTally tally;
};
static FamilyPick pick_family(Ui& ui, const char* label) {
    FamilyPick pick;
    const auto steps = ui.charger_test_results().steps();
    const auto view = ui.charger_test_results().sweep_view();
    result_layout::Layout layout;
    result_layout::OemNotes oem; oem.headers = false;
    result_layout::build(layout, steps, oem, view);
    std::array<result_layout::Line, result_layout::kMaxLines> ln;
    const size_t line_n = result_layout::wrap(layout, result_layout::kGridMetrics, ln);
    // A kind word ("PPS", "AVS") picks the first line of the PD block that holds a chip of that kind: its APDO is algo / pos.
    for (size_t k = 0; k < line_n && pick.line < 0; ++k) {
        if (std::string_view(layout.rows[ln[k].row].label) == label) pick.line = int(k);
        for (size_t i = ln[k].first; pick.line < 0 && i < size_t(ln[k].first) + ln[k].count; ++i) {
            const auto& t = layout.tokens[i];
            if (t.kind && std::string_view(result_layout::kind_word(t.kind)) == label) {
                pick.line = int(k);
                pick.algo = uint8_t(result_layout::kind_algorithm(t.kind)); pick.pos = uint8_t(t.mv);
            }
        }
    }
    if (pick.line < 0) return pick;
    const auto& row = layout.rows[ln[size_t(pick.line)].row];
    if (!pick.algo) { pick.algo = uint8_t(row.algorithm); pick.pos = row.pos; }
    const auto lists = line_lists(steps, view, pick.line);
    for (size_t i = 0; i < steps.size(); ++i) {
        const auto& s = steps[i];
        if (!lists[i]) continue;
        const bool caution = result_layout::caution(s, view);
        if (caution && pick.first_caution < 0) pick.first_caution = int(pick.count);
        ++pick.count;
        pick.tally.caution += caution;
        pick.tally.pass += s.verdict == ct::Verdict::Pass && !caution;
        pick.tally.fail += s.verdict == ct::Verdict::Fail;
        pick.tally.listed += result_layout::advertised(s);
        pick.tally.skip += s.verdict == ct::Verdict::Skip && !result_layout::advertised(s);
    }
    return pick;
}
// K2_DUMP: a Deep SCP-only run with the sweep (limits 3.4-11 V): its Results grid and the SCP row's Steps.
static int family_list_top();
static void test_scp_sweep_results_scene() {
    fixture();
    g_stub.fc_caps.scp = {.min_mv = 3400, .max_mv = 11000, .min_ma = 1000, .max_ma = 4000, .valid = true};
    constexpr uint8_t units[] = {uint8_t(ct::Unit::Scp)};
    Ui ui; ui.init(0); ui.set_rotation(0, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    CHECK_EQ(ui.charger_test_set_units(units), true);
    static int scp_starts;   // the first SCP session ends on "detected" (as the FH22): the wide chip wraps the header onto a second line
    scp_starts = 0;
    g_stub.fc_start_hook = [](int proto) {
        if (proto == int(fc::Proto::Scp)) g_stub.fc_status_fail = scp_starts++ == 0 ? int(fc::Fail::Detected) : 0;
    };
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
        const auto& r = ui.charger_test_results();
        const ctsweep::Live live = r.sweep_live();
        if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
        else if (!r.steps().empty() && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                 (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
            g_stub.pm.vbus_mv = r.steps()[r.index()].mv;
        else g_stub.pm.vbus_mv = 5000;
        ui.tick(t);
    }
    g_stub.fc_start_hook = nullptr;
    g_stub.fc_status_fail = 0;
    const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); };
    ui.tick(t += 200); calm();
    CHECK_EQ(ui.charger_test_stage(), 6);
    unsigned sweeps = 0;
    for (const auto& s : ui.charger_test_results().steps()) sweeps += ct::is_scp_sweep(s) && s.verdict == ct::Verdict::Pass;
    CHECK_EQ(sweeps, 1u);
    top(ui, t); calm();
    dump_screen("scp_results");
    const auto scp = pick_family(ui, "SCP");
    CHECK_EQ(scp.count, 6u);   // the SCP row's Steps include the sweep ("SCP 3.4-11V")
    unsigned ok_label = 0;     // the label wears the sweep's pass ink (rotation 0: the label strip right of the rail)
    for (int y = 40; y < 100; ++y) for (int x = 16; x < 16 + kit::kResultLabelW; ++x) ok_label += PANEL[y * LCD_WIDTH + x] == kOk;
    CHECK_EQ(ok_label > 0, true);
    if (scp.line < 0) return;
    for (int k = 0; k < scp.line; ++k) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }
    press(ui, Button::Ok); ui.tick(t += 100); calm();
    CHECK_EQ(ui.charger_test_stage(), 7);
    dump_screen("scp_steps");
    {   // both lines of the header wear the label (user 2026-12-23), only the first the sweep "S" (seen on the K2, 2026-12-08)
        const int bottom = family_list_top();
        int runs = 0, width[4]{};
        bool prev = false;
        for (int y = kit::kBodyY; y < bottom; ++y) {
            bool ink = false;
            for (int x = 16; x < 16 + kit::kResultLabelW; ++x)
                if (PANEL[y * LCD_WIDTH + x] == kDim || PANEL[y * LCD_WIDTH + x] == kOk) {   // label text, the mark
                    ink = true;
                    if (runs < 4) width[runs + !prev - 1] = std::max(width[runs + !prev - 1], x - 16);
                }
            runs += ink && !prev;
            prev = ink;
        }
        CHECK_EQ(runs, 2);
        CHECK_EQ(width[0] > width[1], true);   // "SCP" and its "S" against "SCP" alone
    }
    for (int k = 0; k < 5; ++k) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }
    dump_screen("scp_steps_sweep");
}
// The y of the first list row's top on a family Steps page: the grid header sits above it. The cursor is on the first row, so the focus
// bar (x 0..2) starts 1 px under that row's top hairline.
static int family_list_top() {
    int y = kit::kBodyY;
    while (y < LCD_HEIGHT && PANEL[y * LCD_WIDTH + 1] != kFocus) ++y;
    return y - 1;
}
// A charger with SPR AVS and no EPR (UGREEN 65W, user 2026-12-24): the AVS row ran, so the "None" row and its Steps say "EPR AVS",
// never a bare "AVS"; a skipped EPR AVS range reads "EAVS" on the PD "Skipped" line. All four rotations, nothing cut (every UI test fails
// on a cut). K2_DUMP: epr_avs_none_rot<r>, epr_avs_steps_rot<r>, epr_avs_skipped_rot<r>.
static void test_what_did_not_run_names_epr_avs() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture();
        constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x00064145, 0xE004B145};
        g_stub.caps.num_pdos = 5;
        for (unsigned i = 0; i < 5; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
        Ui ui; ui.init(0); ui.set_rotation(rot, 900); ui.tick(1000);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 1800000 && ui.charger_test_busy(); t += 100) {
            const auto& r = ui.charger_test_results();
            const ctsweep::Live live = r.sweep_live();
            if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
            else if (r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                     (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
                g_stub.pm.vbus_mv = int(r.steps()[r.index()].mv);
            else g_stub.pm.vbus_mv = r.state() == ct::State::Detach ? 0 : 5000;
            ui.tick(t);
        }
        CHECK_EQ(ui.charger_test_stage(), 6);
        const auto calm = [&] { for (int i = 0; i < 80 && ui.painting(); ++i) ui.tick(t += 100); CHECK_EQ(ui.painting(), false); };
        const auto shot = [&](const char* what) {
            char name[40];
            std::snprintf(name, sizeof name, "epr_avs_%s_rot%u", what, unsigned(rot));
            dump_screen(name);
        };
        ui.tick(t += 200); ui.tick(t += 200); calm();
        const auto steps = ui.charger_test_results().steps();
        const auto view = ui.charger_test_results().sweep_view();
        const auto pick_line = [&](const char* label) {   // the cursor to the first line of this label; its Steps' names
            std::string said;
            const int n = ui.list_state().count;
            int line = 0;
            while (line < n && line_label(steps, view, line) != label) ++line;
            CHECK_EQ(line < n, true);
            top(ui, t); calm(); move(ui, unsigned(line), t += 100); ui.tick(t += 400); calm();
            const auto has = line_lists(steps, view, line);
            for (size_t i = 0; i < steps.size(); ++i)
                if (has[i]) said += std::string(step_label::label(steps[i]).c_str()) + ";";
            return said;
        };
        CHECK_STR(pick_line("None").c_str(), "EPR;PPS;EPR AVS;");
        shot("none");
        press(ui, Button::Ok, t += 100); ui.tick(t += 400); calm();
        CHECK_EQ(ui.charger_test_stage(), 7);
        CHECK_EQ(ui.list_state().count, 3);
        shot("steps");
        for (const auto& s : steps) {   // the same run on a charger with EPR AVS, refused: its range is on the PD "Skipped" line
            if (s.algorithm != ct::Algorithm::EprAvs) continue;
            auto& w = const_cast<ct::Step&>(s);
            w.pdo = 0xD230968C; w.pos = 9; w.mv = 15000; w.reason = ct::Reason::CableLimit;
        }
        press(ui, Button::Back, t += 100); ui.tick(t += 400); calm();
        CHECK_STR(pick_line("Skipped").c_str(), "EPR AVS 15V;");
        shot("skipped");
        press(ui, Button::Ok, t += 100); ui.tick(t += 400); calm();
        CHECK_EQ(ui.charger_test_stage(), 7);
        shot("skipped_steps");
    }
}
static void test_family_steps_scenes() {
    family_offer();
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const auto calm = [&] {
        for (int i = 0; i < 80 && ui.painting(); ++i) ui.tick(t += 20);
        CHECK_EQ(ui.painting(), false);
    };
    ui.tick(t += 200); ui.tick(t += 200); calm();
    const int lines = ui.list_state().count;
    CHECK_EQ(lines >= 5, true);
    // The same layout the page built: the rows and lines the Results cursor walks (no section headers: the grid is units only).
    const auto steps = ui.charger_test_results().steps();
    const auto view = ui.charger_test_results().sweep_view();
    result_layout::Layout layout;
    result_layout::OemNotes oem; oem.headers = false;
    result_layout::build(layout, steps, oem, view);
    std::array<result_layout::Line, result_layout::kMaxLines> ln;
    const size_t line_n = result_layout::wrap(layout, result_layout::kGridMetrics, ln);
    CHECK_EQ(int(line_n), lines);
    // A line of the grid is tall (a current under the volts) when one of its chips carries a current after the space.
    const auto line_h = [&](const result_layout::Line& l) {
        for (size_t i = l.first; i < size_t(l.first) + l.count; ++i)
            if (layout.tokens[i].chip && std::strchr(layout.tokens[i].text, ' ')) return int(kit::kResultRowHCur);
        return int(kit::kResultRowH);
    };
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        ui.set_rotation(rot, t); calm();
        top(ui, t); calm();
        {
            char name[64];
            std::snprintf(name, sizeof name, "fam_rot%u_results", unsigned(rot));
            dump_screen(name);
        }
        for (int k = 0; k < lines; ++k) {
            const auto& row = layout.rows[ln[size_t(k)].row];
            top(ui, t); move(ui, unsigned(k), t); calm();
            press(ui, Button::Ok, t); calm();
            CHECK_EQ(ui.charger_test_stage(), 7);
            if (ui.charger_test_stage() != 7) { press(ui, Button::Back, t); calm(); continue; }
            // Only this line's steps: its own range with its sweep, its levels, not the whole protocol family.
            unsigned want = 0, swept = 0, ranged = 0;
            const auto lists = line_lists(steps, view, k);
            for (size_t i = 0; i < steps.size(); ++i) {
                const auto& s = steps[i];
                if (!lists[i]) continue;
                ++want;
                (ct::is_sweep(s) ? swept : ranged) += 1;
            }
            CHECK_EQ(want > 0, true);
            bool marked = false;
            for (size_t i = ln[size_t(k)].first; i < size_t(ln[size_t(k)].first) + ln[size_t(k)].count; ++i) marked = marked || layout.tokens[i].sweep;
            if (marked) {
                CHECK_EQ(swept >= 1, true);   // a chip marked S: its Steps page lists the sweep beside the range steps
                CHECK_EQ(ranged >= 1, true);
            }
            CHECK_EQ(unsigned(ui.list_state().count), want);
            if (want < steps.size()) CHECK_EQ(ui.list_state().count < int(steps.size()), true);
            const std::string word = line_label(steps, view, k);
            char name[64];
            std::snprintf(name, sizeof name, "fam_rot%u_line%d", unsigned(rot), k);
            dump_screen(name);
            if (rot == 0) {   // the grid header is the picked row's own lines (at most two); the list starts under it (its hairline, then the focus bar at x 0..2)
                int first = k;
                while (first > 0 && !ln[size_t(first)].head) --first;
                int h = 0, n = 0;
                if (row.pd) { first = k; h = line_h(ln[size_t(k)]); n = 2; }   // the PD block's header is the opened line alone
                if (word == "Skipped" || word == "No reply" || word == "None") n = 2;   // a folded row has no header
                while (n < 2 && first + n < int(line_n) && ln[size_t(first + n)].row == ln[size_t(first)].row && (n == 0 || !ln[size_t(first + n)].head)) h += line_h(ln[size_t(first + n++)]);
                int y = 2;
                while (y < 240 && PANEL[y * LCD_WIDTH + 1] != kFocus) ++y;
                CHECK_EQ(y, 2 + h + 1);
                press(ui, Button::Ok, t); calm();   // a step's toast comes and goes: the header is still there
                CHECK_EQ(ui.charger_test_stage(), 7);
                for (int i = 0; i < 60; ++i) ui.tick(t += 100);
                calm();
                y = 2;
                while (y < 240 && PANEL[y * LCD_WIDTH + 1] != kFocus) ++y;
                CHECK_EQ(y, 2 + h + 1);
            }
            const int cnt = ui.list_state().count;
            if (cnt > ui.list_state().visible) {
                move(ui, 8, t); calm();
                std::snprintf(name, sizeof name, "fam_rot%u_line%d_scrolled", unsigned(rot), k);
                dump_screen(name);
            }
            press(ui, Button::Back, t); calm();
            CHECK_EQ(ui.charger_test_stage(), 6);
            CHECK_EQ(int(ui.charger_test_cursor()), k);   // Back lands on the row it left
        }
    }
}
// A line with more steps than the room under its grid header (a PPS range with its deep sweep): the page scrolls its list
// under the fixed header, at the four rotations; the header stays and the list's last step is reachable.
static void test_a_long_family_list_scrolls_under_its_header() {
    family_offer();
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const auto calm = [&] {
        for (int i = 0; i < 80 && ui.painting(); ++i) ui.tick(t += 20);
        CHECK_EQ(ui.painting(), false);
    };
    ui.tick(t += 200); ui.tick(t += 200); calm();
    const int lines = ui.list_state().count;
    // The longest family page of the run.
    int best = -1, best_count = 0;
    for (int k = 0; k < lines; ++k) {
        top(ui, t); move(ui, unsigned(k), t); calm();
        press(ui, Button::Ok, t); calm();
        if (ui.charger_test_stage() == 7 && ui.list_state().count > best_count) { best_count = ui.list_state().count; best = k; }
        press(ui, Button::Back, t); calm();   // (a spec line opens its own detail, not a step list)
    }
    CHECK_EQ(best_count > 6, true);   // a header of one grid line leaves the list room for six rows
    if (best < 0) return;
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        ui.set_rotation(rot, t); calm();
        top(ui, t); move(ui, unsigned(best), t); calm();
        press(ui, Button::Ok, t); calm();
        CHECK_EQ(ui.charger_test_stage(), 7);
        char name[64];
        std::snprintf(name, sizeof name, "fam_long_rot%u", unsigned(rot));
        dump_screen(name);
        if (rot == 0) {   // a turn of the device on the page and back: the header is laid out again, the list under it where it was
            const int y0 = family_list_top();
            ui.set_rotation(1, t); calm();
            ui.set_rotation(0, t); calm();
            CHECK_EQ(family_list_top(), y0);
            CHECK_EQ(ui.charger_test_stage(), 7);
        }
        move(ui, unsigned(best_count - 1), t); calm();   // the last step: the window scrolled, the header did not
        CHECK_EQ(ui.list_state().count > ui.list_state().visible, true);
        CHECK_EQ(ui.list_state().offset > 0, true);
        std::snprintf(name, sizeof name, "fam_long_rot%u_scrolled", unsigned(rot));
        dump_screen(name);
        press(ui, Button::Back, t); calm();
        CHECK_EQ(ui.charger_test_stage(), 6);
    }
}
// The Deep-only checks reach the journal's meta record, the switching one too (it ends after the last phase marker).
// v 0: every identity gets the 5A PPS range (two amber Cable cells); v 1: a 3A PPS range, so the offers follow the cable (normal).
static void test_deep_checks_reach_the_journal_meta(int v = 0) {
    six_pdo_fixture(); g_stub.fc_lines = int(fastcharge::Protocol::Apple24);
    if (v == 1) g_stub.caps.pdos[5] = pd::decode_pdo(0xc0000000 | (110u << 17) | (33u << 8) | 60);
    static constexpr uint8_t kPdQc2[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::Qc2)};
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdQc2), true);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 1800000 && ui.charger_test_busy(); t += 100) {
        const auto& r = ui.charger_test_results();
        g_stub.pm.vbus_mv = !r.steps().empty() && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                            (r.state() == ct::State::Requesting || r.state() == ct::State::Holding) ? int(r.steps()[r.index()].mv)
                          : r.state() == ct::State::Detach ? 0 : 5000;
        ui.tick(t);
    }
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    const auto& d = ui.charger_test_results().evidence().deep;
    std::printf("[deep-meta] divider %u switching %u, meta %u %u, %u metas\n", unsigned(d.divider), unsigned(d.switching),
                unsigned(g_stub.journal_meta.deep.divider), unsigned(g_stub.journal_meta.deep.switching), unsigned(g_stub.journal_metas));
    CHECK_EQ(ui.charger_test_busy(), false);
    if constexpr (ct::kDividerCheck) CHECK_EQ(int(d.divider), int(ct::Divider::Apple24));
    if constexpr (ct::kSwitchCheck) CHECK_EQ(d.switching != ct::Switching::NotRun, true);
    if constexpr (ct::kSwitchCheck) if (d.switching == ct::Switching::Back) CHECK_EQ(int(d.sw_unit), 1 + int(ct::Unit::Qc2));
    std::printf("[deep-meta] cable reads %u %u %u, top %u %u %u mA\n", unsigned(d.cable[0].st), unsigned(d.cable[1].st), unsigned(d.cable[2].st),
                d.cable[0].top_50ma * 50u, d.cable[1].top_50ma * 50u, d.cable[2].top_50ma * 50u);
    if constexpr (ct::kCableCheck) for (const auto& c : d.cable) CHECK_EQ(int(c.st), int(ct::CableSkip::Ran));   // through the session's arming
    CHECK_COND(g_stub.journal_meta.deep == d);
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
    if (v == 0) dump_screen("deep_results");   // K2_DUMP: the Results with the Cable, D+/D-, Switch rows
    for (int i = 0; i < 12; i++) { press(ui, Button::Plus, t += 200); ui.tick(t += 100); }   // the grid's bottom
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
    dump_screen(v ? "deep_results_end_ok" : "deep_results_end");
    // Up from the end to the Cable row (the "Skipped" lines sit below the notes): its OK reads the cable in words, as a toast
    for (int up = 0; up < 24; ++up) {
        press(ui, Button::Ok, t += 200);
        for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 20);
        if (ui.charger_test_stage() == 6 && !toast_says(ui).empty()) break;
        if (ui.charger_test_stage() == 7) press(ui, Button::Back, t += 200);
        press(ui, Button::Minus, t += 200); ui.tick(t += 100);
    }
    if constexpr (ct::kCableCheck) CHECK_STR(std::string(toast_says(ui)).c_str(), v ? "Same offer on every cable" : "Over 3A w/o e-marker");
    dump_screen(v ? "deep_results_cable_toast_ok" : "deep_results_cable_toast");
    g_stub.fc_lines = -1;
}
// A finished PPS or AVS level row given a caution reason is a caution on its range chip, never a chip of its own and never red: the family
// count, the focused row's note and the Detail footer carry the words. `label` picks the range family, `algo` the row the reason is set on; the
// Steps page is dumped in all four rotations (every cut fails the run), K2_DUMP names <tag>_steps[_rot<r>] / <tag>_toast.
static void caution_scene(const char* label, ct::Algorithm algo, ct::Reason reason, uint16_t detail, const char* tag, const char* footer_words) {
    if (algo == ct::Algorithm::SprAvs) family_offer(); else six_pdo_fixture();   // the six-PDO fixture has a PPS range only
    g_stub.vbus_ceiling_mv = 36000;
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const auto calm = [&] {
        for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
        CHECK_EQ(ui.painting(), false);
    };
    const auto all_rotations = [&](const char* scene) {
        char name[48];
        dump_screen(scene);
        for (const uint8_t rot : {1, 2, 3}) {
            ui.set_rotation(rot, t); calm();
            std::snprintf(name, sizeof name, "%s_rot%u", scene, unsigned(rot));
            dump_screen(name);
        }
        ui.set_rotation(0, t); calm();
    };
    ui.tick(t += 200); ui.tick(t += 200);
    calm();
    const auto& r = ui.charger_test_results();
    unsigned before = 0;
    for (const auto& s : r.steps()) before += result_layout::caution(s, r.sweep_view());
    ct::Step* row = nullptr;
    for (size_t i = 0; i < r.steps().size() && !row; ++i) {
        auto& s = const_cast<ct::Step&>(r.steps()[i]);
        if (s.group == ct::Group::Pd && s.algorithm == algo && !ct::is_sweep(s) && s.verdict == ct::Verdict::Pass &&
            !result_layout::caution(s, r.sweep_view()))
            row = &s;
    }
    CHECK_EQ(row != nullptr, true);
    if (!row) return;
    row->reason = reason; row->detail = detail;
    unsigned after = 0;
    for (const auto& s : r.steps()) after += result_layout::caution(s, r.sweep_view());
    CHECK_EQ(after, before + 1);
    CHECK_EQ(int(row->verdict), int(ct::Verdict::Pass));   // a caution, the levels passed
    top(ui, t); calm();
    press(ui, Button::Ok); ui.tick(t += 100); calm();   // into a row and back: the Results grid is built again from the marked run
    press(ui, Button::Back); ui.tick(t += 100); calm();
    CHECK_EQ(ui.charger_test_stage(), 6);
    top(ui, t); calm();
    char scene[40];
    const auto fam = pick_family(ui, label);
    CHECK_EQ(fam.line >= 0, true);
    if (fam.line < 0) return;
    CHECK_EQ(fam.tally.caution >= 1, true);
    CHECK_EQ(fam.first_caution >= 0, true);
    for (int k = 0; k < fam.line; ++k) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }
    std::snprintf(scene, sizeof scene, "%s_results", tag);
    all_rotations(scene);   // the amber range chip on the Results grid, its line focused
    press(ui, Button::Ok); ui.tick(t += 100); calm();
    CHECK_EQ(ui.charger_test_stage(), 7);
    top(ui, t); calm();
    for (int k = 0; k < fam.first_caution; ++k) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }   // the focused row opens its note
    std::snprintf(scene, sizeof scene, "%s_steps", tag);
    all_rotations(scene);
    CHECK_EQ(ok_toast(ui, t).find(footer_words) != std::string::npos, true);   // the step's toast carries the words
    CHECK_EQ(ui.charger_test_stage(), 7);
    calm();
    std::snprintf(scene, sizeof scene, "%s_toast", tag);
    dump_screen(scene);
}
// A step walk the source answered at a coarse quantum (a bank landing 100 mV for a +20 mV ask) is a caution on its range chip, never a
// chip of its own and never red: the footer and the Detail footer carry "steps 100mV, not 20mV". An AVS row steps 100 mV, so 200 mV misses.
static void test_a_step_walk_miss_reads_as_a_caution() {
    caution_scene("PPS", ct::Algorithm::Pps, ct::Reason::StepResolution, 100, "walk", "steps 100mV, not 20mV");
    caution_scene("AVS", ct::Algorithm::SprAvs, ct::Reason::StepResolution, 200, "avs_walk", "steps 200mV, not 100mV");
}
// A Deep transition check that found a spec limit broken (Reason::ProgCheck, flag bits in detail) is a caution on a finished PPS or AVS
// level row: the family count, the focused row's note ("Caution: overshoot +1") and the step's toast say it; never red, never a chip.
static void test_a_transition_flag_reads_as_a_caution() {
    caution_scene("PPS", ct::Algorithm::Pps, ct::Reason::ProgCheck, 3, "prog", "overshoot +1");   // overshoot + slow rise
    caution_scene("AVS", ct::Algorithm::SprAvs, ct::Reason::ProgCheck, 3, "avs_prog", "overshoot +1");
}
// Every Steps row reads as a whole step label (step_label::label), never cut with dots: the ink of each visible row's text
// cell is compared with the ink of every label of the run, and some label must match. The cut would end in "...". The same scan
// found two repaint bugs in a list that scrolls under a fixed highlight or over a longer verdict (stale cells of the row before).
// Review and the setup lists stop at their ends, so Up dims on the first row and Dn on the last: Review (Tests .. START), Tests
// (the presets .. Custom...) and Custom (the families .. Done).
static void test_setup_lists_dim_at_ends() {
    fixture(); stub_cards_reset();   // no saved card: START is Review's last row
    Ui ui;
    open(ui);
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    const auto ends = [&](int last) {
        top(ui);
        CHECK_EQ(dim(Button::Minus), true); CHECK_EQ(dim(Button::Plus), false);
        move(ui, unsigned(last));
        CHECK_EQ(ui.charger_test_cursor(), last);
        CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
        press(ui, Button::Plus);                                  // dimmed: it moves nothing
        CHECK_EQ(ui.charger_test_cursor(), last);
    };
    ends(kStartRow);
    tests(ui);
    ends(kCustomRow);
    custom(ui);
    top(ui);
    CHECK_EQ(dim(Button::Minus), true); CHECK_EQ(dim(Button::Plus), false);
    move(ui, kFamDone);
    CHECK_EQ(ui.charger_test_cursor(), kFamDone);
    CHECK_EQ(dim(Button::Minus), false); CHECK_EQ(dim(Button::Plus), true);
}

static void test_steps_rows_show_whole_labels() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    const auto steps = ui.charger_test_results().steps();
    unsigned rows_checked = 0, ramps = 0, failed_rows = 0;
    int list_y = kit::kBodyY;   // the first list row's top: under the picked row's grid header
    // The Steps rows are kit rows: a Verdict marker, the label at x28 (16 px, up to the voltage tail), the measured voltage right
    // aligned at x214. A row is a whole label when some step of the run (label + its own voltage tail) reproduces its ink.
    const auto check_window = [&] {
        const int offset = ui.list_state().offset, shown = ui.list_state().visible;
        // the focused row opens only when it has a note: a plain pass has none
        const int fi = ui.charger_test_step_index(int(ui.charger_test_cursor()));
        const auto sv = ui.charger_test_results().sweep_view();
        const bool plain = fi >= 0 && steps[size_t(fi)].verdict == ct::Verdict::Pass && !result_layout::caution(steps[size_t(fi)], sv) &&
                           !result_layout::noted(steps[size_t(fi)]) && !result_layout::never_offered(steps[size_t(fi)]) &&
                           !result_layout::deviates(steps[size_t(fi)], sv);
        const int open = plain ? -1 : int(ui.charger_test_cursor()) - offset;
        const int w = kit::kTailX - 40 - 8 - kit::kTextX;   // the room of a 5-character voltage tail ("20.1V")
        for (int slot = 0; slot < shown && offset + slot < ui.list_state().count; ++slot) {
            const int y = wizard_text_y(slot, open, list_y);
            if (ui.context().toast.active(t) &&
                y + kSmall.height > kFooterY - kToastH - kToastMarginBottom) continue;
            const uint16_t bg = PANEL[y * LCD_WIDTH + kit::kMarkX + kit::kMarkSize + 2];   // clear of the marker and the text
            std::vector<uint8_t> seen;
            for (int yy = y; yy < y + kSmall.height; ++yy)
                for (int x = kit::kTextX; x < kit::kTextX + w; ++x) seen.push_back(PANEL[yy * LCD_WIDTH + x] != bg);
            if (std::count(seen.begin(), seen.end(), 1) == 0) continue;   // a blank row below the last step
            const OverlapProbe probe;   // draws each label to compare: invisible to the overlap guard
            std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> keep;
            std::copy_n(g_panel, keep.size(), keep.begin());
            bool matched = false;
            for (size_t i = 0; i < steps.size() && !matched; ++i) {
                const auto text = step_label::label(steps[i], i ? &steps[i - 1] : nullptr);
                char fitted[kFitBuf];
                const auto shown = fit_text(kSmall, text.view(), w, fitted);   // the kind word is row text (no badge, 2026-12-04)
                gfx_fill(kContent0, kit::kTextX, y, w, kSmall.height, bg);
                gfx_text(kContent0, kSmall, kit::kTextX, y, shown, kText, bg);
                std::vector<uint8_t> want;
                for (int yy = y; yy < y + kSmall.height; ++yy)
                    for (int x = kit::kTextX; x < kit::kTextX + w; ++x) want.push_back(PANEL[yy * LCD_WIDTH + x] != bg);
                matched = want == seen;
                if (matched && text.view().find("\xE2\x86\x92") != std::string_view::npos) ++ramps;
                if (matched && steps[i].verdict == ct::Verdict::Fail) ++failed_rows;
            }
            std::copy(keep.begin(), keep.end(), g_panel);
            CHECK_EQ(matched, true);
            ++rows_checked;
        }
    };
    for (unsigned k = 0; k < 10; ++k) {
        ui.tick(t); t += 200;
        top(ui, t); move(ui, k, t); press(ui, Button::Ok, t);
        if (ui.charger_test_stage() != 7) { CHECK_EQ(ui.charger_test_stage(), 6); continue; }
        ui.tick(t); t += 200; settle(ui, t);
        list_y = family_list_top();   // the cursor is on the first row
        for (int window = 0; window < 4; ++window) {   // the list scrolls a window at a time
            check_window();
            move(ui, 6, t);   // six presses with no tick between: the paints they cut must not leave a note band (ListView)
            for (int i = 0; i < 4; ++i) { ui.tick(t); t += 200; }
            settle(ui, t);
        }
        press(ui, Button::Back, t);
        CHECK_EQ(ui.charger_test_stage(), 6);
    }
    CHECK_EQ(rows_checked > 20, true);   // the scan really met step rows
    CHECK_EQ(ramps > 0, true);           // and the long "from→to" kind
    CHECK_EQ(failed_rows > 0, true);     // and failed rows (one-cell verdict) among them
    // The content surface is at least the 224 x 224 the rows are laid out on at every rotation: the 19 label cells never get less.
    for (uint8_t r = 0; r < rotations(); ++r) {
        const Rect box = compute_layout(orientation_for(r).edge, kSlotCenters, kSlotLens, kPanelThickness).content;
        CHECK_EQ(box.w >= 224, true);
        CHECK_EQ(box.h >= 224, true);
    }
}
// The step-label gallery at the four rotations: a Running screen and the Steps list of a source that offers fixed 5/9/15/20 V,
// two PPS ranges, SPR AVS and EPR fixed 28 V. K2_DUMP=dir host-build/test_ui_charger_test writes dir/k2_labels_rot<r>_<scene>.panel,
// then `tools/panel2png.py dir out <names>` makes the PNGs. Without K2_DUMP it only checks that
// the scenes are reachable.
static void dump_panel(const char* name) {
    const char* dir = std::getenv("K2_DUMP");
    if (!dir) return;
    const std::string path = std::string(dir) + "/k2_" + name + ".panel";   // any K2_DUMP length: a cut name would overwrite another panel
    if (FILE* f = std::fopen(path.c_str(), "wb")) { std::fwrite(g_panel, 2, size_t(LCD_WIDTH) * LCD_HEIGHT, f); std::fclose(f); }
}
static void test_step_label_gallery() {
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4};
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture();
        g_stub.caps.num_pdos = 8; g_stub.caps.epr = true;
        for (unsigned i = 0; i < 8; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
        Ui ui;
        open(ui); ui.set_rotation(rot, 1100);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);   // "PD only": the PD fixed / PPS / Xiaomi rows
        CHECK_EQ(ui.charger_test_stage(), 4);
        char name[48];
        const auto shot = [&](const char* scene, uint32_t& at, bool whole = true) {
            ui.tick(at);
            for (int i = 0; whole && i < 60 && ui.painting(); ++i) ui.tick(at += 20);   // a settled frame, as the screen shows it
            std::snprintf(name, sizeof name, "labels_rot%u_%s", unsigned(rot), scene);
            dump_panel(name);
        };
        {   // Review, whole (a stage change paints over several ticks): the README's ct-review.png at rotation 3
            uint32_t at = 1100;
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(at += 20);
            shot("review", at);
            press(ui, Button::Minus, at += 20);   // the cursor on Level: the focus look (README / review renders)
            for (int i = 0; i < 20 && ui.painting(); ++i) ui.tick(at += 20);
            shot("review_level", at);
            press(ui, Button::Plus, at += 20);    // back on START
            for (int i = 0; i < 20 && ui.painting(); ++i) ui.tick(at += 20);
        }
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        int avs_ticks = 0;
        // Running: stop with some rows done above the one being negotiated (give the budgeted painter a few ticks into SprAvs).
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            const auto& steps = ui.charger_test_results().steps();
            if (ui.charger_test_stage() == 5 && steps.size() > 12 &&
                std::any_of(steps.begin(), steps.end(), [](const ct::Step& s) {
                    return s.algorithm == ct::Algorithm::SprAvs && s.verdict == ct::Verdict::Running;
                }) && ++avs_ticks >= 8) break;
        }
        CHECK_EQ(ui.charger_test_stage(), 5);
        shot("running", t, false);   // mid-run: the painter is never waited for
        {   // the Step row ("[AVS] 12V") and the unit's range cells wear the kit kind badge: two AVS and two PPS badges
            int avs = 0, pps = 0;
            for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) avs += g_panel[i] == k2::kit::kKindFill[3], pps += g_panel[i] == k2::kit::kKindFill[2];
            const int full = k2::kit::kBadgeW * k2::kit::kBadgeH;
            CHECK_EQ(avs > full && avs <= 2 * full && pps > full && pps <= 2 * full, true);
        }
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        ui.tick(t); t += 200; ui.tick(t); t += 200;
        shot("results", t);
        for (unsigned k = 0; k < 10; ++k) {   // the unit lines: show the first PD line's Steps, then a scrolled window
            top(ui, t); move(ui, k, t); press(ui, Button::Ok, t);
            if (ui.charger_test_stage() != 7) { CHECK_EQ(ui.charger_test_stage(), 6); continue; }
            ui.tick(t); t += 200;
            const auto& steps = ui.charger_test_results().steps();
            if (steps.size() < 12 || steps[0].group != ct::Group::Pd) { press(ui, Button::Back, t); continue; }
            shot("steps", t);
            move(ui, 6, t); ui.tick(t); t += 200; shot("steps_scrolled", t);
            move(ui, 6, t); ui.tick(t); t += 200; shot("steps_scrolled2", t);
            press(ui, Button::Ok, t); ui.tick(t); t += 20; shot("toast", t);
            break;
        }
    }
    {   // The same offer at Light: the Results grid with the Advertised / Detected cells (Verdict::Noted), rotation 3
        fixture();
        g_stub.caps.num_pdos = 8; g_stub.caps.epr = true;
        for (unsigned i = 0; i < 8; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
        Ui ui;
        open(ui); ui.set_rotation(3, 1100);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
        dump_panel("labels_rot3_results_light");
        // A grid row's footer counts the listing apart from the results; a listed range reads "advertised" in the Ok
        // tone (the source has it, nothing was asked), never a shortfall in amber.
        CHECK_EQ(view_says(ui, ""), true);   // the cursor raises no summary (user, 2026-11-29)
        ui.set_rotation(3, t); top(ui, t); settle(ui, t); press(ui, Button::Ok, t);   // the PD line's Steps, then its third row (top-down order: 20 V, 15 V, 9 V: Advertised)
        if (ui.charger_test_stage() == 7) {
            for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
            dump_panel("labels_rot3_steps_light");
            ui.set_rotation(0, t); top(ui, t); settle(ui, t);
            const int list_y = family_list_top();   // under the PD row's own grid header
            move(ui, 2, t); settle(ui, t);
            check_row_note(2, "Listed", list_y);   // the focused note: the band word, no "PDO #n", no skip cause
            ui.set_rotation(3, t); settle(ui, t); press(ui, Button::Ok, t);
            CHECK_EQ(ui.charger_test_stage(), 7);   // the step's toast, no Detail page
            ui.tick(t += 20);
            dump_panel("labels_rot3_toast_light");
        }
        for (const auto& s : ui.charger_test_results().steps())   // a Light run asks for nothing above 5 V
            CHECK_EQ(s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail ? s.mv <= 5000u : true, true);
    }
}
// The Results grid's PD block for three sources (a bank-like one, an EPR one with AVS, a PD 2.0 fixed-only one) at rotations 0 and 3:
// the first window, the last window and the block's Steps page. K2_DUMP=dir writes dir/k2_pdb_<source>_rot<r>_<scene>.panel
// (tools/panel2png.py makes the PNGs); without K2_DUMP it only walks the scenes.
static void test_pd_block_scenes() {
    // ver: the PD version the Results headline leads with (a PPS offer is 3.0, the EPR table 3.1, an SPR AVS APDO 3.2, a 2.0 header 2.0)
    struct Source { const char* name; uint8_t rev; bool epr; unsigned ceil_mv; std::initializer_list<uint32_t> pdos; const char* ver; };
    const Source sources[] = {
        {"bank", 2, false, 0, {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC0DC3264, 0xC1903228}, "PD3.0"},
        {"epr", 2, true, 0, {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C}, "PD3.2"},
        {"eprok", 2, true, 36000, {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C}, "PD3.2"},   // a 5 A EPR cable and a monitor that reaches 28 V: the EPR level and the EPR AVS range run
        {"epr31", 2, true, 0, {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0x0008C1F4, 0xD230968C}, "PD3.1"},   // EPR and PPS, no SPR AVS: 3.1
        {"pd2", 1, false, 0, {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4}, "PD2.0"},
    };
    for (const Source& s : sources) for (uint8_t rot : {uint8_t(0), uint8_t(3)}) {
        fixture();
        g_stub.caps.spec_rev = s.rev; g_stub.caps.epr = s.epr;
        if (s.ceil_mv) { g_stub.vbus_ceiling_mv = s.ceil_mv; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true}; }
        g_stub.caps.num_pdos = uint8_t(s.pdos.size());
        unsigned i = 0;
        for (uint32_t w : s.pdos) g_stub.caps.pdos[i++] = pd::decode_pdo(w);
        Ui ui;
        open(ui); ui.set_rotation(rot, 1100);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        for (int k = 0; k < 60 && ui.painting(); ++k) ui.tick(t += 20);
        char name[64];
        const auto shot = [&](const char* scene) {
            for (int k = 0; k < 60 && ui.painting(); ++k) ui.tick(t += 20);
            std::snprintf(name, sizeof name, "pdb_%s_rot%u_%s", s.name, unsigned(rot), scene);
            dump_panel(name);
        };
        top(ui, t); shot("top");
        if (rot == 0) {   // the headline leads with the version, then as many modes as fit (the trailing ones go first)
            std::array<result_layout::SummaryLine, 3> lines;
            const size_t n = result_layout::summarize(ui.charger_test_results().steps(), lines);
            std::string want = s.ver;
            for (size_t i = 0; i < n && want.size() + 2 + std::strlen(lines[i].text) <= 26; ++i) want += std::string("  ") + lines[i].text;
            CHECK_EQ(want.size() > std::strlen(s.ver), true);
            check_text_at(kSmall, k2::runlay::kResBestY, best_shown(want), kText, kBg, 6);
        }
        move(ui, 40, t); shot("end");
        top(ui, t); settle(ui, t);
        for (unsigned k = 0; k < 10; ++k) {   // the first PD row's Steps page
            top(ui, t); move(ui, k, t); press(ui, Button::Ok, t);
            if (ui.charger_test_stage() != 7) { CHECK_EQ(ui.charger_test_stage(), 6); continue; }
            const auto& steps = ui.charger_test_results().steps();
            if (steps.empty() || steps[0].group != ct::Group::Pd) { press(ui, Button::Back, t); continue; }
            shot("steps");
            unsigned at = 0;   // the EPR entry of the line's list: where the reason for a skipped or refused level reads
            for (int r = 0, j; (j = ui.charger_test_step_index(r)) >= 0; ++r)
                if (steps[size_t(j)].algorithm == ct::Algorithm::Epr) { at = unsigned(r); break; }
            if (at) {
                top(ui, t); move(ui, at, t); shot("eprstep");
                press(ui, Button::Ok, t);
                CHECK_EQ(ui.charger_test_stage(), 7);   // the reason reads in the step's toast
                shot("eprtoast");
            }
            break;
        }
        for (int k = 0; k < 3 && ui.charger_test_stage() > 6; ++k) press(ui, Button::Back, t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        top(ui, t); settle(ui, t);   // the cursor on a label-less line of the block
        for (unsigned k = 1; k < 4; ++k) { top(ui, t); move(ui, k, t); shot(k == 1 ? "cont1" : k == 2 ? "cont2" : "cont3"); }
    }
}
// Over a default run (every unit planned, the silent ones folded into "No reply" / "Skipped"), every plan step sits on the Steps page of
// at least one Results line: a folded row opens all its units (the VOOC family's three, folded as one word), never a part of them.
static void test_every_step_is_on_some_results_line() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    const auto steps = ui.charger_test_results().steps();
    std::vector<unsigned> seen(steps.size(), 0);
    bool vooc_planned = false;
    for (const auto& s : steps) vooc_planned |= s.algorithm == A::SuperVooc;
    CHECK_EQ(vooc_planned, true);   // the default plan runs the VOOC family, or the fold check below proves nothing
    int prev = -1;
    for (unsigned k = 0; k < 40; ++k) {
        top(ui, t); move(ui, k, t); settle(ui, t);
        if (int(ui.charger_test_cursor()) == prev) break;   // past the last row
        prev = int(ui.charger_test_cursor());
        press(ui, Button::Ok, t); settle(ui, t);
        if (ui.charger_test_stage() != 7) continue;
        std::vector<size_t> listed;
        for (int r = 0; r < int(ct::kMaxSteps); ++r) {
            const int i = ui.charger_test_step_index(r);
            if (i < 0) break;
            listed.push_back(size_t(i));
        }
        if (listed.size() < steps.size()) for (size_t i : listed) ++seen[i];   // a fact row opens every step: it proves nothing
        press(ui, Button::Back, t); settle(ui, t);
    }
    for (size_t i = 0; i < steps.size(); ++i) {
        if (!seen[i]) std::fprintf(stderr, "  step %zu (algorithm %u) on no line\n", i, unsigned(steps[i].algorithm));
        CHECK_EQ(seen[i] > 0, true);
    }
}
// One rule for every deep sweep (user 2026-12-08): no Sweep rows, the range chips of one kind share a line, and a line whose APDOs
// swept wears the "S" after its kind badge in the worst sweep tone. Deep "PD only" runs of an FH22-like source (2 PPS + EPR AVS + EPR
// 28 V), a PPS-only source with three APDOs (the PPS line wraps), an AVS-only one, then the FH22 run with every sweep skipped and
// with one failed, in all four rotations (a cut fails the run). K2_DUMP: grid_<tag>_rot<r>, grid_<tag>_rot<r>_pps (the PPS line's Steps).
static void test_grid_one_line_per_kind_renders() {
    struct Scene { const char* tag; std::vector<uint32_t> offer; bool epr; unsigned pps_apdos, avs_apdos; };
    const Scene scenes[] = {
        {"fh22", {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC3264, 0xC1A43264, 0x0008C1F4, 0xD230968C}, true, 2, 1},
        {"pps3", {0x0001912C, 0x0002D12C, 0x0004B12C, 0x00064145, 0xC0DC2164, 0xC140215F, 0xC1A4215F}, false, 3, 0},
        {"avs", {0x0001912C, 0x0002D12C, 0x0004B12C, 0x0006412C, 0xE004B12C}, false, 0, 1},
    };
    for (const Scene& sc : scenes) for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture();
        g_stub.caps.spec_rev = 2; g_stub.caps.epr = sc.epr;
        g_stub.vbus_ceiling_mv = 36000;
        if (sc.epr) g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
        g_stub.caps.num_pdos = uint8_t(sc.offer.size());
        for (size_t i = 0; i < sc.offer.size(); ++i) g_stub.caps.pdos[i] = pd::decode_pdo(sc.offer[i]);
        Ui ui;
        open(ui); ui.set_rotation(rot, 1100);
        ui.charger_test_set_level(uint8_t(ct::Level::Deep));
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        bool ran_epr = false;   // Running while an EPR level is up: the unit's lines in the right column, EPR on its own
        for (; t <= 1800000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            const auto& rr = ui.charger_test_results();
            if (ran_epr || rr.steps().empty() || (rr.state() != ct::State::Holding && rr.state() != ct::State::Requesting)) continue;   // a flat row closes without a hold
            if (rr.steps()[std::min(rr.index(), rr.steps().size() - 1)].mv <= 20000 || !(ct::kPdFixedAlgorithms >> unsigned(rr.steps()[std::min(rr.index(), rr.steps().size() - 1)].algorithm) & 1)) continue;
            ran_epr = true;
            char nm[48]; std::snprintf(nm, sizeof nm, "grid_%s_rot%u_running_epr", sc.tag, unsigned(rot));
            dump_panel(nm);
        }
        CHECK_EQ(ran_epr, sc.epr);
        CHECK_EQ(ui.charger_test_stage(), 6);
        const auto& r = ui.charger_test_results();
        unsigned sweeps = 0;
        for (const auto& s : r.steps()) sweeps += ct::is_pd_sweep(s);
        CHECK_EQ(sweeps, 0u);   // no PD sweep: PD Spec runs them (user 2026-12-19)
        // the grid's PD lines: one per kind word (the three 3.3 V PPS ranges wrap onto a second PPS line), no Sweep row
        static result_layout::CompactGrid g;
        g = result_layout::CompactGrid{};
        std::array<result_layout::CompactLine, result_layout::kMaxLines> lines{};
        const size_t n = result_layout::build_compact(g, result_layout::kGridMetrics, lines, r.steps(), {}, r.sweep_view());
        unsigned pps_lines = 0, avs_lines = 0, marked = 0, epr_lines = 0;
        for (size_t k = 0; k < n; ++k) {
            char dec[32];
            CHECK_EQ(strpack::unpack(result_layout::row_label(g, lines[k].row()), dec) == "Sweep", false);
            if (g.rows[lines[k].row()].kind != result_layout::CompactKind::Pd) continue;
            result_layout::RowTokens rt; result_layout::row_tokens(g, lines[k].row(), r.steps(), r.sweep_view(), rt);
            const auto& tk = rt.toks[lines[k].first()];
            epr_lines += tk.epr;
            pps_lines += tk.kind == result_layout::kKindPps;
            avs_lines += tk.kind && tk.kind != result_layout::kKindPps;
            result_layout::Tone mt{};
            marked += result_layout::line_sweep(rt, lines[k], mt);
        }
        CHECK_EQ(pps_lines, sc.pps_apdos > 2 ? 2u : sc.pps_apdos ? 1u : 0u);
        CHECK_EQ(avs_lines, sc.avs_apdos ? 1u : 0u);
        CHECK_EQ(marked, 0u);   // no +S mark without a sweep (old cards keep theirs: test_result_layout)
        CHECK_EQ(epr_lines, sc.epr ? 1u : 0u);   // the EPR levels: a line of their own (user 2026-12-08), never on the PD line
        char name[64];
        const auto shot = [&](const char* suffix) {
            top(ui, t); settle(ui, t);
            std::snprintf(name, sizeof name, "grid_%s_rot%u%s", sc.tag, unsigned(rot), suffix);
            dump_panel(name);
        };
        shot("");
        if (rot == 0) {   // the PPS line (else the AVS one) opens both APDOs' steps with their sweeps
            for (unsigned k = 1; k < 6; ++k) {
                top(ui, t); move(ui, k, t); settle(ui, t);
                press(ui, Button::Ok, t); settle(ui, t);
                if (ui.charger_test_stage() != 7) continue;
                const std::string label = ui.charger_test_steps_label();
                if (label == "PPS" || label == "AVS" || label == "EPR AVS") {
                    std::snprintf(name, sizeof name, "grid_%s_rot0_steps_%s", sc.tag, label == "PPS" ? "pps" : "avs");
                    dump_panel(name);
                }
                press(ui, Button::Back, t); settle(ui, t);
            }
        }
        if (std::string(sc.tag) != "fh22") continue;
        // the same run with every sweep skipped (no mark), then with the 5-21V sweep failed (a red S on the PPS line)
        for (const int v : {0, 1}) {
            for (const auto& s0 : r.steps()) {
                auto& s = const_cast<ct::Step&>(s0);
                if (!ct::is_pd_sweep(s)) continue;
                if (v == 0) { s.verdict = ct::Verdict::Skip; s.reason = ct::Reason::Request; }
                else if (s.algorithm == A::Pps && s.pos == 6) { s.verdict = ct::Verdict::Fail; s.reason = ct::Reason::Timeout; }
                else if (s.verdict == ct::Verdict::Skip) { s.verdict = ct::Verdict::Pass; s.reason = ct::Reason::None; }
            }
            top(ui, t); settle(ui, t);
            press(ui, Button::Ok, t); settle(ui, t);   // into a row's Steps and back: the grid rebuilds from the steps
            press(ui, Button::Back, t); settle(ui, t);
            shot(v == 0 ? "_skipped" : "_failed");
        }
    }
}
// A line of the Results PD block opens the steps behind its own chips (user, 2026-11-27: "PPS 5-21V" listed every PD step): a range
// line its APDO's range steps and sweep parts, a fixed line exactly its levels. The block steps no chip stands for (a folded EPR level,
// a placeholder) sit on the "Skipped" row. Over a real run every PD step sits on exactly one line, and a line's footer reads the same
// on Results and on its Steps page, named by the line's kind. K2_DUMP writes the Steps page of each line kind and the Skipped row.
static void test_a_pd_line_opens_its_own_steps() {
    const uint32_t offer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    // 0: an EPR source on an EPR cable (every PD step has a chip), 1: SPR (the EPR / EPR AVS placeholders), 2: the EPR source on a
    // 20 V cable (the EPR levels skipped for the cable)
    for (const int mode : {0, 1, 2}) for (uint8_t rot = 0; rot < rotations(); ++rot) {
        const bool epr = mode != 1;
        const char* tag = mode == 0 ? "epr" : mode == 1 ? "spr" : "cable";
        fixture();
        g_stub.caps.spec_rev = 2; g_stub.caps.epr = epr;
        g_stub.vbus_ceiling_mv = 36000;   // a converter that follows every request: clean renders
        if (epr) g_stub.cable_limits = {.max_mv = static_cast<std::uint16_t>(mode == 2 ? 20000 : 50000), .max_ma = 5000, .observed = true};
        g_stub.caps.num_pdos = 9;
        for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(offer[i]);
        Ui ui;
        open(ui); ui.set_rotation(rot, 1100);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        const auto steps = ui.charger_test_results().steps();
        std::vector<int> owners(steps.size(), 0);
        unsigned pd_lines = 0, range_lines = 0, fixed_lines = 0, epr_lines = 0, skipped_rows = 0, none_rows = 0;
        unsigned dumped = 0;
        int prev = -1;
        for (unsigned k = 0; k < 40; ++k) {
            top(ui, t); move(ui, k, t); settle(ui, t);
            if (int(ui.charger_test_cursor()) == prev) break;   // past the last line
            prev = int(ui.charger_test_cursor());
            CHECK_EQ(view_says(ui, ""), true);   // the cursor raises no summary (user, 2026-11-29)
            press(ui, Button::Ok, t); settle(ui, t);
            if (ui.charger_test_stage() != 7) continue;
            std::vector<size_t> listed;
            for (int r = 0; r < int(ct::kMaxSteps); ++r) {
                const int i = ui.charger_test_step_index(r);
                if (i < 0) break;
                listed.push_back(size_t(i));
            }
            const bool none_row = !listed.empty() && std::all_of(listed.begin(), listed.end(), [&](size_t i) { return result_layout::never_offered(steps[i]); });
            const bool skipped_row = !none_row && !listed.empty() && std::all_of(listed.begin(), listed.end(), [&](size_t i) {
                return steps[i].verdict == ct::Verdict::Skip && !result_layout::advertised(steps[i]) && !steps[i].hunt; });
            if (none_row) {   // user, 2026-11-28: the PD placeholders of kinds never offered, dim, never Skipped
                ++none_rows;
                for (size_t i : listed) ++owners[i];
                if (!(dumped & 1u << 6)) {
                    dumped |= 1u << 6;
                    char name[64];
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_none", tag, unsigned(rot));
                    dump_panel(name);
                    CHECK_EQ(ok_toast(ui, t) == "Not offered by charger", true);   // its first step's toast
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_none_toast", tag, unsigned(rot));
                    dump_panel(name);
                    settle(ui, t);
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_none_results", tag, unsigned(rot));
                    press(ui, Button::Back, t); settle(ui, t);
                    dump_panel(name);
                    continue;
                }
                press(ui, Button::Back, t); settle(ui, t);
                continue;
            }
            if (skipped_row) {   // the folded row: the PD steps no chip stands for, each with its reason
                ++skipped_rows;
                for (size_t i : listed) {
                    CHECK_EQ(int(steps[i].verdict), int(ct::Verdict::Skip));
                    if (steps[i].group == ct::Group::Pd && !steps[i].hunt) ++owners[i];
                }
                if (!(dumped & 1u << 5)) {
                    dumped |= 1u << 5;
                    char name[64];
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_skipped", tag, unsigned(rot));
                    dump_panel(name);
                    if (!listed.empty()) {   // the first skipped step's toast: its reason
                        CHECK_EQ(ok_toast(ui, t).starts_with("Not run"), true);
                        std::snprintf(name, sizeof name, "pdline_%s_rot%u_skipped_toast", tag, unsigned(rot));
                        dump_panel(name);
                        settle(ui, t);
                    }
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_skipped_results", tag, unsigned(rot));
                    press(ui, Button::Back, t); settle(ui, t);
                    dump_panel(name);
                    continue;
                }
                press(ui, Button::Back, t); settle(ui, t);
                continue;
            }
            const bool pd = !listed.empty() && std::all_of(listed.begin(), listed.end(), [&](size_t i) {
                return steps[i].group == ct::Group::Pd && !steps[i].hunt; });
            if (pd) {
                ++pd_lines;
                for (size_t i : listed) ++owners[i];
                // a range line: the APDOs of one kind word (every PPS one, or SPR + EPR AVS), and all of each (range steps, sweep parts)
                int pos = -1; A alg = A::Count; bool fixed = false, mixed = false;
                uint32_t slots = 0;
                for (size_t i : listed) {
                    const A a = steps[i].algorithm;
                    if ((a == A::Pps || a == A::SprAvs || a == A::EprAvs) && steps[i].pdo) {
                        if (pos < 0) { pos = steps[i].pos; alg = a; }
                        mixed |= (a == A::Pps) != (alg == A::Pps);
                        slots |= 1u << (steps[i].pos & 31u);
                    } else fixed |= (ct::kPdFixedAlgorithms & ct::bit(a)) && steps[i].mv;
                }
                CHECK_EQ(mixed, false);
                if (pos >= 0) {
                    CHECK_EQ(fixed, false);   // a range line holds no fixed level
                    ++range_lines;
                    size_t whole = 0;
                    for (const auto& s : steps) whole += (slots >> (s.pos & 31u) & 1u) && s.pdo && !s.hunt && ct::group(s.algorithm) == ct::Group::Pd;
                    CHECK_EQ(listed.size(), whole);
                } else {
                    ++fixed_lines;
                    for (size_t i : listed)   // exactly its chips: a fixed level that has one, never a skipped EPR level or a placeholder
                        CHECK_EQ((ct::kPdFixedAlgorithms & ct::bit(steps[i].algorithm)) && steps[i].mv &&
                                 !(steps[i].algorithm == A::Epr && steps[i].verdict == ct::Verdict::Skip), true);
                }
                bool has_epr = false;
                for (size_t i : listed) has_epr |= steps[i].algorithm == A::Epr && steps[i].verdict != ct::Verdict::Skip;
                epr_lines += has_epr;
                // the renders: a PPS line, an AVS line, a fixed line and the EPR one
                const char* scene = pos >= 0 ? (alg == A::Pps ? "pps" : alg == A::SprAvs ? "avs" : "epravs") : has_epr ? "epr" : "fixed";
                const unsigned bit = 1u << (pos < 0 ? (has_epr ? 3 : 4) : alg == A::Pps ? 0 : alg == A::SprAvs ? 1 : 2);
                if (!(dumped & bit)) {
                    dumped |= bit;
                    char name[64];
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_%s", tag, unsigned(rot), scene);
                    dump_panel(name);
                    std::snprintf(name, sizeof name, "pdline_%s_rot%u_%s_results", tag, unsigned(rot), scene);
                    press(ui, Button::Back, t); settle(ui, t);
                    dump_panel(name);
                    continue;
                }
            }
            press(ui, Button::Back, t); settle(ui, t);
            CHECK_EQ(ui.charger_test_stage(), 6);
        }
        CHECK_EQ(pd_lines >= 3u, true);
        CHECK_EQ(range_lines >= 2u, true);   // the PPS line (both APDOs) and the AVS line (SPR, and EPR with the EPR cable)
        CHECK_EQ(fixed_lines >= 1u, true);
        CHECK_EQ(epr_lines, mode == 0 ? 1u : 0u);
        CHECK_EQ(skipped_rows, mode == 2 ? 2u : 0u);   // the EPR levels over the cable: the PD block's row and its "Skipped" line
        CHECK_EQ(none_rows, mode == 1 ? 1u : 0u);      // the placeholders of kinds an SPR source never offered
        size_t pd_steps = 0, once = 0;
        for (size_t i = 0; i < steps.size(); ++i) {
            if (steps[i].group != ct::Group::Pd || steps[i].hunt) continue;
            ++pd_steps;
            once += owners[i] == 1;
        }
        CHECK_EQ(once, pd_steps);   // every PD step on exactly one line
    }
}
// An answer under what the offer proves (Revision 3.1 beside an SPR AVS APDO, which is 3.2): the headline leads with the offer's version
// marked "PD3.2*"; an equal answer shows the answer, unmarked (the remote's results keep both versions). K2_DUMP writes
// dir/k2_pdv_<case>_rot<r>_results.panel.
static void test_pd_version_answer_against_the_offer() {
    struct Case { const char* name; uint8_t major, minor; const char* head; };
    const Case cases[] = {
        {"under", 3, 1, "PD3.2*"},
        {"equal", 3, 2, "PD3.2"},
        {"below31", 3, 0, "PD3.2*"},
    };
    for (const Case& c : cases) for (uint8_t rot : {uint8_t(0), uint8_t(3)}) {
        fixture();
        g_stub.caps.spec_rev = 2;
        constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xE004B000};
        g_stub.caps.num_pdos = 6;
        for (unsigned i = 0; i < 6; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
        g_stub.source_revision = {true, c.major, c.minor, 1, 0};
        Ui ui;
        open(ui); ui.set_rotation(rot, 1100);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        for (int k = 0; k < 60 && ui.painting(); ++k) ui.tick(t += 20);
        top(ui, t); settle(ui, t);
        char name[64];
        std::snprintf(name, sizeof name, "pdv_%s_rot%u_results", c.name, unsigned(rot)); dump_panel(name);
        if (rot == 0) {
            std::array<result_layout::SummaryLine, 3> lines;
            const size_t n = result_layout::summarize(ui.charger_test_results().steps(), lines);
            std::string want = c.head;
            for (size_t i = 0; i < n && want.size() + 2 + std::strlen(lines[i].text) <= 26; ++i) want += std::string("  ") + lines[i].text;
            check_text_at(kSmall, k2::runlay::kResBestY, best_shown(want), kText, kBg, 6);
        }
    }
}
// The README's charger-test pictures (docs/img/ui/ct-*.png), rotation 3 (the button strip at the bottom): an EPR-capable charger
// (fixed 5/9/15/20 V, two PPS ranges, SPR AVS, EPR 28 V) behind a converter that follows every request up to the monitor's 36 V
// ceiling, so a PD-only run is a clean pass. Writes $K2_DUMP/k2_readme_ct_<scene>.panel; without K2_DUMP it only walks the scenes.
// (The caution frames come from test_a_voltage_fold_reads_as_a_caution.)
static void test_readme_frames() {
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4};
    const auto offer = [&] {
        fixture();
        g_stub.vbus_ceiling_mv = 36000;
        g_stub.caps.num_pdos = 8; g_stub.caps.epr = true;
        for (unsigned i = 0; i < 8; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    };
    const auto shot = [](Ui& ui, const char* scene, uint32_t& t) {
        for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(t += 20);
        CHECK_EQ(ui.painting(), false);
        char name[48]; std::snprintf(name, sizeof name, "readme_ct_%s", scene);
        dump_screen(name);
    };
    {   // Medium (the default level): Review, armed, Running, Results, the Steps of the first PD line, one step's toast
        offer();
        Ui ui; open(ui); ui.set_rotation(3, 1100);
        tests(ui); top(ui); move(ui, kPdRow);
        uint32_t t = 1100;
        shot(ui, "tests", t);
        press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        for (int i = 0; i < 60; ++i) ui.tick(t += 100);   // the note about the cable's rating goes
        shot(ui, "review", t);
        start_press(ui, t += 100);                  // the first OK arms: START?, the 5 s bar
        shot(ui, "confirm", t);
        press(ui, Button::Ok, t += 100);
        t += 100;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            const auto& steps = ui.charger_test_results().steps();
            if (ui.charger_test_stage() == 5 && steps.size() > 12 &&
                std::any_of(steps.begin(), steps.end(), [](const ct::Step& s) {
                    return s.algorithm == ct::Algorithm::SprAvs && s.verdict == ct::Verdict::Running;
                })) break;
        }
        CHECK_EQ(ui.charger_test_stage(), 5);
        shot(ui, "running", t);
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        ui.tick(t); t += 200; ui.tick(t); t += 200;
        shot(ui, "results", t);
        for (const auto& s : ui.charger_test_results().steps())   // a clean run: no failure anywhere
            CHECK_EQ(s.verdict == ct::Verdict::Fail, false);
        for (unsigned k = 0; k < 10; ++k) {
            top(ui, t); move(ui, k, t); press(ui, Button::Ok, t);
            if (ui.charger_test_stage() != 7) { CHECK_EQ(ui.charger_test_stage(), 6); continue; }
            ui.tick(t); t += 200;
            const auto& steps = ui.charger_test_results().steps();
            if (steps.size() < 12 || steps[0].group != ct::Group::Pd) { press(ui, Button::Back, t); continue; }
            shot(ui, "steps", t);
            press(ui, Button::Plus, t); press(ui, Button::Ok, t); ui.tick(t); t += 20;
            CHECK_EQ(ui.charger_test_stage(), 7);   // the step's toast over its list
            shot(ui, "toast", t);
            break;
        }
    }
    {   // Light: the Results grid with the Advertised cells (nothing above 5 V was asked for)
        offer();
        Ui ui; open(ui); ui.set_rotation(3, 1100);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
        tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok);
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        shot(ui, "light", t);
    }
}
// A UFCS unit planned from the charger's Output_Capabilities: the Results grid and the Detail page say the current each mode
// offers. fc_caps is what the UFCS session read (the stub's fctrig::caps()); the run samples the levels of each mode.
static void ufcs_caps_fixture(std::initializer_list<ufcs::Cap> modes) {
    fixture();
    g_stub.fc_caps = {};
    for (const auto& m : modes) g_stub.fc_caps.ufcs[g_stub.fc_caps.ufcs_n++] = m;
}
static void ufcs_run(Ui& ui, uint32_t& t, const char* shot = nullptr) {
    constexpr uint8_t kUfcsOnly[] = {uint8_t(ct::Unit::Ufcs)};
    open(ui); CHECK_EQ(ui.charger_test_set_units(kUfcsOnly), true); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    bool running_shot = !shot;
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) {
        ui.tick(t);
        if (!running_shot && ui.charger_test_stage() == 5) {
            const auto& steps = ui.charger_test_results().steps();
            if (std::count_if(steps.begin(), steps.end(), [](const ct::Step& s) { return s.verdict > ct::Verdict::Running; }) >= 3) {
                char name[64]; std::snprintf(name, sizeof name, "ufcs_%s_running", shot); dump_panel(name); running_shot = true;
            }
        }
    }
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
}
static ufcs::Cap ufcs_mode_cap(uint8_t pos, int lo_mv, int hi_mv, int lo_ma, int hi_ma) {
    ufcs::Cap c; c.pos = pos; c.min_mv = lo_mv; c.max_mv = hi_mv; c.min_ma = lo_ma; c.max_ma = hi_ma; return c;
}
// OK on the first UFCS step: its toast reads the level against its window (the mode's range stays in the remote's results).
static void check_ufcs_toast(Ui& ui, uint32_t& t, const char* shot) {
    top(ui, t); press(ui, Button::Ok, t); ui.tick(t); t += 200;
    CHECK_EQ(ui.charger_test_stage(), 7);
    settle(ui, t);
    const std::string said = ok_toast(ui, t);
    CHECK_EQ(ui.charger_test_stage(), 7);
    CHECK_EQ(said.find("V in ") != std::string::npos, true);
    char name[64]; std::snprintf(name, sizeof name, "ufcs_%s_toast", shot); dump_panel(name);
}
static void test_ufcs_results_and_detail_show_the_mode_current() {
    { // CUKTECH-like: 5-11 V 3 A and 5-20 V 3 A (one bracket would cover both modes' equal current)
        ufcs_caps_fixture({ufcs_mode_cap(1, 5000, 11000, 1000, 3000), ufcs_mode_cap(2, 5000, 20000, 1000, 3000)});
        Ui ui; uint32_t t; ufcs_run(ui, t, "cuktech");
        const auto& steps = ui.charger_test_results().steps();
        unsigned tagged = 0;
        for (const auto& s : steps) if (s.group == ct::Group::Ufcs && s.mv) tagged += step_label::ufcs_amps_ma(s) == 3000;
        CHECK_EQ(tagged > 3, true);
        result_layout::Layout l; result_layout::build(l, steps);
        unsigned with_watts = 0;   // OEM watts (oem_watts::chip): each level's volts x its mode's 3 A, "9V 27W"
        for (const auto& tk : l.tokens) {
            const std::string_view x(tk.text);
            with_watts += x.size() > 1 && x.back() == 'W' && x.find("V ") != std::string_view::npos;
        }
        CHECK_EQ(with_watts >= 3, true);
        dump_panel("ufcs_cuktech_results");
        {   // the best line's UFCS word wears the blue FC badge, 4 cells wide (kind_badge_w(4))
            int blue = 0;
            for (int y = k2::runlay::kResBestY; y < k2::runlay::kResBestY + kSmall.height; ++y)
                for (int x = kOx; x < kOx + 208; ++x) blue += g_panel[y * LCD_WIDTH + x] == kit::kKindFill[int(kit::OfferKind::Fc)];
            CHECK_EQ(blue > kit::kBadgeW * kit::kBadgeH / 2 && blue <= kit::kind_badge_w(4) * kit::kBadgeH, true);
        }
        check_ufcs_toast(ui, t, "cuktech");   // the 5 V baseline is judged in the last mode that reaches 5 V
    }
    { // FH22-like: one 5.5-11 V mode at 4 A (44 W)
        ufcs_caps_fixture({ufcs_mode_cap(1, 5500, 11000, 1000, 4000)});
        Ui ui; uint32_t t; ufcs_run(ui, t, "fh22");
        result_layout::Layout l; result_layout::build(l, ui.charger_test_results().steps());
        bool found = false;
        for (const auto& tk : l.tokens) found |= std::string_view(tk.text).find("11V 44W") != std::string_view::npos;
        CHECK_EQ(found, true);
        dump_panel("ufcs_fh22_results");
        check_ufcs_toast(ui, t, "fh22");
    }
}
// The best line between the counters and the grid (y 51, 16 px, 26 cells): the best passing mode of each protocol family as words
// with volts and amps, from result_layout::summarize(); moving the cursor never changes it.
static void test_results_best_line_names_the_best_modes() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    std::array<result_layout::SummaryLine, 3> lines;
    const size_t n = result_layout::summarize(ui.charger_test_results().steps(), lines);
    CHECK_EQ(n >= 1, true);
    CHECK_EQ(std::string_view(lines[0].text).substr(0, 2) == "PD", true);
    CHECK_EQ(std::strlen(lines[0].text) <= 26, true);
    // The charger's PD version leads it (this source lists a PPS range under a 3.x header: PD3.0), two spaces before the modes.
    std::string want = "PD3.0";
    for (size_t i = 0; i < n && want.size() + 2 + std::strlen(lines[i].text) <= 26; ++i) want += std::string("  ") + lines[i].text;
    CHECK_EQ(want.size() > 7, true);
    check_text_at(kSmall, k2::runlay::kResBestY, best_shown(want), kText, kBg, 6);
    int badge = 0;   // the PD family's word is the kit badge
    for (int y = k2::runlay::kResBestY; y < k2::runlay::kResBestY + kSmall.height; ++y)
        for (int x = 0; x < LCD_WIDTH; ++x) badge += g_panel[y * LCD_WIDTH + x] == kit::kKindFill[1];
    CHECK_EQ(badge > kit::kBadgeW * kit::kBadgeH / 2 && badge <= kit::kBadgeW * kit::kBadgeH, true);
    move(ui, 2); ui.tick(t + 100);
    check_text_at(kSmall, k2::runlay::kResBestY, best_shown(want), kText, kBg, 6);
}
static uint32_t run_to_end(Ui& ui, uint32_t t);
// The run's first Pd unit goes on in the attach START made (no list in hand before the Rd), unless that attach is not what it was: a Hard
// Reset or another list during the ID read, or a list that was there before the Rd.
static void test_the_run_keeps_starts_own_attach() {
    for (int c = 0; c < 4; ++c) {   // 0 kept, 1 a Hard Reset in the ID read, 2 another list in it, 3 the list was in hand before the Rd
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
        const auto caps = g_stub.caps;
        if (c != 3) g_stub.caps.valid = false;
        g_stub.reread_st.state = pd::RereadState::Running;   // the charger's ID is read behind the wait
        start_press(ui, 1300);
        confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        g_stub.caps = caps;
        g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.result = pd::SinkResult::Ok; g_stub.sink.mv = 5000; g_stub.sink.pos = 1;
        uint32_t t = 1420;
        for (; t < 2400; t += 20) { fusb302::service(); ui.tick(t); }
        CHECK_EQ(ui.charger_test_busy(), false);
        if (c == 1) g_stub.sink.source_hard_resets++;
        if (c == 2) g_stub.caps.num_pdos--;
        g_stub.reread_st.state = pd::RereadState::Done;
        for (; t < 5000 && !ui.charger_test_busy(); t += 20) ui.tick(t);
        CHECK_EQ(ui.charger_test_busy(), true);
        run_to_end(ui, t);
        CHECK_EQ(g_stub.unit_attaches, c == 0 ? 0 : 1);
        CHECK_EQ(g_stub.unit_detaches, c == 0 ? 1 : 2);   // the run's last detach is there either way
        g_stub.reread_st = {};
    }
}
static void test_start_presents_rd() {
    { // charger alone, no VBUS: the first OK touches nothing; the confirming OK presents Rd, VBUS comes up, the run starts
      // by itself (no third press), Rd drops when it leaves
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); review(ui);
        CHECK_EQ(g_stub.rd_run, false);
        start_press(ui, 1300);
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0);   // the window only
        confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);   // the Rd and the wait are the last stage before the tests
        CHECK_EQ(g_stub.rd_run, true); CHECK_EQ(ui.charger_test_busy(), false);
        finish_wait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(g_stub.rd_run, true);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1500);
        CHECK_EQ(g_stub.rd_run, false);
    }
    { // START reads the cable's e-marker (VCONN) before Rd goes on, when nothing supplies VBUS: on the confirming OK
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        static bool rd_at_scan; rd_at_scan = true; g_stub.on_scan = [] { rd_at_scan = g_stub.rd_run; };
        Ui ui; open(ui); review(ui);
        int scans0 = g_stub.scans;
        start_press(ui, 1300);
        CHECK_EQ(g_stub.scans - scans0, 0);              // the first OK reads nothing
        confirm_press(ui, 1400);
        g_stub.on_scan = nullptr;
        CHECK_EQ(g_stub.scans - scans0, 1);
        CHECK_EQ(int(g_stub.last_scan_mode), int(pd::EmarkerMode::Vconn));
        CHECK_EQ(g_stub.scan_confirmed, false);
        CHECK_EQ(rd_at_scan, false);
        CHECK_EQ(g_stub.rd_run, true);
    }
    { // a live charger (VBUS up): no scan, nobody to power the cable from; no Waiting at all, the run starts on the second OK
        fixture(); g_stub.pm.vbus_mv = 5000;
        Ui ui; open(ui); review(ui);
        int scans0 = g_stub.scans;
        start_press(ui, 1300);
        confirm_press_nowait(ui, 1400);
        CHECK_EQ(g_stub.scans - scans0, 0);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage); CHECK_EQ(ui.charger_test_busy(), true);
    }
    { // the sink holds PDO 1 from START's own request: that is not a foreign tool, the run still starts
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400);
        g_stub.sink.held = true;   // the Request goes out while the wait runs, after the window was spent
        finish_wait(ui, 1400);
        CHECK_EQ(g_stub.rd_run, true);   // not refused as "tool busy"
        CHECK_EQ(ui.charger_test_busy(), true);
    }
    { // one OK, no second one: the confirm window expires and nothing was ever touched (no Rd to drop)
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300);
        CHECK_EQ(g_stub.rd_run, false);
        ui.tick(3000);
        ui.tick(6500);
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0);
        CHECK_EQ(ui.charger_test_busy(), false);
        press(ui, Button::Ok, 6600);                     // the window is gone: this OK opens a new one, it does not start
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.rd_run, false);
    }
    { // Rd brings nothing: up to 10 s of waiting (charger attached), the preflight refuses, Rd is off again
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_run(ui, 1300);
        CHECK_EQ(g_stub.rd_run, false);
        CHECK_EQ(g_stub.rd_run_changes, 4);   // on, off, on again (one retry), off after the refusal
        CHECK_EQ(g_stub.rd_pauses, 1);        // the retry's Rd-off keeps the scanned cable (rd_for_run(false) would drop it)
        CHECK_EQ(g_wait_end - 1400 >= 21490 && g_wait_end - 1400 <= 21700, true);   // two 10 s waits and the shared 1.5 s Rd-off pause
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(ui.charger_test_stage(), 4);   // Review again, the refusal on its footer
        CHECK_EQ(g_stub.delays_ms, 0u);         // none of it blocked
    }
    { // VBUS already up: plain boot stays untouched
        fixture();
        Ui ui; open(ui); review(ui);
        start_run(ui, 1300);
        CHECK_EQ(g_stub.rd_run_changes, 0);
        CHECK_EQ(g_stub.delays_ms, 0u);
        CHECK_EQ(ui.charger_test_busy(), true);
    }
}
// Pattern usb-a-sink-probe-pulse (Xiaomi 120W A port, hardware 2026-12-17): with no sink the port switches VBUS on for ~140 ms
// and off for ~190 ms. The START presents Rd and waits whatever phase its presses land on, and the confirm window holds
// through the pulses (it used to close on every flip, so ct_start's second OK only opened it again).
static int32_t pulse_mv(uint32_t t) { return g_stub.rd_run ? 5140 : (t % 330u) < 140u ? 5140 : 350; }
static void pulse_to(uint32_t t) { g_stub.pm.vbus_mv = g_stub.pm_fast_mv = pulse_mv(t); g_stub.pm_fast_set = true; }
static void pulse_ticks(Ui& ui, uint32_t from, uint32_t to) { for (uint32_t t = from; t < to; t += 20) { pulse_to(t); ui.tick(t); } }
static void test_start_on_a_pulsing_port_presents_rd() {
    for (uint32_t phase = 0; phase < 330; phase += 30) {   // every press timing against the pulse
        fixture(); g_stub.vbus_on_rd = true; pulse_to(1000);
        Ui ui; open(ui); review(ui);
        pulse_ticks(ui, 1200, 4300);
        if (phase == 0) {   // the Review footer: no "no source" flicker, the pulse named instead (4290 % 330 = 0: a low phase)
            settle(ui, 4300);
            CHECK_EQ(footer_shows("Port pulses. START wakes it"), true);
        }
        const uint32_t t1 = 4300 + phase;
        pulse_ticks(ui, 4300, t1);
        pulse_to(t1); start_press(ui, t1);
        CHECK_EQ(ui.charger_test_stage(), 4);
        pulse_ticks(ui, t1 + 20, t1 + 170);   // ct_start's presses come ~170 ms apart
        pulse_to(t1 + 170); confirm_press_nowait(ui, t1 + 170);
        // Waiting, or Running when the press caught a top: the wait ends on that very call (VBUS up and the caps in)
        CHECK_EQ(ui.charger_test_stage() == kWaitStage || ui.charger_test_stage() == kRunningStage, true);
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(g_stub.scans, 0);   // VBUS is not dead: no VCONN e-marker read on a low phase
        finish_wait(ui, t1 + 170, pulse_to);
        CHECK_EQ(ui.charger_test_busy(), true);
    }
    { // a confirm window that closes because the offer changed under it says so in the log (ct_start prints it)
        fixture(); Ui ui; open(ui); review(ui); start_press(ui, 1300);
        g_stub.log_text.clear();
        ++g_stub.caps.pdos[0].raw;
        ui.tick(1400);
        CHECK_EQ(g_stub.log_text.find("[TEST] confirm refused: the reading changed") != std::string::npos, true);
    }
}
static void two_pdos() {   // 5 V and 9 V fixed: the 9 V step is a request that leaves the default rail
    g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300);
}
static void run_to_end(Ui& ui) {
    review(ui);
    start_press(ui, 1300); ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
    // Every unit detaches and attaches (the stub's source keeps its output up, so each detach waits out its dark bound).
    for (uint32_t t = 1500; t <= 600000; t += 100) ui.tick(t);
}
static void test_transition_capture_hooks() {
    { // only 5 V in the offer: no step leaves the default rail, nothing is armed
        fixture(); Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_arms, 0); CHECK_EQ(g_stub.tc_keeps, 0);
    }
    { // a refused 9 V request: armed before the request, frozen and kept for that run and step
        // (BadPos, not Busy: Busy is retried since cdcc620 and the step then ends Timeout)
        fixture(); two_pdos(); g_stub.request_err = pd::Err::BadPos;
        Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_arms >= 1, true);
        CHECK_EQ(g_stub.tc_arm_pos, 2); CHECK_EQ(g_stub.tc_arm_mv, 9000);
        CHECK_EQ(g_stub.tc_triggers, 1); CHECK_EQ(g_stub.tc_keeps, 1);
        CHECK_EQ(int(g_stub.tc_reason), int(transcap::Reason::NoPsRdy));
        const auto& r = ui.charger_test_results();
        CHECK_EQ(g_stub.tc_keep_run, r.run_id());
        CHECK_EQ(g_stub.tc_keep_step >= 0 && size_t(g_stub.tc_keep_step) < r.steps().size(), true);
        CHECK_EQ(int(r.steps()[g_stub.tc_keep_step].verdict), int(ct::Verdict::Fail));
        CHECK_EQ(int(g_stub.tc_state), int(transcap::State::Post));   // the finished run leaves it to the main loop
    }
    { // the capture froze before the step failed (the cut's detach): the failed step still keeps it
        fixture(); two_pdos(); g_stub.request_err = pd::Err::Busy; g_stub.tc_freeze_on_arm = true;
        Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_triggers, 0); CHECK_EQ(g_stub.tc_keeps, 1);
        const auto& r = ui.charger_test_results();
        CHECK_EQ(g_stub.tc_keep_run, r.run_id());
        CHECK_EQ(int(r.steps()[g_stub.tc_keep_step].verdict), int(ct::Verdict::Fail));
    }
    { // a passing step whose capture froze on its own (a detach of the cut, never kept) stays readable for the web, unkept: the next
      // arm, the PD spec section's capture_start or another overlay tenant takes it (hardware 2026-11-17: it must not block them)
        fixture(); two_pdos(); g_stub.tc_freeze_on_arm = true; g_stub.vbus_ceiling_mv = 20000;   // the converter follows the Request
        Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(g_stub.tc_arms >= 1, true); CHECK_EQ(g_stub.tc_keeps, 0);
        CHECK_EQ(int(g_stub.tc_state), int(transcap::State::Frozen));
        CHECK_EQ(g_stub.tc_keep_pending, false);
        transcap::release_unkept();
        CHECK_EQ(int(g_stub.tc_state), int(transcap::State::Off));
    }
    { // a retried request does NOT re-arm over a capture that froze on its own: it is the row's evidence (the cut's trace) until the row
      // ends, and the failed step then keeps it (the existing case above); a re-arm here would record an empty window
        fixture(); two_pdos(); g_stub.request_err = pd::Err::Busy; g_stub.tc_freeze_on_arm = true;
        Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_arms, 1);
        CHECK_EQ(g_stub.tc_keeps, 1);
    }
    { // F1b/F2: every PD row's hold start freezes its capture, which stays readable (unkept) until the next row records over it; the
      // status names the row (charger test, run id, row index, PDO, set mV, hold start)
        fixture(); two_pdos(); g_stub.caps.num_pdos = 3; g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);   // + 12 V
        g_stub.tc_freeze_on_trigger = true; g_stub.vbus_ceiling_mv = 20000;
        Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(g_stub.tc_arms >= 2, true);
        CHECK_EQ(g_stub.tc_triggers, g_stub.tc_arms);   // each recording froze at its row's hold start
        CHECK_EQ(g_stub.tc_keeps, 0);
        CHECK_EQ(int(g_stub.tc_state), int(transcap::State::Frozen));   // the last row's, after the run
        const auto& r = ui.charger_test_results();
        const transcap::Tag t = transcap::status().tag;
        CHECK_EQ(int(t.tool()), int(transcap::Tool::Charger));
        CHECK_EQ(t.run_id, r.run_id());
        CHECK_EQ(size_t(t.step) < r.steps().size(), true);
        if (size_t(t.step) < r.steps().size()) {
            CHECK_EQ(int(r.steps()[t.step].verdict), int(ct::Verdict::Pass));
            CHECK_EQ(int(r.steps()[t.step].pos), int(t.pos));
            CHECK_EQ(int(r.steps()[t.step].mv), int(t.mv));
        }
        CHECK_EQ((t.flags & transcap::kTagHold) != 0, true);
        CHECK_EQ((t.flags & transcap::kTagEarly) != 0, false);
        CHECK_EQ(int(t.seq), g_stub.tc_arms);
    }
    { // a kept capture waits for its write: nothing drops it (the stub marks it kept until arm / disarm)
        fixture(); two_pdos(); g_stub.request_err = pd::Err::BadPos;
        Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_keeps, 1);
        CHECK_EQ(g_stub.tc_keep_pending, true);
        CHECK_EQ(int(g_stub.tc_state), int(transcap::State::Post));   // a run end leaves a kept capture to the main loop
    }
    { // another tool owns the overlay: the run goes on without a capture
        fixture(); two_pdos(); g_stub.request_err = pd::Err::Busy; g_stub.tc_arm_result = transcap::ArmResult::Busy;
        Ui ui; open(ui); run_to_end(ui);
        CHECK_EQ(g_stub.tc_arms, 0); CHECK_EQ(g_stub.tc_keeps, 0);
    }
}
// The live debug stream's run events (k2/chargertest/run_events.hpp): a run says when it starts, which row begins and ends with what verdict,
// each unit attach and detach, and how it ended; every row that ended has exactly one RowEnd.
static void test_run_events_follow_the_run() {
    using runev::Code;
    fixture(); two_pdos(); g_stub.request_err = pd::Err::BadPos;
    Ui ui; open(ui);
    review(ui);
    std::vector<runev::Event> ev;
    uint32_t cursor = runev::live().pushed(), overflow = 0;
    auto drain = [&] {
        const auto& q = runev::live();
        if (q.oldest() > cursor) { overflow += q.oldest() - cursor; cursor = q.oldest(); }
        for (; cursor < q.pushed(); cursor++) ev.push_back(q.at(cursor));
    };
    start_press(ui, 1300); ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
    drain();
    for (uint32_t t = 1500; t <= 600000; t += 100) { ui.tick(t); drain(); }
    CHECK_EQ(overflow, 0u);   // draining each pass (as the stream does) never loses an event, even across the skip burst
    const auto& r = ui.charger_test_results();
    CHECK_EQ(int(r.state()) == int(ct::State::Done) || int(r.state()) == int(ct::State::Stopped), true);
    auto count = [&](Code c) { unsigned n = 0; for (const auto& e : ev) n += e.code == c; return n; };
    CHECK_EQ(count(Code::Start), 1u);
    CHECK_EQ(int(ev.front().code), int(Code::Start));
    CHECK_EQ(unsigned(ev.front().b), unsigned(r.steps().size()));
    CHECK_EQ(count(Code::End), 1u);
    CHECK_EQ(int(ev.back().code) == int(Code::End) || int(ev.back().code) == int(Code::Stage), true);
    unsigned ended = 0, failed = 0;
    for (const auto& s : r.steps()) { ended += s.verdict != ct::Verdict::Pending && s.verdict != ct::Verdict::Running; failed += s.verdict == ct::Verdict::Fail; }
    // every row that ended is told once: a live row by its RowEnd, the rows a failure skipped by a RowSkips range
    unsigned skipped = 0, skip_rows = 0;
    for (const auto& s : r.steps()) skipped += s.verdict == ct::Verdict::Skip;
    for (const auto& e : ev) {
        if (e.code != Code::RowSkips) continue;
        skip_rows += e.d;
        CHECK_EQ(unsigned(e.b - e.a + 1), unsigned(e.d));   // contiguous rows
        for (unsigned row = e.a; row <= e.b; row++) {
            CHECK_EQ(row < r.steps().size(), true);
            CHECK_EQ(int(r.steps()[row].verdict), int(ct::Verdict::Skip));
            CHECK_EQ(unsigned(r.steps()[row].reason), unsigned(e.c));
        }
    }
    CHECK_EQ(count(Code::RowEnd) + skip_rows, ended);
    CHECK_EQ(skip_rows, skipped);
    CHECK_EQ(skipped >= 1, true);
    CHECK_EQ(failed >= 1, true);
    // the skip rows are a few events, not one each: the burst fits the ring (the loss the live run of 2026-11-07 showed)
    CHECK_EQ(count(Code::RowSkips) < skipped, true);
    // a row's RowEnd carries the verdict the Runner kept for it
    for (const auto& e : ev) {
        if (e.code != Code::RowEnd) continue;
        CHECK_EQ(e.a < r.steps().size(), true);
        CHECK_EQ(unsigned(e.b), unsigned(r.steps()[e.a].verdict));
        CHECK_EQ(int(r.steps()[e.a].verdict) != int(ct::Verdict::Skip), true);
    }
    CHECK_EQ(count(Code::RowStart) >= 1, true);
    CHECK_EQ(count(Code::Attach) >= 1, true);
    CHECK_EQ(count(Code::Detach) >= 1, true);
    // time stamps never go backwards
    for (size_t i = 1; i < ev.size(); i++) CHECK_EQ(int32_t(ev[i].ms - ev[i - 1].ms) >= 0, true);
}
// START's wait never blocks: the confirming OK returns into Waiting, the main loop's ticks carry the wait, and BACK / OK
// (a key, or the remote's press) cancel it with the Rd released. The wait is the LAST stage: when the charger is up the run
// starts by itself, so a remote caller must not press OK while the stage is Waiting (tools/ct_start.py polls for it).
static void dump_screen(const char* name);
static void test_start_wait_is_not_blocking() {
    { // what the screen says while the K2 waits (K2_DUMP: the screen for the design review), 20 columns at most
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1350);
        for (uint32_t t = 1370; t <= 4400; t += 20) { fusb302::service(); ui.tick(t); }
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        dump_screen("start_waiting");
    }
    { // the confirming OK returns at once, Rd presented, nothing started, the clock untouched
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300);
        const auto ms0 = g_stub.ms;
        confirm_press_nowait(ui, 1300);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.delays_ms, 0u);
        CHECK_EQ(g_stub.ms - ms0 < 100, true);           // a handful of millis() reads, not a 5 s loop
        for (uint32_t t = 1320; t < 3000; t += 20) { fusb302::service(); ui.tick(t); }
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);   // 1.7 s on, no charger: still waiting, Rd still presented
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(g_stub.delays_ms, 0u);
    }
    { // BACK cancels: Review again, Rd released, and the dead wait does nothing on the next ticks
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1300);
        ui.tick(1400);
        press(ui, Button::Back, 1500);
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.rd_run_changes, 2);
        CHECK_EQ(ui.charger_test_busy(), false);
        for (uint32_t t = 1520; t < 30000; t += 20) ui.tick(t);
        CHECK_EQ(g_stub.rd_run_changes, 2); CHECK_EQ(g_stub.rd_pauses, 0);
        CHECK_EQ(ui.charger_test_stage(), 4);
        CHECK_EQ(g_stub.requests + g_stub.fc_starts, 0);   // nothing runs; START's own e-marker scan (VBUS 0) is the one read
        CHECK_EQ(g_stub.scans, 1); CHECK_EQ(g_stub.rescans + g_stub.lib_saves + g_stub.spoof_arms, 0);
    }
    { // OK is free mid-wait (BACK reads Stop): it leaves the wait alone; BACK then cancels with nothing left on
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1300);
        ui.tick(1400);
        press(ui, Button::Ok, 1800);
        CHECK_EQ(ui.charger_test_stage(), 13);
        press(ui, Button::Back, 1900);
        CHECK_EQ(ui.charger_test_stage(), 4);
        CHECK_EQ(g_stub.rd_run, false);
        CHECK_EQ(ui.charger_test_busy(), false);
        press(ui, Button::Ok, 2000);                     // the cancel took the confirmation with it: a fresh first OK, nothing started
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(ui.charger_test_busy(), false);
    }
    { // leaving the page mid-wait releases the Rd and drops the dialog's identity
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.lib = {saved(1)};
        Ui ui; open(ui); review(ui);
        CHECK_EQ(ui.charger_test_set_cable({ctcable::Kind::Saved, 1}), true);
        start_press(ui, 1300); confirm_press_nowait(ui, 1300);   // no CC readings in the stub: the guard cannot judge, the identity goes on
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(g_stub.rd_run, true);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1500);
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false);
    }
    { // a charger that answers during the wait: the run starts by itself, no further press
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1300);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        finish_wait(ui, 1300);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(g_wait_end - 1300 <= 60, true);
        CHECK_EQ(ui.charger_test_busy(), true);
    }
    { // the wait ends without a charger: back on Review with the refusal on the footer, Rd released, the confirmation spent
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_run(ui, 1300);
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(ui.charger_test_busy(), false);
        press(ui, Button::Ok, g_wait_end + 100);          // a new first OK, not a start
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.rd_run, false);
    }
}
static uint32_t g_hook_t0 = 0;
static void caps_after_700ms(uint32_t t) {   // the C135's Source_Capabilities, ~700 ms after the Rd
    if (t - g_hook_t0 >= 700) { g_stub.caps.valid = true; g_stub.caps.active_cc = 1; g_stub.caps.num_pdos = 1; }
}
static void test_start_waits_for_the_caps() {
    { // VBUS is up at once, the caps follow: the wait ends with them, so the run's plan already has the offers
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        g_stub.caps.valid = false; g_stub.caps.num_pdos = 0; g_stub.caps.active_cc = 0;
        Ui ui; open(ui); review(ui);
        g_hook_t0 = 1300;
        start_press(ui, 1300); confirm_press_nowait(ui, 1300);
        finish_wait(ui, 1300, caps_after_700ms);
        CHECK_EQ(g_wait_end - 1300 >= 700 && g_wait_end - 1300 <= 800, true);
        CHECK_EQ(g_stub.caps.valid, true);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // a source that never speaks PD: 2 s of silence after VBUS up, then the run goes on without caps
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        g_stub.caps.valid = false; g_stub.caps.num_pdos = 0; g_stub.caps.active_cc = 0;
        Ui ui; open(ui); review(ui);
        start_run(ui, 1300);
        CHECK_EQ(g_wait_end - 1400 >= 1900 && g_wait_end - 1400 <= 2200, true);
        CHECK_EQ(g_stub.rd_run, true);
    }
}
static void test_decisions_use_the_unaveraged_vbus() {
    // The 128-sample average (~2.5 s) lags a step on VBUS: display reads it, every judgement reads the latest sample.
    { // the PD engine's guards see the live VBUS
        fixture(); g_stub.pm.vbus_mv = 500; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 5000;
        Ui ui; open(ui);
        ui.tick(1200);
        CHECK_EQ(g_stub.sink_vbus, 5000);
    }
    { // a charger that switched on just now: no Rd, no wait, and the run's preflight sees the live 5 V
        fixture(); g_stub.pm.vbus_mv = 500; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 5000;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300);
        CHECK_EQ(g_stub.rd_run_changes, 0);
        CHECK_EQ(g_stub.delays_ms, 0u);
        ui.on_button(Button::Ok, ButtonEvent::Short, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);   // the Runner's input carried 5000 mV, not the averaged 500
    }
    { // the other way: the source just went away, the average still reads 5 V
        fixture(); g_stub.pm.vbus_mv = 5000; g_stub.pm_fast_set = true; g_stub.pm_fast_mv = 0; g_stub.vbus_on_rd = false;
        Ui ui; open(ui); review(ui);
        start_run(ui, 1300);
        CHECK_EQ(g_stub.rd_run, false);   // START found nothing live: it waited for Rd (10 s) and then refused
        CHECK_EQ(g_wait_end - 1400 >= 19400, true);
    }
}
// ---- the one cable-identity list of the Spoof list (Off, the built-in chips, the saved clones) ----
using ctcable::Choice; using ctcable::Kind;
static constexpr Choice kOff{}, kBuiltin{Kind::Builtin, 1}, kSaved1{Kind::Saved, 1}, kSaved2{Kind::Saved, 2}, kSaved9{Kind::Saved, 9}, kMalformed{Kind::Off, 3};
static bool named(const ctcable::Info& i, std::string_view name) { return std::string_view(i.run_name.data()) == name; }
// A charger that is not up yet and comes on with the Rd: START takes the Rd path (scan, Rd, wait), not "VBUS already up".
static void rd_fixture() { fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true; }
// One row of the identity list picked: Review with that identity chosen.
static void review_with(Ui& ui, int row, uint32_t now = 1200) {
    cable(ui, now); pick_row(ui, row, now);
    CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_cursor(), kStartRow);
}
static void test_cable_list_rows_and_default() {
    fixture(); g_stub.lib = {saved(1), saved(2)};
    Ui ui; open(ui); review(ui);
    start_press(ui, 1300);                               // no dialog: START goes straight to the confirm window
    CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_busy(), false);
    press(ui, Button::Back, 1400);                       // out of the confirm window: Review again
    open_row(ui, kSpoofRow, 1500);
    CHECK_EQ(ui.charger_test_stage(), 2);
    ui.tick(1600); settle(ui, 1600);
    CHECK_EQ(ui.list_state().count, kSavedRow + 2);      // Off, seven built-ins, two saved clones
    CHECK_EQ(ui.charger_test_cursor(), 0);               // the cursor sits on the pick in force
    check_row_text(0, "Off (real cable)", kText, kFocusFill, 0, kNoTailRoom); check_radio(0, true, 0, kFocusFill);
    static constexpr const char* kShort[] = {"EPR", "Xiaomi", "OnePlus", "Lenovo", "Lenovo", "Lenovo", "Lenovo"};
    for (unsigned r = 0; r < ctcable::kDialogBuiltins; ++r)
        check_row_text(kBuiltinRow + int(r), kShort[r], kText, kBg, 0, kit::kCol2X - 4 - kit::kTextX);
    move(ui, kSavedRow, 1650); ui.tick(1660); settle(ui, 1660);
    check_row_text(kSavedRow - ui.list_state().offset, "Host identity 1", kText, kFocusFill, kSavedRow, kSavedRoom);
    no_operations(); CHECK_EQ(g_stub.ra_ons + g_stub.rd_run_changes, 0);
    CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
}
static void test_cable_dialog_off_is_todays_start() {
    rd_fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    start_press(ui, 1300);                               // the first OK: the confirmation only
    CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(ui.charger_test_busy(), false);
    confirm_press(ui, 1400);                             // Off is the default: nothing is armed, the Rd is the last thing
    CHECK_EQ(g_stub.rd_run, true); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.spoof_arms, 0);
    CHECK_EQ(ui.charger_test_busy(), true);
    for (uint32_t t = 1500; t <= 400000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.ra_ons + g_stub.ra_offs + g_stub.spoof_arms + g_stub.spoof_disarms, 0);
    CHECK_EQ(g_stub.rd_run, false);
}
static void test_cable_dialog_builtin_run_owns_ra_and_spoof() {
    rd_fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review_with(ui, kBuiltinRow);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);      // picked, not armed
    start_press(ui, 1400);                               // the first OK: the confirmation, nothing armed
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons + g_stub.rd_run_changes + g_stub.scans, 0);
    CHECK_EQ(ui.charger_test_stage(), 4);
    confirm_press_nowait(ui, 1400);                      // the second: guard, arm, Ra, then the Rd and the wait for the charger
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(ctcable::kBuiltinKind), true);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.ra_ons, 1); CHECK_EQ(g_stub.force_line, 2);
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(ui.charger_test_busy(), false);
    finish_wait(ui, 1400);                               // the run starts by itself when the charger is up
    CHECK_EQ(ui.charger_test_stage(), kRunningStage); CHECK_EQ(ui.charger_test_busy(), true);
    const auto info = ui.charger_test_cable_info();
    CHECK_EQ(info.run == kBuiltin, true); CHECK_EQ(info.choice == kBuiltin, true); CHECK_EQ(named(info, "EPR 50V 5A"), true);
    uint32_t now = g_wait_end + 100;                                 // the Pd unit detaches and attaches before its first request
    for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.requests, 1);
    CHECK_EQ(g_stub.unit_detaches >= 1, true);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.ra_offs, 0); CHECK_EQ(g_stub.spoof_on, true);   // both stay across the re-attach
    g_stub.spoof_requests = g_stub.spoof_replies = 2;   // the charger asked the cable twice; the spoof answered
    for (; now <= 400000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.force_line, 0);   // the run is over: Ra off, the scan line free again
    CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_disarms, 1); CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);    // the card header still names the identity used
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);   // the choice is remembered for the next run
    // the card records the spoof the charger asked for and was answered by (counters read after the disarm)
    std::array<uint16_t, 8> nums{};
    std::array<uint8_t, k2::provenance::kBytes> rec{};
    k2::provenance::Prov p;
    CHECK_EQ(report_card::hw::numbers(nums) && report_card::hw::prov_of(nums[0], rec) && k2::provenance::decode(rec, p), true);
    CHECK_EQ(int(p.seen), int(k2::provenance::Seen::Spoof));
    CHECK_EQ(p.builtin, uint8_t(ctcable::kBuiltinKind + 1));
    CHECK_EQ(p.max_v, 50); CHECK_EQ(p.epr, true);
}
// Baseus 70W (2026-11-07): the Ra mode makes the charger deaf to the D+/D- handshakes, so the identity (Ra + spoof) is on for the
// Pd-mode units only. START arms it, the Legacy unit's attach drops it (plain Rd, nothing spoofed), the Pd unit's attach puts it
// back, the end of the run drops it for good; the card header keeps naming the identity of the run throughout.
static void test_cable_identity_is_dropped_for_a_legacy_unit_and_back_for_the_pd_unit() {
    static constexpr uint8_t kQc2ThenPd[] = {uint8_t(ct::Unit::Qc2), uint8_t(ct::Unit::Pd)};
    rd_fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kQc2ThenPd), true); review_with(ui, kBuiltinRow);
    start_press(ui, 1400);
    confirm_press_nowait(ui, 1400);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.ra_ons, 1); CHECK_EQ(g_stub.spoof_arms, 1);
    finish_wait(ui, 1400);
    CHECK_EQ(ui.charger_test_busy(), true);
    uint32_t now = g_wait_end + 100;
    bool legacy_seen = false;
    for (; now <= 400000 && ui.charger_test_busy() && g_stub.requests < 1; now += 100) {   // up to the Pd unit's first request
        ui.tick(now);
        if (g_stub.legacy_attach && g_stub.unit_attaches > 0) {   // inside the Legacy unit's attach: plain Rd, nothing spoofed
            legacy_seen = true;
            CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.force_line, 0);
            CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
        }
    }
    CHECK_EQ(legacy_seen, true);
    CHECK_EQ(g_stub.requests, 1);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.force_line, 2);   // the Pd unit runs under the identity
    CHECK_EQ(g_stub.ra_offs, 1); CHECK_EQ(g_stub.ra_ons, 2); CHECK_EQ(g_stub.spoof_arms, 2); CHECK_EQ(g_stub.spoof_disarms, 1);
    CHECK_EQ(g_stub.ra_owned >= 1, true);   // the re-armed Ra mode belongs to the run again (it survives the unit's detach)
    for (; now <= 400000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.spoof_disarms, 2);
    CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
}
// The offers a run leaves held (Connection LAST) are the ones its own identity heard (UGREEN 65W, 2026-12-23: after a Deep run
// with the cable Off, LAST showed the 5 A list while the card said 63 W plain). The held store keeps the highest list of one charger,
// so a list from an earlier read, or from the Deep cable check's 5 A identity, stayed for good.
static void test_a_run_holds_the_list_its_own_identity_heard() {
    for (const auto level : {ct::Level::Medium, ct::Level::Deep}) {
        rd_fixture(); stub_cards_reset();
        const auto list = [](unsigned ma10) {
            g_stub.caps.valid = true; g_stub.caps.num_pdos = 2;
            g_stub.caps.pdos[1] = pd::decode_pdo((400u << 10) | ma10);
        };
        static constexpr uint8_t kPd[] = {uint8_t(ct::Unit::Pd)};
        Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(level)), true);
        CHECK_EQ(ui.charger_test_set_units(kPd), true);
        review_with(ui, kOffRow);
        held::reset();
        list(325);   // an earlier read heard the 5 A list
        for (uint32_t now = 100; now <= 1100; now += 100) held::poll(now, false);
        CHECK_EQ(held::shown_caps().pdos[1].max_ma, 3250);
        list(300);
        start_press(ui, 1400);
        confirm_press_nowait(ui, 1400);
        finish_wait(ui, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);
        bool five_amp = false;
        for (uint32_t now = g_wait_end + 100; now <= 900000 && ui.charger_test_busy(); now += 100) {
            ui.tick(now);
            list(g_stub.spoof_on ? 325 : 300);   // the charger raises its list for the cable check's identity only
            five_amp |= g_stub.spoof_on;
            held::poll(now, false);
        }
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(five_amp, level == ct::Level::Deep);
        CHECK_EQ(held::shown_caps().pdos[1].max_ma, 3000);
    }
}
// The Deep cable check's last read wears the EPR 5 A cable. A run started with that identity goes on in the read's attach, under the
// identity as the run's own; with the cable Off or another built-in the unit has an attach of its own.
static void test_the_cable_checks_last_attach_serves_a_run_with_the_same_identity() {
    if constexpr (!ct::kCableCheck) return;
    static constexpr uint8_t kPd[] = {uint8_t(ct::Unit::Pd)};
    unsigned attaches[2]{};
    for (const bool same : {false, true}) {
        rd_fixture(); stub_cards_reset();
        Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
        CHECK_EQ(ui.charger_test_set_units(kPd), true);
        review_with(ui, same ? kBuiltinRow : kOffRow);
        start_press(ui, 1400);
        confirm_press_nowait(ui, 1400);
        finish_wait(ui, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);
        uint32_t now = g_wait_end + 100;
        for (; now <= 900000 && ui.charger_test_busy() && g_stub.requests < 1; now += 100) ui.tick(now);
        CHECK_EQ(g_stub.requests, 1);
        attaches[same] = g_stub.unit_attaches;
        CHECK_EQ(g_stub.spoof_on, same); CHECK_EQ(g_stub.ra_on, same);
        if (same) CHECK_EQ(g_stub.ra_run, true);   // the Ra belongs to the run
        for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.ra_on, false);
    }
    CHECK_EQ(attaches[true] + 1, attaches[false]);
}
// pattern ra-on-the-cable-cc (Xiaomi 120W USB-A port, A-to-C cable, 2026-12-17 runs 3 and 5; user 2026-12-17 Q1/Q2): the run's identity
// puts its Ra on a one-wire cable. Before: every Pd unit ended "no PD after re-attach" and the VOOC unit wore the OnePlus identity on the
// dead wire. Now the first time the driver names the cable the identity goes for the run (Ra, forced line, spoof), the run's Rd stays,
// no later unit (Pd, VOOC's OnePlus, the cable check) arms it again, and the card says why (guard one-wire, not spoofed).
static void test_a_one_wire_cable_drops_the_identity_for_the_run() {
    static constexpr uint8_t kRun[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::Vooc), uint8_t(ct::Unit::PdLow)};
    for (const uint8_t line : {uint8_t(1), uint8_t(2), uint8_t(1 | 0x10)}) {   // 0x10: bus-powered (the K2 alone on this A port)
        rd_fixture(); stub_cards_reset(); g_stub.one_wire = line & 3; g_stub.bus_powered = (line & 0x10) != 0;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kRun), true); review_with(ui, kBuiltinRow);
        start_press(ui, 1400);
        g_stub.log_text.clear();
        confirm_press_nowait(ui, 1400);
        CHECK_EQ(g_stub.ra_ons, 1); CHECK_EQ(g_stub.spoof_arms, 1);
        finish_wait(ui, 1400);
        CHECK_EQ(g_stub.log_text.find("[TEST] SPOOF off: one-wire cable on CC" + std::to_string(line & 3)) != std::string::npos, true);
        CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.force_line, 0);
        CHECK_EQ(g_stub.rd_run, true);                                   // the run's Rd stays: the live wire attaches on it
        CHECK_EQ(ui.charger_test_busy(), true);
        for (uint32_t now = g_wait_end + 100; now <= 600000 && ui.charger_test_busy(); now += 100) {
            ui.tick(now);
            CHECK_EQ(g_stub.ra_on, false);                               // never armed again this run
        }
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.ra_ons, 1); CHECK_EQ(g_stub.spoof_arms, 1);     // neither the Pd units nor VOOC's OnePlus identity
        CHECK_EQ(g_stub.requests >= 1, true);                            // the Pd rows asked on the plain Rd
        CHECK_EQ(g_stub.log_text.find("no PD after re-attach") == std::string::npos, true);
        std::array<uint16_t, 8> nums{};
        report_card::Card c;
        CHECK_EQ(report_card::hw::numbers(nums) == 1 && report_card::hw::get(nums[0], c), true);
        CHECK_EQ((c.cable.flags & report_card::kCableGuardMask) >> report_card::kCableGuardShift, unsigned(report_card::kCableGuardOneWire));
        CHECK_EQ((c.cable.flags & report_card::kCableSpoofed) != 0, false);
        CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);   // the pick stays named; the card says why it went
        if (line != 1) continue;
        uint32_t t = 700000;   // K2_DUMP: the Results grid's "SPOOF off: one-wire cable" row, in all four rotations (a cut fails the run)
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            ui.set_rotation(rot, t += 100); settle(ui, t);
            for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
            for (int i = 0; i < 12; i++) { press(ui, Button::Plus, t += 200); ui.tick(t += 100); }
            for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
            char name[32]; std::snprintf(name, sizeof name, "one_wire_results_rot%u", unsigned(rot));
            dump_screen(name);
        }
    }
}
// A K2 that lives on the source through a pinned Rd keeps its lines on a one-wire cable: a warning, the identity stays.
static void test_a_one_wire_cable_on_a_pinned_k2_only_warns() {
    static constexpr uint8_t kRun[] = {uint8_t(ct::Unit::Pd)};
    rd_fixture(); stub_cards_reset(); g_stub.one_wire = 1; g_stub.self_powered = true;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kRun), true); review_with(ui, kBuiltinRow);
    start_press(ui, 1400);
    g_stub.log_text.clear();
    confirm_press_nowait(ui, 1400);
    for (uint32_t t = 1500; t <= 3000; t += 20) ui.tick(t);
    CHECK_EQ(g_stub.log_text.find("[TEST] SPOOF off") == std::string::npos, true);
    size_t n = 0;
    for (size_t at = 0; (at = g_stub.log_text.find("WARNING: one-wire cable", at)) != std::string::npos; ++at) ++n;
    CHECK_EQ(n <= 1, true);
    for (uint32_t t = 3000; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
}
// The VOOC family's units present no cable identity of their own (user decision 2026-12-29): the built-in OnePlus record is never
// armed, the run's own identity is off for them as for every Legacy unit and back for the Pd unit.
static void test_the_vooc_units_wear_no_cable_identity() {
    static constexpr uint8_t kVoocPd[] = {uint8_t(ct::Unit::Vooc), uint8_t(ct::Unit::Pd)};
    const auto oppo_rec = emrec::builtin_cable(emrec::kOnePlusId);
    const auto run_rec = emrec::builtin_cable(1);
    for (const int row : {kOffRow, kBuiltinRow}) {
        rd_fixture(); Ui ui; uint32_t now;
        open(ui); CHECK_EQ(ui.charger_test_set_units(kVoocPd), true);
        review_with(ui, row);
        start_press(ui, 1400); confirm_press_nowait(ui, 1400);
        finish_wait(ui, 1400);
        now = g_wait_end + 100;
        std::string seq;   // 'o' OnePlus record armed, 'r' the run's own, '.' none; consecutive repeats folded
        for (; now <= 900000 && ui.charger_test_busy(); now += 100) {
            ui.tick(now);
            const char c = !g_stub.spoof_on ? '.' : g_stub.spoof_record == oppo_rec ? 'o' : g_stub.spoof_record == run_rec ? 'r' : '?';
            if (seq.empty() || seq.back() != c) seq.push_back(c);
        }
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(seq.find('?'), std::string::npos);
        CHECK_EQ(seq.find('o'), std::string::npos);
        const auto legacy = seq.find('.');
        CHECK_EQ(legacy != std::string::npos, true);
        if (row == kBuiltinRow) CHECK_EQ(seq.find('r', legacy) != std::string::npos, true);   // back for the Pd unit
        else CHECK_STR(seq.c_str(), ".");
        CHECK_EQ(!g_stub.ra_on && !g_stub.spoof_on && g_stub.force_line == 0 && !g_stub.rd_run, true);   // passive again
    }
}
// Hardware 2026-11-07: after scripted runs with an identity the spoof stayed armed (Tools showed ARMED, the next START said "tool
// busy"). An identity armed BY A RUN is the run's own: however the run ends, the K2 is passive again (Ra off, scan line free,
// spoof disarmed, no Rd) and the next START is not refused.
static bool passive_again() {
    return !g_stub.ra_on && !g_stub.spoof_on && g_stub.force_line == 0 && !g_stub.rd_run;
}
static void expect_passive(const char* how, unsigned units, unsigned offset) {
    if (!passive_again())
        std::printf("  not passive after %s (units %u, offset %u): ra=%d spoof=%d line=%d rd=%d\n", how, units, offset,
                    int(g_stub.ra_on), int(g_stub.spoof_on), g_stub.force_line, int(g_stub.rd_run));
    CHECK_EQ(passive_again(), true);
}
// START with the built-in identity on `units` (empty = the default order); the wait is run out, `now` ends at the first tick after.
static void begin_identity_run(Ui& ui, std::span<const uint8_t> units, uint32_t& now) {
    open(ui);
    if (!units.empty()) CHECK_EQ(ui.charger_test_set_units(units), true);
    review_with(ui, kBuiltinRow);
    start_press(ui, 1400); confirm_press_nowait(ui, 1400);
    finish_wait(ui, 1400);
    now = g_wait_end + 100;
}
static const std::span<const uint8_t> kIdentityUnitSets[] = {
    {}, kPdOnly,
    []{ static constexpr uint8_t u[] = {uint8_t(ct::Unit::Qc2)}; return std::span<const uint8_t>(u); }(),
    []{ static constexpr uint8_t u[] = {uint8_t(ct::Unit::Qc2), uint8_t(ct::Unit::Pd)}; return std::span<const uint8_t>(u); }(),
    []{ static constexpr uint8_t u[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::Qc2)}; return std::span<const uint8_t>(u); }(),
};
// Both START paths: the charger not up yet (the Rd brings it, START waits) and VBUS already up (the run begins at once).
static bool g_vbus_up = false;
static void identity_fixture() { if (g_vbus_up) fixture(); else rd_fixture(); }
static void run_identity_is_released_when_the_run_ends() {
    for (unsigned set = 0; set < std::size(kIdentityUnitSets); ++set) {
        { // Done
            identity_fixture(); Ui ui; uint32_t now;
            begin_identity_run(ui, kIdentityUnitSets[set], now);
            CHECK_EQ(ui.charger_test_busy(), true);
            for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
            CHECK_EQ(ui.charger_test_busy(), false);
            expect_passive("done", set, 0);
            CHECK_EQ(ui.spoof_busy(), false);
        }
        for (unsigned how = 0; how < 3; ++how) {   // cancelled at any point: BACK, OK, leaving the page
            for (const unsigned offset : {0u, 3u, 21u, 320u}) {
                if (!wide_run() && (set + how + offset + g_vbus_up) % 3) continue;   // quick: a third, every way and offset over the sets
                identity_fixture(); Ui ui; uint32_t now;
                begin_identity_run(ui, kIdentityUnitSets[set], now);
                for (unsigned i = 0; i < offset && ui.charger_test_busy(); ++i, now += 100) ui.tick(now);
                if (!ui.charger_test_busy()) continue;
                if (how == 0) press(ui, Button::Back, now);
                if (how == 1) press(ui, Button::Ok, now);
                if (how == 2) ui.goto_page(static_cast<uint8_t>(Page::Home), now);
                for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
                CHECK_EQ(ui.charger_test_busy(), false);
                expect_passive(how == 0 ? "back" : how == 1 ? "ok" : "page leave", set, offset);
                CHECK_EQ(ui.spoof_busy(), false);
            }
        }
    }
    if (g_vbus_up) return;   // the two cases below need START to wait for the charger
    { // START cancelled while Waiting
        rd_fixture(); Ui ui; open(ui); review_with(ui, kBuiltinRow);
        start_press(ui, 1400); confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        press(ui, Button::Back, 1500);
        expect_passive("waiting cancel", 0, 0);
        CHECK_EQ(ui.spoof_busy(), false);
    }
    { // START refused when the wait ends (the charger never comes up): back on Review, passive
        rd_fixture(); g_stub.vbus_on_rd = false;
        Ui ui; open(ui); review_with(ui, kBuiltinRow);
        start_press(ui, 1400); confirm_press_nowait(ui, 1400);
        finish_wait(ui, 1400);
        CHECK_EQ(ui.charger_test_busy(), false);
        expect_passive("refused launch", 0, 0);
        CHECK_EQ(ui.spoof_busy(), false);
    }
}
static void test_run_identity_is_released_when_the_run_ends() {
    for (const bool up : {false, true}) { g_vbus_up = up; run_identity_is_released_when_the_run_ends(); }
    g_vbus_up = false;
}
// Scripted sessions (ct_start): run after run on the SAME page, the identity choice changing in between, each one ending its own way.
static void run_identity_survives_a_session() {
    const unsigned kRuns = 2;
    for (const unsigned set : {0u, 4u}) {   // the default order, Pd after a legacy unit
        for (unsigned plan = 0; plan < 9; ++plan) {   // every pair of choices; run n: choice = (plan / 3^n) % 3 (0 off, 1 builtin, 2 saved), ending = alternate
            identity_fixture(); g_stub.lib = {saved(1)};
            Ui ui; open(ui);
            uint32_t now = 2000;
            for (unsigned n = 0; n < kRuns; ++n) {
                unsigned div = 1; for (unsigned i = 0; i < n; ++i) div *= 3;
                const unsigned choice = (plan / div) % 3;
                const bool cancel = (n + plan) % 2 == 1;
                while (ui.charger_test_stage() != kReviewStage && now < 3000000) { press(ui, Button::Back, now); now += 10; }
                CHECK_EQ(ui.charger_test_stage(), kReviewStage);
                if (!kIdentityUnitSets[set].empty()) CHECK_EQ(ui.charger_test_set_units(kIdentityUnitSets[set]), true);
                review_with(ui, choice == 0 ? kOffRow : choice == 1 ? kBuiltinRow : kSavedRow, now);
                start_press(ui, now + 100); confirm_press_nowait(ui, now + 100);
                finish_wait(ui, now + 100);
                now = g_wait_end + 100;
                if (!ui.charger_test_busy()) { std::printf("  run %u of plan %u did not start (stage %d)\n", n, plan, ui.charger_test_stage()); CHECK_EQ(1, 0); break; }
                if (cancel) { for (unsigned i = 0; i < 25 && ui.charger_test_busy(); ++i, now += 100) ui.tick(now); press(ui, Button::Back, now); }
                for (; now <= 90000000 && ui.charger_test_busy(); now += 100) ui.tick(now);
                CHECK_EQ(ui.charger_test_busy(), false);
                expect_passive(cancel ? "cancelled run" : "done run", set, plan * 10 + n);
                CHECK_EQ(ui.spoof_busy(), false);
            }
        }
    }
}
static void test_run_identity_survives_no_run_in_a_session() {
    for (const bool up : {false, true}) { g_vbus_up = up; run_identity_survives_a_session(); }
    g_vbus_up = false;
}
// The run's own identity: gone at the end, Review names it as chosen but no longer armed, the next START is not refused.
static void test_review_after_a_run_with_an_identity() {
    rd_fixture(); Ui ui; uint32_t now;
    begin_identity_run(ui, {}, now);
    CHECK_EQ(g_stub.spoof_on, true);
    for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    expect_passive("done", 0, 0);
    ui.goto_page(static_cast<uint8_t>(Page::Home), now + 100);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now + 200);
    review(ui, now + 400); ui.tick(now + 500);
    check_review_spoof(std::string(emrec::builtin_info(1).label), kText);   // chosen, no longer armed: plain text
    CHECK_EQ(ui.spoof_busy(), false);
}
// A self-powered K2 loses VBUS mid-run: the run is suspended (not over), the page waits on Resume. BACK there abandons the run, and
// the identity START armed for it must go with it (found while chasing the 2026-11-07 leak: abandon_run only released what a
// host-powered resume had put on the line).
static void test_abandoned_resume_releases_the_runs_identity() {
    for (const bool self : {true, false}) {
        fixture();
        if (self) g_stub.self_powered = true; else g_stub.bus_powered = true;
        g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review_with(ui, kBuiltinRow);
        start_press(ui, 1400); confirm_press(ui, 1400);
        uint32_t now = g_wait_end + 100;
        CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(g_stub.spoof_on, true);
        const auto count_pass = [&] {
            unsigned n = 0;
            for (const auto& s : ui.charger_test_results().steps()) n += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;   // decided (top-down: the stub holds 5 V, the high rows fail first)
            return n;
        };
        for (; now <= 60000 && count_pass() < 1; now += 100) ui.tick(now);
        g_stub.pm.vbus_mv = 0;
        for (const uint32_t end = now + 1000; now < end; now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        press(ui, Button::Back, now);                     // abandon
        CHECK_EQ(ui.charger_test_stage() == kResumeStage, false);
        expect_passive(self ? "abandoned resume (self-powered)" : "abandoned resume (bus-powered)", self, 0);
        CHECK_EQ(ui.spoof_busy(), false);
    }
}
static void test_cable_dialog_saved_clone() {
    rd_fixture(); g_stub.lib = {saved(1), saved(2)};
    Ui ui; open(ui); review_with(ui, kSavedRow + 1);
    CHECK_EQ(g_stub.spoof_arms, 0);
    start_run(ui, 1400);
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == g_stub.lib[1].rec, true);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.rd_run, true);
    const auto info = ui.charger_test_cable_info();
    CHECK_EQ(info.run == kSaved2, true); CHECK_EQ(named(info, "Host identity 2"), true);
}
// Each built-in row presents its own captured identity (spoof record, name, Ra) and the dialog remembers it.
static void test_cable_dialog_every_builtin_row() {
    for (unsigned r = 0; r < ctcable::kDialogBuiltins; ++r) {
        const unsigned id = ctcable::dialog_id(r);       // ids 1, 2, 4, 8..11: the retired ids have no row
        rd_fixture(); g_stub.lib = {saved(1)};
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); cable(ui);
        static constexpr const char* kShort[] = {"EPR", "Xiaomi", "OnePlus", "Lenovo", "Lenovo", "Lenovo", "Lenovo"};   // the Spoof list's short names
        const int row = kBuiltinRow + int(r);
        pick_row(ui, row, 1300);                         // a pick selects and goes on to Review
        CHECK_EQ(ui.charger_test_stage(), 4);
        open_row(ui, kSpoofRow, 1340); ui.tick(1350); settle(ui, 1350);    // the list again: the cursor is on the pick, the radio is on
        CHECK_EQ(ui.charger_test_stage(), 2); CHECK_EQ(ui.charger_test_cursor(), row);
        check_radio(row, true, row, kFocusFill);
        check_row_text(row, kShort[r], kText, kFocusFill, row, kit::kCol2X - 4 - kit::kTextX);
        press(ui, Button::Ok, 1360);                     // OK on the pick keeps it: Review
        CHECK_EQ(ui.charger_test_stage(), 4);
        start_run(ui, 1400);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(id), true);
        CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.rd_run, true);
        const auto info = ui.charger_test_cable_info();
        const Choice want{Kind::Builtin, uint16_t(id)};
        CHECK_EQ(info.run == want, true); CHECK_EQ(info.choice == want, true);
        CHECK_EQ(named(info, emrec::builtin_info(id).label.data()), true);
    }
}
// Seven built-ins plus ten saved clones overflow the 8-row list: the view follows the cursor and keeps its rows.
static void test_cable_dialog_scrolls_with_many_clones() {
    rd_fixture();
    for (unsigned n = 1; n <= 10; ++n) g_stub.lib.push_back(saved(n));
    Ui ui; open(ui); cable(ui);
    CHECK_EQ(ui.list_state().count, 18); CHECK_EQ(ui.list_state().visible, 8); CHECK_EQ(ui.list_state().offset, 0);
    ui.tick(1350); settle(ui, 1350);
    check_row_text(0, "Off (real cable)", kText, kFocusFill, 0, kNoTailRoom);   // the cursor starts on the pick in force (Off), its note open
    check_row_text(3, "OnePlus", kText, kBg, 0, kit::kCol2X - 4 - kit::kTextX);
    move(ui, 7, 1400);                                   // row 7 is still in the 8-row window
    CHECK_EQ(ui.charger_test_cursor(), 7); CHECK_EQ(ui.list_state().offset, 0);
    move(ui, 10, 1400);
    CHECK_EQ(ui.charger_test_cursor(), 17); CHECK_EQ(ui.list_state().offset, 10);   // the last row is the bottom row
    ui.tick(1500); settle(ui, 1500);
    check_row_text(0, "Host identity 3", kText, kBg, 10, kSavedRoom);    // names come from the cache filled when the window moved
    check_row_text(6, "Host identity 9", kText, kBg, 10, kSavedRoom);
    check_row_text(7, "Host identity 10", kText, kFocusFill, 10, kSavedRoom);
    press(ui, Button::Ok, 1550); ui.tick(1550);          // OK picks the scrolled-to clone and goes on to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    start_run(ui, 1600);                                 // START arms that clone
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == g_stub.lib[9].rec, true);
    const Choice want{Kind::Saved, 10};
    CHECK_EQ(ui.charger_test_cable_info().run == want, true);
}
// The Lenovo row with its note open, on the Spoof list and on Tools -> Spoof, in all four rotations (a cut fails the run).
// K2_DUMP: cable_step_lenovo_rot<r>, spoof_lenovo_rot<r>.
static void test_the_lenovo_row_fits_every_rotation() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        for (unsigned lid : {emrec::kLenovoId, emrec::kLenovo140Id, emrec::kLenovo150Id, emrec::kLenovo170Id}) {
            if (!wide_run() && lid % 4 != rot) continue;   // quick: each row in one rotation
            const int row = ctcable::dialog_row(lid) + kBuiltinRow;
            char name[40];
            {
                fixture(); g_stub.lib = {saved(1), saved(2)};
                Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050); cable(ui);
                move(ui, row, 1400); ui.tick(1500); settle(ui, 1500);
                CHECK_EQ(ui.charger_test_cursor(), row);
                std::snprintf(name, sizeof name, "cable_step_lenovo%u_rot%u", lid, rot); dump_screen(name);
            }
            fixture(); g_stub.lib = {saved(1), saved(2)};
            Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
            ui.push_menu(Menu::Spoof, 1300); ui.tick(1310); settle(ui, 1310);
            move(ui, row, 1400); ui.tick(1500); settle(ui, 1500);
            std::snprintf(name, sizeof name, "spoof_lenovo%u_rot%u", lid, rot); dump_screen(name);
        }
    }
}
// A run with the Lenovo cable on a C135's list asks its 20 V 6.75 A offer at 6.75 A; the Results and that row's Steps fit
// every rotation. K2_DUMP: lenovo_results_rot<r>, lenovo_steps_rot<r>.
static void test_the_lenovo_cable_asks_6750_on_the_c135_list() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        rd_fixture();
        g_stub.caps.num_pdos = 2; g_stub.caps.pdos[1] = pd::decode_pdo(0x000642A3);   // 20 V 6.75 A, as the C135 sends it
        g_stub.vbus_ceiling_mv = 20000;
        Ui ui; open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review_with(ui, ctcable::dialog_row(emrec::kLenovoId) + kBuiltinRow);
        start_run(ui, 1400); finish_wait(ui, 1400);
        unsigned most = 0; uint32_t t = 1500;
        for (; t <= 400000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            if (g_stub.requests && g_stub.last_choice.pos == 2) most = std::max<unsigned>(most, g_stub.last_choice.ma);
        }
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(most, 6750u);
        ui.tick(t); settle(ui, t);
        char name[40];
        std::snprintf(name, sizeof name, "lenovo_results_rot%u", rot); dump_screen(name);
        press(ui, Button::Ok, t + 100); ui.tick(t + 110); settle(ui, t + 110);   // the PD unit's Steps
        std::snprintf(name, sizeof name, "lenovo_steps_rot%u", rot); dump_screen(name);
    }
}
static void test_cable_dialog_refusals() {
    { // Ra refused (a contract, a busy tool ...): nothing stays armed, nothing starts, Review stays
        rd_fixture(); g_stub.ra_refuse = true;
        Ui ui; open(ui); review_with(ui, kBuiltinRow);
        start_press(ui, 1400);
        CHECK_EQ(g_stub.spoof_arms, 0);                  // the first OK arms nothing: the refusal comes with the second
        confirm_press(ui, 1500);
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.spoof_disarms, 0);   // the Ra is judged before the arm
        CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
        press(ui, Button::Ok, 1600); CHECK_EQ(ui.charger_test_stage(), 4);   // the confirmation is spent: a first OK again, no dialog
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.rd_run_changes, 0);
    }
    { // a live sink inline: the spoof refuses, no Ra is attempted
        rd_fixture();
        Ui ui; open(ui); review_with(ui, kBuiltinRow);
        g_stub.inl = true; g_stub.link_inline = true;   // after the page's own ticks, which recompute the link state
        start_press(ui, 1400); confirm_press(ui, 1500);
        CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, false);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
    }
    { // a saved clone deleted after it was picked
        rd_fixture(); g_stub.lib = {saved(1)};
        Ui ui; open(ui); review_with(ui, kSavedRow);
        g_stub.lib.clear();
        start_press(ui, 1400); confirm_press(ui, 1500);
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, false);
    }
    { // the identity tool or the 5 V handover owns the PD engine
        rd_fixture(); g_stub.ident.state = pd::IdState::Running;
        Ui ui; open(ui); review_with(ui, kBuiltinRow);
        start_press(ui, 1400); confirm_press(ui, 1500);
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, false);
    }
}
static void test_cable_dialog_back_during_confirm_goes_passive() {
    rd_fixture();
    Ui ui; open(ui); review_with(ui, kBuiltinRow);
    start_press(ui, 1400); confirm_press_nowait(ui, 1400);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.rd_run, true);
    press(ui, Button::Back, 1500);                      // out of the wait: Ra, spoof and Rd go
    CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.force_line, 0);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(ui.charger_test_stage(), 4);
}
// Back out of the confirm window itself (before the second OK): nothing was armed, so nothing has to go.
static void test_confirm_window_back_and_expiry_touch_nothing() {
    rd_fixture();
    Ui ui; open(ui); review_with(ui, kBuiltinRow);
    start_press(ui, 1400);
    press(ui, Button::Back, 1500);
    CHECK_EQ(ui.charger_test_stage(), 4);
    nothing_armed_stub();
    start_press(ui, 1600);
    ui.tick(1600 + Ui::kConfirmWindowMs + 100);          // the window runs out
    CHECK_EQ(ui.charger_test_stage(), 4);
    nothing_armed_stub();
    confirm_press(ui, 7000);                             // a late second OK is a first one again
    CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed_stub();
}
static void test_cable_choice_remote_default() {
    fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_cable(kSaved9), false);   // not in the library
    CHECK_EQ(ui.charger_test_set_cable(kMalformed), false);     // malformed
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    cable(ui);
    CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow);      // the Spoof list opens on the pick in force
    CHECK_EQ(ui.charger_test_set_cable(kSaved1), true);   // a remote choice while the list is open moves the cursor to it
    CHECK_EQ(ui.charger_test_cursor(), kSavedRow);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow);
    CHECK_EQ(ui.charger_test_set_cable(kSaved1), true);
    CHECK_EQ(ui.charger_test_cable_info().choice == kSaved1, true);
    CHECK_EQ(ui.charger_test_set_cable(kOff), true);
    CHECK_EQ(ui.charger_test_cable_info().choice == kOff, true);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);                       // a default is a default: nothing happens until START
}
// ---- reboot-resume on a charger-powered K2 -----------------------------------------------------------------------------
// A run of the Pd unit on a charger-powered K2 (Rd pinned, nobody at the buttons), cut after its first final step: the journal
// as the next boot finds it. `unattended` is what the first boot journaled.
static void interrupted_run(bool unattended, std::span<const uint8_t> units = kPdOnly) {
    fixture(); g_stub.self_powered = true;
    {
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(units), true); review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);
        settle_arm(ui, 1400);
        CHECK_EQ(g_stub.journal_metas, 1);
        CHECK_EQ(g_stub.journal_meta.unattended, true);   // self_powered() at the start decides it
        CHECK_EQ(g_stub.journal_meta.units.n, units.size());
        const auto count_pass = [&] {
            unsigned n = 0;
            for (const auto& s : ui.charger_test_results().steps()) n += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;   // decided (top-down: the stub holds 5 V, the high rows fail first)
            return n;
        };
        uint32_t now = 1500;
        for (; now <= 60000 && count_pass() < 1; now += 100) ui.tick(now);
        CHECK_EQ(count_pass() >= 1, true);
        auto& r = g_stub.journal;
        r = {};
        r.found = r.unfinished = true;
        r.run_id = ui.charger_test_results().run_id();
        r.options.selected = algos(ui); r.options.units = g_stub.journal_meta.units;
        r.evidence = ui.charger_test_results().evidence();
        const auto steps = ui.charger_test_results().steps();
        for (std::size_t i = 0; i < steps.size(); ++i) {
            r.steps[i] = steps[i];
            if (r.steps[i].verdict == ct::Verdict::Running) r.steps[i].verdict = ct::Verdict::Pending;
        }
        r.count = steps.size();
        r.steps[r.count - 1].verdict = ct::Verdict::Pending;   // the power went before the last step had a result
        r.steps[r.count - 1].reason = ct::Reason::None;
        r.has_meta = true; r.meta = g_stub.journal_meta; r.meta.unattended = unattended;
    }
    g_stub.journal_load = true;       // the next boot replays it
    g_stub.journal_metas = g_stub.journal_finishes = g_stub.journal_resumes = 0;
    g_stub.requests = g_stub.releases = 0;
    g_stub.pm.vbus_mv = 5000;
}
// A journaled run resumes on its own options: the replayed options replace the session's default (here Deep, as Settings > Test
// level sets it at boot), so the resumed plan matches the journaled rows, and no retired PD sweep bit comes back.
static void test_an_old_journal_resumes_without_the_default_sweep() {
    interrupted_run(true);
    Ui ui; ui.charger_test_set_level(uint8_t(ct::Level::Deep)); ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(ui.charger_test_selection() & (1u << 31), 0u);
}
// K2_DUMP: the Resume stage while it waits for the charger, charger-powered (self) and host-powered, every rotation. dump_screen()
// checks each for cut and overlapping text.
static void dump_screen(const char* name);
static void test_resume_stage_renders() {
    for (const bool self : {true, false}) for (uint8_t rot = 0; rot < rotations(); ++rot) {
        interrupted_run(self);
        g_stub.self_powered = self; g_stub.pm.vbus_mv = 0;
        Ui ui; ui.init(0); ui.set_rotation(rot, 0); ui.tick(1000);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        char name[32]; std::snprintf(name, sizeof name, "ct_resume_%s_r%u", self ? "self" : "host", unsigned(rot));
        dump_screen(name);
    }
}
// The identity of a charger-powered run (spoof + Ra on CC1, Rd pinned on CC2 by PLUS) is re-armed by the resume.
static void test_resume_rearms_the_cable_identity() {
    interrupted_run(true);
    g_stub.journal.meta.cable_kind = static_cast<uint8_t>(kBuiltin.kind); g_stub.journal.meta.cable_seq = kBuiltin.seq;
    g_stub.spoof_arms = g_stub.ra_ons = 0; g_stub.ra_on = g_stub.spoof_on = false;
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    // The charger asks the cable at its attach, long before the resume gate: the identity and the Ra are on from the boot.
    CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Arm));
    uint32_t now = 1100;
    for (; now <= 2400 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(g_stub.spoof_arms, 1);                   // the resume does not arm it a second time
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
    CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
    CHECK_EQ(g_stub.journal_resumes, 1);
}
// The handover warning (user, 2026-12-10): a run whose PD handover took the K2 down past its reboot budget ends with
// "Rebooted in the handover" in kError where the best line stands; a run without one keeps its best line and no red there.
static unsigned best_line_red() {
    unsigned n = 0;
    for (int y = k2::runlay::kResBestY; y < k2::runlay::kResRule2Y; ++y)
        for (int x = 0; x < LCD_WIDTH; ++x) n += PANEL[y * LCD_WIDTH + x] == kError;
    return n;
}
static void test_a_handover_reboot_takes_the_best_line() {
    static constexpr uint8_t kPdQc2[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::Qc2)};
    interrupted_run(true, kPdQc2);
    auto& r = g_stub.journal;
    size_t last_pd = r.count;
    for (size_t i = 0; i < r.count; ++i)
        if (ct::unit_of(r.steps[i]) == ct::Unit::Pd && r.steps[i].verdict == ct::Verdict::Pending) last_pd = i;
    CHECK_EQ(last_pd < r.count, true);
    r.phase = charger_journal::Phase::Handover; r.phase_index = last_pd;   // the power went in the PD unit's handover ...
    r.attempt_index = size_t(ct::Unit::Pd); r.attempts = uint8_t(ct::kRebootBudget - 1);   // ... once too often: QC2 still runs
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    uint32_t t = 1100;
    for (; t <= 900000 && ui.charger_test_stage() != 6; t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 6);
    settle(ui, t);
    CHECK_EQ(int(ui.charger_test_results().handover().outcome), int(ct::HandoverOutcome::Reboot));
    CHECK_EQ(best_line_red() > 20u, true);
    dump_screen("handover_reboot_results");   // K2_DUMP render
    six_pdo_fixture(); Ui plain; uint32_t u;
    finished_results(plain, u);
    CHECK_EQ(best_line_red(), 0u);
}
// A K2 whose journaled identity cannot be put on at boot (the Ra mode refuses) says so and still resumes: the resume's own
// re-arm tries again once VBUS is steady.
static void test_resume_boot_arm_refused_is_retried_by_the_resume() {
    interrupted_run(true);
    g_stub.journal.meta.cable_kind = static_cast<uint8_t>(kBuiltin.kind); g_stub.journal.meta.cable_seq = kBuiltin.seq;
    g_stub.spoof_arms = g_stub.ra_ons = 0; g_stub.ra_on = g_stub.spoof_on = false;
    g_stub.ra_refuse = true;
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false);   // nothing is left half armed
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Failed));
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    g_stub.ra_refuse = false;
    uint32_t now = 1100;
    for (; now <= 2400 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
}
// A key-mode / inherited-pin boot with an identity selected arms it and puts the Ra on before anything asks the charger.
static void boot_with_selection(bool self_powered, int cc1_mv, bool have_reading) {
    fixture(); g_stub.self_powered = self_powered;
    bootra::note(bootra::Verdict::NotRun);
    if (have_reading) { g_stub.adc = k2::adc::Reading{}; g_stub.adc->cc1_mv = cc1_mv; g_stub.adc->cc2_mv = 900; }
}
static void test_boot_arms_the_selected_identity_when_self_powered() {
    boot_with_selection(true, 3290, true);
    Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
    CHECK_EQ(g_stub.ra_ons, 1);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Arm));
    CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
}
static void test_boot_does_not_arm_without_an_identity_or_when_not_self_powered_or_unsafe() {
    {   // no identity: today's boot
        boot_with_selection(true, 3290, true);
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
        CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NoIdentity));
    }
    {   // a HID-powered boot keeps START's detach / re-attach arming
        boot_with_selection(false, 3290, true);
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
        CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NotSelfPowered));
    }
    {   // the guard cannot be evaluated: no reading, only a selection -> logged, not armed
        boot_with_selection(true, 0, false);
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
        CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NoReading));
    }
    {   // the other line shows no Rp: a cable in between
        boot_with_selection(true, 40, true);
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
        CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Cable));
    }
    {   // the Ra mode refuses (a sink inline, a contract): nothing is left armed
        boot_with_selection(true, 3290, true);
        g_stub.ra_refuse = true;
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.spoof_on, false);
        CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Failed));
    }
}
// The Spoof list with a boot-armed identity and a different pick: the pick wears NEXT, the identity answering now wears
// CURR (the old bug: the ARMED pill stayed on the boot/Tools identity while OFF had the radio). START disarms the old
// identity and arms the pick; with pick Off nothing stays armed. Review shows the pick plain.
static void test_cable_step_next_curr_and_start_takes_over() {
    {   // pick Off: OFF wears NEXT, the boot-armed row CURR; START with Off disarms it
        boot_with_selection(true, 3290, true);
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);   // the saved pick: the PLUS boot arms it
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_arms, 1);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
        cable(ui, 1200); ui.tick(1210); settle(ui, 1210);
        CHECK_EQ(ui.charger_test_stage(), 2); CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow);
        check_row_pill(kBuiltinRow, "ARMED", kCaution, kCautionT, kBuiltinRow);   // pick == armed
        CHECK_EQ(ui.charger_test_set_cable(kOff), true);   // pick Off while the boot identity answers
        ui.tick(1300); settle(ui, 1300);
        CHECK_EQ(ui.charger_test_cursor(), kOffRow);
        check_row_text(kOffRow, "Off (real cable)", kOk, kFocusFill, kOffRow, kNextPillRoom);
        check_row_pill(kOffRow, "NEXT", kOk, kOkT, kOffRow);
        check_row_pill(kBuiltinRow, "CURR", kCaution, kDimT, kOffRow);
        press(ui, Button::Ok, 1400);                    // OK on the Off row: selects and advances to Review
        CHECK_EQ(ui.charger_test_stage(), 4);
        ui.tick(1410); settle(ui, 1410); check_review_spoof("Off", kText);
        start_press(ui, 1500); confirm_press(ui, 1600); // START with Off disarms the boot-armed identity
        CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_disarms, 1); CHECK_EQ(g_stub.spoof_arms, 1);
        CHECK_EQ(ui.charger_test_busy(), true);
        for (uint32_t now = 1700; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.spoof_disarms, 1);
    }
    {   // a different pick: START disarms the old identity and arms the pick
        boot_with_selection(true, 3290, true);
        Ui ui; CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_arms, 1);
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100); settle(ui, 1100);
        cable(ui, 1200); ui.tick(1210); settle(ui, 1210);
        const Choice cuck{Kind::Builtin, 2};            // Xiaomi 6A, row kBuiltinRow + 1
        CHECK_EQ(ui.charger_test_set_cable(cuck), true);
        ui.tick(1300); settle(ui, 1300);
        CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow + 1);
        check_row_pill(kBuiltinRow + 1, "NEXT", kOk, kOkT, kBuiltinRow + 1);
        check_row_pill(kBuiltinRow, "CURR", kCaution, kDimT, kBuiltinRow + 1);
        press(ui, Button::Ok, 1400);                    // OK on the pick: Review
        CHECK_EQ(ui.charger_test_stage(), 4);
        ui.tick(1410); settle(ui, 1410); check_review_spoof(std::string(emrec::builtin_info(2).label), kText);
        start_press(ui, 1500); confirm_press(ui, 1600);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(2), true);
        CHECK_EQ(g_stub.spoof_disarms, 1); CHECK_EQ(g_stub.spoof_arms, 2);   // the old identity went, the pick armed
        CHECK_EQ(ui.charger_test_busy(), true);
        for (uint32_t now = 1700; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.spoof_on, false);               // the run's own arming went with its end
    }
}
// ---- the selection outlives a power cycle ---------------------------------------------------------------------------------
// "Reboot" = a new Ui over the same stub volume (g_stub holds the remembered record, the library and the spoof state).
static void reboot_with(bool self_powered, int cc1_mv = 3290) {
    bootra::note(bootra::Verdict::NotRun);
    g_stub.self_powered = self_powered;
    g_stub.spoof_arms = g_stub.ra_ons = 0; g_stub.ra_on = g_stub.spoof_on = false;   // the K2 lost power: nothing is armed
    g_stub.adc = k2::adc::Reading{}; g_stub.adc->cc1_mv = cc1_mv; g_stub.adc->cc2_mv = 900;
}
static void boot_ui(Ui& ui) { ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); }
// Pick a cable on the K2 (a HID-powered session), unplug, PLUS-boot into the charger: the identity is armed at that boot.
static void test_wizard_pick_survives_a_reboot_and_arms_on_a_self_powered_boot() {
    fixture();
    { Ui ui; open(ui); cable(ui); pick_row(ui, kBuiltinRow); CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true); }
    CHECK_EQ(g_stub.cable_pref == kBuiltin, true);
    CHECK_EQ(g_stub.cable_pref_sets, 1);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);                    // picking only selects
    reboot_with(true);
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);   // the selection is back
    CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Arm));
    CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
    CHECK_EQ(g_stub.cable_pref_sets, 1);                                // reading it back wrote nothing
}
// Tools -> Spoof selects too: its pick is remembered the same way.
static void test_spoof_tool_pick_survives_a_reboot() {
    fixture();
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(ui.push_menu(Menu::Spoof, 2000), true); ui.tick(2050);
        ui.on_button(Button::Plus, ButtonEvent::Short, 2100);          // row 1: the first built-in chip
        ui.on_button(Button::Plus, ButtonEvent::Short, 2110);          // row 2
        ui.on_button(Button::Ok, ButtonEvent::Short, 2200);            // selects and arms
        CHECK_EQ(g_stub.spoof_on, true);
    }
    const Choice second{Kind::Builtin, 2};
    CHECK_EQ(g_stub.cable_pref == second, true);
    CHECK_EQ(g_stub.cable_pref_sets, 1);
    reboot_with(true);
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == second, true);
    CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Arm));
    CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(2), true);
}
// A HID-powered boot gets the selection back but arms nothing: START's own arming stays the only one there.
static void test_hid_powered_boot_restores_the_selection_without_arming() {
    fixture();
    { Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true); }
    reboot_with(false);
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NotSelfPowered));
}
// A saved clone is remembered by its library id; one that is gone by the next boot reads as the default (the EPR spoof, not
// chosen: nothing arms at that boot) and the stale record is removed, so a later clone that takes the number is not picked up
// by accident.
static void test_saved_clone_selection_and_a_clone_that_is_gone() {
    fixture(); g_stub.lib = {saved(1), saved(2)};
    { Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kSaved2), true); }
    CHECK_EQ(g_stub.cable_pref == kSaved2, true);
    reboot_with(true);
    {
        Ui ui; boot_ui(ui);
        CHECK_EQ(ui.charger_test_cable_info().choice == kSaved2, true);
        CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(int(bootra::last()), int(bootra::Verdict::Arm));
    }
    g_stub.lib = {saved(1)}; g_stub.lib_removes++;                      // the clone was deleted over the drive meanwhile
    reboot_with(true);
    const int sets = g_stub.cable_pref_sets;
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == ctcable::kDefaultChoice, true);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);                     // the default is START's: a boot arms nothing for it
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NoIdentity));
    CHECK_EQ(g_stub.cable_pref_set, false);                             // the stale record is gone
    CHECK_EQ(g_stub.cable_pref_clears, 1);
    CHECK_EQ(g_stub.cable_pref_sets, sets);                             // and the default is never written
    reboot_with(true);
    Ui again; boot_ui(again);
    CHECK_EQ(g_stub.cable_pref_clears, 1);                              // a blank volume is stable: no write at the next boot
    CHECK_EQ(g_stub.cable_pref_sets, sets);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
}
// A clone deleted while the K2 runs drops the selection to the default in the list; the record is removed.
static void test_a_clone_deleted_while_running_clears_the_record() {
    fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kSaved1), true);
    CHECK_EQ(g_stub.cable_pref == kSaved1, true);
    g_stub.lib.clear(); g_stub.lib_removes++;
    cable(ui);                                                          // the Spoof list re-reads the library
    CHECK_EQ(ui.charger_test_cable_info().choice == ctcable::kDefaultChoice, true);
    CHECK_EQ(g_stub.cable_pref_set, false);
    CHECK_EQ(g_stub.cable_pref_clears, 1);
}
// A blank volume (nothing ever picked): the dialog, the remote read and START use the EPR spoof, the flash is not written,
// and a self-powered boot arms nothing (the default is START's, only a pick arms at boot).
static void test_blank_volume_defaults_to_the_epr_spoof() {
    fixture(); g_stub.cable_pref_set = false;
    {
        Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_cable_info().choice == ctcable::kDefaultChoice, true);
        CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
        cable(ui);
        CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow);                // the dialog opens on the EPR row
        CHECK_EQ(g_stub.cable_pref_sets + g_stub.cable_pref_clears, 0);  // looking never writes
        CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    }
    reboot_with(true);
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NoIdentity));
    CHECK_EQ(g_stub.cable_pref_sets + g_stub.cable_pref_clears, 0);
}
// An explicit Off pick is a record like any other: it survives a reboot as Off and is not replaced by the default.
static void test_an_explicit_off_pick_stays_off() {
    fixture(); g_stub.cable_pref_set = false;
    { Ui ui; open(ui); cable(ui); pick_row(ui, kOffRow); CHECK_EQ(ui.charger_test_cable_info().choice == kOff, true); }
    CHECK_EQ(g_stub.cable_pref_set, true); CHECK_EQ(g_stub.cable_pref == kOff, true);
    CHECK_EQ(g_stub.cable_pref_sets, 1);
    reboot_with(true);
    Ui ui; boot_ui(ui);
    CHECK_EQ(ui.charger_test_cable_info().choice == kOff, true);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    CHECK_EQ(g_stub.cable_pref_sets, 1); CHECK_EQ(g_stub.cable_pref_clears, 0);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);                // and it can be changed by hand
    CHECK_EQ(g_stub.cable_pref == kBuiltin, true);
}
// START on a blank volume arms the EPR spoof (the Ra guard, the arming and the Ra mode are the ordinary ones for any identity).
static void test_start_on_a_blank_volume_arms_the_epr_spoof() {
    rd_fixture(); g_stub.cable_pref_set = false;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    ui.tick(1300);
    check_review_spoof("EPR 50V 5A", kText);   // the default, by name
    start_press(ui, 1400);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    CHECK_EQ(g_stub.cable_pref_sets, 0);
    confirm_press_nowait(ui, 1400);
    CHECK_EQ(g_stub.cable_pref_sets, 1);   // START with the default on Review is a pick: it is remembered
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(ctcable::kBuiltinKind), true);
    CHECK_EQ(g_stub.ra_on, true);
}
// Id 3 ("OnePlus 100W (mag)") is retired but stays reserved: a remote or resumed 3 is OnePlus 100W (id 4, the last built-in row),
// never Off and never another cable, and what the run records (card kind, remote reply) is the canonical 4.
static void test_the_retired_builtin_id_reads_as_oneplus_100w() {
    rd_fixture(); g_stub.lib = {saved(1)};
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    CHECK_EQ(ui.charger_test_set_cable(Choice{Kind::Builtin, 3}), true);
    const Choice four{Kind::Builtin, 4};
    CHECK_EQ(ui.charger_test_cable_info().choice == four, true);
    cable(ui);
    CHECK_EQ(ui.charger_test_set_cable(kSaved1), true);
    CHECK_EQ(ui.charger_test_set_cable(Choice{Kind::Builtin, 3}), true);   // the cursor follows a remote choice
    CHECK_EQ(ui.charger_test_cursor(), kBuiltinRow + 2);
    press(ui, Button::Ok, 1350);                                           // the pick (on the cursor row) goes on to Review
    CHECK_EQ(ui.charger_test_stage(), 4);
    start_run(ui, 1400);
    CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.spoof_record == emrec::builtin_cable(4), true);
    const auto info = ui.charger_test_cable_info();
    CHECK_EQ(info.run == four, true); CHECK_EQ(info.choice == four, true);
    CHECK_EQ(named(info, "OnePlus 100W"), true);
}
// Flash wear: only a change is written. Repeats, ticks, START's re-selection and a boot that reads the same record cost nothing.
static void test_the_record_is_written_only_when_the_selection_changes() {
    fixture();
    Ui ui; open(ui);
    CHECK_EQ(g_stub.cable_pref_sets, 0);                                // nothing chosen, nothing written
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    cable(ui); pick_row(ui, kBuiltinRow); open_row(ui, kSpoofRow); pick_row(ui, kBuiltinRow);
    for (uint32_t t = 1300; t < 4000; t += 100) ui.tick(t);
    CHECK_EQ(g_stub.cable_pref_sets, 1);
    CHECK_EQ(ui.charger_test_set_cable(Choice{Kind::Builtin, 0}), true);   // the old spelling of the same chip
    CHECK_EQ(g_stub.cable_pref_sets, 1);
    CHECK_EQ(ui.charger_test_set_cable(kOff), true);
    CHECK_EQ(g_stub.cable_pref_sets, 2);
    CHECK_EQ(g_stub.cable_pref == kOff, true);
}
// A refused flash write does not lose the choice for this boot and is tried again with the next selection.
static void test_a_failed_write_is_retried() {
    fixture();
    Ui ui; open(ui);
    g_stub.cable_pref_ok = false;
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    CHECK_EQ(g_stub.cable_pref == kOff, true);
    g_stub.cable_pref_ok = true;
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);                // the same choice again: the record is still stale
    CHECK_EQ(g_stub.cable_pref == kBuiltin, true);
}
// Off is remembered too: after "no identity" the next boot arms nothing.
static void test_off_is_remembered() {
    fixture();
    { Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true); CHECK_EQ(ui.charger_test_set_cable(kOff), true); }
    reboot_with(true);
    Ui ui; boot_ui(ui);
    CHECK_EQ(g_stub.spoof_arms + g_stub.ra_ons, 0);
    CHECK_EQ(int(bootra::last()), int(bootra::Verdict::NoIdentity));
}
static void test_resume_unattended_goes_on_by_itself() {
    interrupted_run(true);
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(ui.charger_test_busy(), false);
    ui.tick(1100);                                    // VBUS is steady for less than the gate: not yet
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    uint32_t now = 1200;
    for (; now <= 2400 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage); // no button was pressed
    CHECK_EQ(ui.charger_test_busy(), true);
    CHECK_EQ(g_stub.journal_resumes, 1);
    for (; now <= 600000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(int(ui.charger_test_results().resumed()), 1);
    CHECK_EQ(g_stub.journal_finishes, 1);
}
// A self-powered K2 that still runs when VBUS goes (a reset normally ends it first) does not finalize the run: the journal stays
// open, the page waits on the resume stage and goes on by itself once VBUS is steady again (hardware 2026-11-06: the finalized
// journal was "stopped (source lost)" with every row skipped).
static void test_self_powered_vbus_loss_keeps_the_journal_open() {
    fixture(); g_stub.self_powered = true;
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    CHECK_EQ(ui.charger_test_busy(), true);
    const auto count_pass = [&] {
        unsigned n = 0;
        for (const auto& s : ui.charger_test_results().steps()) n += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;   // decided (top-down: the stub holds 5 V, the high rows fail first)
        return n;
    };
    uint32_t now = 1500;
    for (; now <= 60000 && count_pass() < 1; now += 100) ui.tick(now);
    CHECK_EQ(count_pass() >= 1, true);
    g_stub.journal_finishes = 0;
    g_stub.pm.vbus_mv = 0;
    for (const uint32_t end = now + 1000; now < end; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Stopped));
    CHECK_EQ(ui.charger_test_results().suspended(), true);
    CHECK_EQ(g_stub.journal_finishes, 0);
    bool pending = false;
    for (const auto& s : ui.charger_test_results().steps()) {
        CHECK_EQ(int(s.reason) != int(ct::Reason::Lost), true);   // nothing is skipped or failed as "source lost"
        pending |= s.verdict == ct::Verdict::Pending;
    }
    CHECK_EQ(pending, true);
    g_stub.pm.vbus_mv = 5000;
    const int resumes = g_stub.journal_resumes;
    for (const uint32_t end = now + 3000; now < end && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(g_stub.journal_resumes, resumes + 1);
    for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(g_stub.journal_finishes, 1);
}
// User decision 2026-11-06: a reboot always resumes by itself, in every power mode (HID-powered too); no OK press anywhere.
// A K2 with no host that booted on a charger's A port (power_source::bus_powered(), no pinned Rd) runs like a self-powered one: the
// run journals itself "self-powered", never detaches (an always-on source would only stall the Detach wait), and a VBUS loss
// suspends it until VBUS is steady again.
static void test_bus_powered_run_behaves_like_self_powered() {
    fixture(); g_stub.bus_powered = true;                 // g_stub.self_powered stays false: no boot key, no pinned Rd
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    CHECK_EQ(ui.charger_test_busy(), true);
    settle_arm(ui, 1400);
    CHECK_EQ(g_stub.journal_meta.unattended, true);
    const auto count_pass = [&] {
        unsigned n = 0;
        for (const auto& s : ui.charger_test_results().steps()) n += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;   // decided (top-down: the stub holds 5 V, the high rows fail first)
        return n;
    };
    uint32_t now = 1500;
    for (; now <= 60000 && count_pass() < 1; now += 100) ui.tick(now);
    CHECK_EQ(count_pass() >= 1, true);
    CHECK_EQ(g_stub.unit_detaches, 0);                    // no detach, so no Detach wait to stall on
    CHECK_EQ(g_stub.unit_holds >= 1, true);
    g_stub.pm.vbus_mv = 0;
    for (const uint32_t end = now + 1000; now < end; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(ui.charger_test_results().suspended(), true);
    g_stub.pm.vbus_mv = 5000;
    g_stub.supply_decided = false;                        // (a reboot into a still-undecided supply waits for the decision)
    for (const uint32_t end = now + 2000; now < end; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    g_stub.supply_decided = true;
    for (const uint32_t end = now + 3000; now < end && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(g_stub.unit_detaches, 0);
}
static void test_resume_after_reboot_never_waits_for_ok() {
    interrupted_run(false);
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(g_stub.journal_resumes, 0);              // not before VBUS has been steady for the gate
    uint32_t now = 1100;
    for (; now <= 2600 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage); // no button was pressed
    CHECK_EQ(g_stub.journal_resumes, 1);
    for (; now <= 600000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
}
// VBUS that never comes back: the Resume stage keeps waiting (no timeout, no OK).
static void test_resume_waits_for_vbus_without_giving_up() {
    interrupted_run(false);
    g_stub.pm.vbus_mv = 0;
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    for (uint32_t now = 1100; now <= 30000; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(g_stub.journal_resumes, 0);
    g_stub.pm.vbus_mv = 5000;
    uint32_t now = 30100;
    for (; now <= 32000 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(g_stub.journal_resumes, 1);
}
static void test_resume_cancelled_by_back_at_boot() {
    interrupted_run(true);
    g_stub.rd_inherited = true;
    Ui ui; ui.init(0, true); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage() == kResumeStage, false);
    for (uint32_t now = 1100; now <= 5000; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.journal_resumes, 0);
    CHECK_EQ(g_stub.journal_finishes, 1);             // the run is closed: the next boot does not find it again
    CHECK_EQ(g_stub.rd_releases, 1);                  // an inherited Rd has no run to serve
    CHECK_EQ(g_stub.requests, 0);
}
// A run that ends is closed in the journal BEFORE its rows are skipped: a reset (or a flash that gives up) in the middle of the
// skip rows must not leave a stopped run that the next boot resumes (hardware 2026-11-07: an old run on the Resume stage).
// The skip rows are not journaled at all any more (nothing drains, a closed run is never resumed): nothing is written after Finish.
static void test_a_final_stop_closes_the_journal_before_it_skips() {
    fixture();
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1500;
    for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.requests, 1);
    CHECK_EQ(g_stub.journal_finishes, 0);             // a run in progress stays open
    // Rows already skipped when the stop comes (the plan's own) may be written ahead of Finish: they were decided before it.
    std::vector<bool> decided;
    for (const auto& s : ui.charger_test_results().steps()) decided.push_back(s.verdict == ct::Verdict::Skip);
    g_stub.journal_skips = g_stub.journal_skips_before_finish = 0;
    g_stub.journal_skip_rows_before_finish.clear();
    press(ui, Button::Back, now);
    for (const uint32_t end = now + 20000; now <= end && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    for (const size_t row : g_stub.journal_skip_rows_before_finish)   // a skip row journaled ahead of Finish was decided before it
        CHECK_EQ(row < decided.size() && decided[row], true);
    CHECK_EQ(g_stub.journal_finishes >= 1, true);
    CHECK_EQ(g_stub.journal_log.back(), 'N');         // Finish is the last journal write: no skip row, pump or drain after it
    CHECK_EQ(g_stub.journal_skips, g_stub.journal_skips_before_finish);   // no Skip row went to the journal after Finish
}
// Quiet rows (hardware 2026-11-08: a UFCS Accept was read 65 ms late behind a 100-200 ms redraw, and a littlefs write masks
// interrupts for a whole erase): while a row is in flight the page writes no journal record and paints no list or footer; the
// records wait for the gap behind the row and none is lost.
static Ui* g_quiet_ui = nullptr;
static bool quiet_probe() { return g_quiet_ui->charger_test_results().quiet(); }
static void test_a_row_in_flight_writes_no_journal_record() {
    fixture();
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_quiet_ui = &ui; g_stub.journal_quiet = quiet_probe;
    uint32_t now = 1500; unsigned quiet_ticks = 0;
    for (; now <= 200000 && ui.charger_test_busy(); now += 100) { ui.tick(now); quiet_ticks += ui.charger_test_results().quiet(); }
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(quiet_ticks > 0, true);                  // the probe saw rows in flight
    CHECK_EQ(g_stub.journal_writes > 0, true);        // the verdicts were journaled...
    CHECK_EQ(g_stub.journal_writes_quiet, 0);         // ...every one of them outside a row
    // Nothing was lost to the deferral: the journal holds the verdict of every row the run decided.
    const auto steps = ui.charger_test_results().steps();
    for (size_t i = 0; i < steps.size(); ++i)
        if (steps[i].verdict != ct::Verdict::Pending)
            CHECK_EQ(i < g_stub.journal_verdicts.size() ? int(g_stub.journal_verdicts[i]) : -1, int(steps[i].verdict));
    g_stub.journal_quiet = nullptr; g_quiet_ui = nullptr;
}
// ---- the run's plan on flash (hardware 2026-11-08: a synchronous 57-row begin held the main loop 1.5-2.2 s with the charger's
// contract up; no GoodCRC, then a hard reset from the source). The plan goes in one file per tick, the Runner waits for it in
// Baseline, and not one flash program lies between Rd going on and the first contract. -----------------------------------
static void two_pdo_charger() {
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
}
static void test_the_plan_is_written_in_pieces_before_the_first_request() {
    fixture(); two_pdo_charger();
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300);
    press(ui, Button::Ok, 1400);
    CHECK_EQ(g_stub.journal_arms, 1);
    CHECK_EQ(g_stub.journal_pumps, 0);                // START itself writes nothing: no flash program in the press
    CHECK_EQ(g_stub.journal_writes, 0);
    uint32_t now = 1500; unsigned ticks = 0, worst = 0;
    for (; now <= 60000 && g_stub.journal_phase_writes < 1; now += 100, ++ticks) {
        const int before = g_stub.journal_writes;
        ui.tick(now);
        worst = std::max<unsigned>(worst, unsigned(g_stub.journal_writes - before));
        if (g_stub.journal_arm_open) CHECK_EQ(g_stub.requests, 0);   // the Runner waits for the header: no request yet
    }
    CHECK_EQ(g_stub.journal_phase_writes >= 1, true);
    CHECK_EQ(worst <= 1u, true);                      // one file per tick, never a batch
    CHECK_EQ(g_stub.journal_pumps > 2, true);         // the plan really went in pieces
    CHECK_EQ(g_stub.journal_writes_in_arm, 0);        // no row, phase or meta record between arm_start and the header
    const auto h = g_stub.journal_log.find('H'), m = g_stub.journal_log.find('M'), f = g_stub.journal_log.find('F');
    CHECK_EQ(h != std::string::npos && m != std::string::npos && f != std::string::npos, true);
    CHECK_EQ(h < m, true);                            // the header is the last file of the plan, the meta follows it
    CHECK_EQ(m < f, true);                            // and the first phase marker (ahead of the first request) follows both
    CHECK_EQ(g_stub.journal_log.compare(0, 1, "A"), 0);
}
// A charger that never leaves the link quiet does not keep the plan off the flash for ever: after kArmWaitMs the pieces go in
// anyway (still one per tick), and until then not one flash program happens on a busy link.
static void test_a_busy_link_defers_the_plan_but_not_for_ever() {
    fixture(); two_pdo_charger();
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    const std::array<uint8_t, 4> body{};
    const auto busy = [&] { pdtrace::rx(0xE0, 0x0001, body); };
    uint32_t now = 1500;
    for (; now < 1400 + 4800; now += 20) { busy(); ui.tick(now); }
    CHECK_EQ(g_stub.journal_pumps, 0);                // PD messages every 20 ms: no flash write
    CHECK_EQ(g_stub.requests, 0);                     // and the Runner still waits in Baseline
    for (; now < 1400 + 9000 && g_stub.journal_arm_open; now += 20) { busy(); ui.tick(now); }
    CHECK_EQ(g_stub.journal_arm_open, false);         // the fall-through wrote it all
    CHECK_EQ(g_stub.journal_pumps > 0, true);
    CHECK_EQ(g_stub.journal_writes_in_arm, 0);
}
// Between the UI ticks the main loop pumps the START's journal (ChargerTestSession::pass, one pump a pass): the arm no longer
// waits a tick per file. A pump over kArmSlowMs, or the last run's drain, falls back to one step per tick; the write gate is unchanged.
static void test_the_arm_is_pumped_between_the_ticks() {
    fixture(); two_pdo_charger(); g_stub.arm_pumps = 6;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    ui.tick(1420);
    const int ticked = g_stub.journal_pumps;
    CHECK_EQ(ticked <= 1, true);
    uint32_t now = 1421;
    for (; now < 1440 && g_stub.journal_arm_open; ++now) {
        const int before = g_stub.journal_pumps;
        ui.charger_test_pass(now);
        CHECK_EQ(g_stub.journal_pumps - before <= 1, true);   // one file per pass
    }
    CHECK_EQ(g_stub.journal_arm_open, false);
    CHECK_EQ(g_stub.journal_pumps, 6);
    CHECK_EQ(g_stub.journal_writes_in_arm, 0);
    CHECK_EQ(g_stub.requests, 0);   // the Runner still runs on its own polls only
    ui.charger_test_pass(now);      // the meta record, then nothing more to pump
    ui.charger_test_pass(now + 1);
    CHECK_EQ(g_stub.journal_log.find('M') != std::string::npos, true);
    CHECK_EQ(g_stub.journal_pumps, 6);
}
static void test_a_slow_pump_goes_back_to_one_a_tick() {
    fixture(); two_pdo_charger(); g_stub.arm_pumps = 6; g_stub.pump_ms = 6;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1420;
    for (unsigned n = 0; n < 40 && g_stub.journal_pumps == 0; ++n, now += 20) ui.tick(now);
    const int slow = g_stub.journal_pumps;
    for (unsigned n = 0; n < 20; ++n) ui.charger_test_pass(++now);
    CHECK_EQ(g_stub.journal_pumps, slow);
    g_stub.pump_ms = 0;
    ui.tick(now += 20);              // a quick pump on the tick: the passes go on again
    CHECK_EQ(g_stub.journal_pumps, slow + 1);
    ui.charger_test_pass(++now);
    CHECK_EQ(g_stub.journal_pumps, slow + 2);
}
static void test_a_pass_keeps_the_write_gate_and_leaves_the_drain_to_the_ticks() {
    fixture(); two_pdo_charger(); g_stub.arm_pumps = 6;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    const std::array<uint8_t, 4> body{};
    for (uint32_t now = 1401; now < 1500; ++now) { pdtrace::rx(0xE0, 0x0001, body); ui.charger_test_pass(now); }
    CHECK_EQ(g_stub.journal_pumps, 0);   // a busy link: not one write
    fixture(); two_pdo_charger(); g_stub.stage_busy = 3;
    Ui ui2; open(ui2); CHECK_EQ(ui2.charger_test_set_units(kPdOnly), true);
    review(ui2); start_press(ui2, 1300); press(ui2, Button::Ok, 1400);
    for (uint32_t now = 1401; now < 1500; ++now) ui2.charger_test_pass(now);
    CHECK_EQ(g_stub.prep_steps, 0);
    CHECK_EQ(g_stub.journal_arms, 0);
}
// The Runner between the ticks: with no further tick, passes alone take the run from one row's request to the next (the hold of a
// PD row, the settle of the 5 V states), and each reads VBUS from the register.
static void test_passes_alone_move_a_running_test_on() {
    fixture(); two_pdo_charger(); g_stub.vbus_ceiling_mv = 36000;   // the source gives what is asked
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1400;
    for (unsigned n = 0; n < 400 && !g_stub.requests; ++n) ui.tick(now += 20);
    CHECK_EQ(g_stub.requests > 0, true);
    const int asked = g_stub.requests;
    for (unsigned n = 0; n < 12; ++n) ui.tick(now += 20);   // the row's level and band come from tick samples
    settle(ui, now);   // no pass polls over a paint in flight
    for (unsigned n = 0; n < 4000 && g_stub.requests == asked; ++n) { fusb302::service(); ui.charger_test_pass(++now); }
    CHECK_EQ(g_stub.requests > asked, true);
}
// The source lists one more PDO right after the plan went to flash (inside the Baseline: the list re-sent after our
// Sink_Capabilities_Extended): the rows are planned again. The new plan goes in as a polled job too (one file per tick, only the
// rows that changed), and it is complete before the phase marker of the first request that relies on it.
static void test_a_replan_is_polled_and_done_before_the_first_phase_marker() {
    fixture(); two_pdo_charger();
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.replan_pumps = 6;
    uint32_t now = 1500;
    for (; now <= 60000 && g_stub.journal_arm_open; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.journal_arm_open, false);
    g_stub.caps.num_pdos = 4; g_stub.caps.pdos[3] = pd::decode_pdo((300u << 10) | 300);   // a new offer: the plan follows the list
    unsigned worst = 0;
    for (; now <= 60000 && g_stub.journal_phase_writes < 1; now += 100) {
        const int before = g_stub.journal_writes;
        ui.tick(now);
        worst = std::max<unsigned>(worst, unsigned(g_stub.journal_writes - before));
    }
    CHECK_EQ(g_stub.journal_replan_starts >= 1, true);
    CHECK_EQ(worst <= 1u, true);
    CHECK_EQ(g_stub.journal_job || g_stub.journal_plan_dirty, false);   // finished in the gaps (nothing drains), never half-written
    CHECK_EQ(g_stub.journal_replans, g_stub.journal_replan_starts - g_stub.journal_cancels);
    const auto r = g_stub.journal_log.rfind('R'), f = g_stub.journal_log.find('F');
    CHECK_EQ(r != std::string::npos && f != std::string::npos && r < f, true);   // the new plan precedes the first phase marker
}
// START and BACK before the plan is on flash: the header was never written, so there is no run to resume and nothing to close.
static void test_a_cancel_during_the_plan_leaves_no_run() {
    fixture(); two_pdo_charger();
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    ui.tick(1500); ui.tick(1600);
    CHECK_EQ(g_stub.journal_arm_open, true);
    CHECK_EQ(g_stub.journal_pumps > 0, true);
    press(ui, Button::Back, 1700);
    uint32_t now = 1800;
    for (; now <= 20000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.journal_cancels, 1);
    CHECK_EQ(g_stub.journal_job, false);
    CHECK_EQ(g_stub.journal_arm_open, false);
    CHECK_EQ(g_stub.journal_metas, 0);
    CHECK_EQ(g_stub.journal_finishes, 0);             // no header on flash: nothing for the next boot to resume or close
    const int pumps = g_stub.journal_pumps;
    for (int i = 0; i < 20; ++i) ui.tick(now += 100);
    CHECK_EQ(g_stub.journal_pumps, pumps);            // the job is gone, nothing keeps writing
}
// START with the last run still on the stage: the chip (and the remote's view) say "Saving last run" while the drain and the
// erases go one per quiet tick; no request and no arm until the stage is clear, then the run arms as usual.
static void test_start_saves_the_last_run_first() {
    fixture(); two_pdo_charger(); g_stub.stage_busy = 30;   // a long drain: the Running screen is in place before it ends
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    CHECK_EQ(g_stub.journal_arms, 0);                 // the stage holds the last run: no arm in the press
    uint32_t now = 1500;
    bool chip = false, view = false;
    for (; now <= 30000 && g_stub.journal_arms == 0; now += 100) {
        ui.tick(now);
        if (g_stub.journal_arms) break;
        chip |= chip_says("Saving last run");
        view |= view_says(ui, "Saving last run");
        if (now == 4000) dump_panel("prep_saving");
        CHECK_EQ(g_stub.requests, 0);
    }
    CHECK_EQ(chip, true);
    CHECK_EQ(view, true);
    CHECK_EQ(g_stub.journal_arms, 1);
    CHECK_EQ(g_stub.prep_steps, 30);                  // one step a tick, Done on the last
    settle_arm(ui, now += 100);
    dump_panel("prep_after_arm");
    for (int i = 0; i < 5; ++i) ui.tick(now += 100);
    CHECK_EQ(chip_says("Saving last run"), false);
    CHECK_EQ(chip_says("Last run not saved"), false);
}
// A drain that fails: the run still starts, and the chip says "Last run not saved" for kPrepNoteMs.
static void test_a_failed_save_of_the_last_run_is_said() {
    fixture(); two_pdo_charger(); g_stub.stage_fail = true;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1500;
    for (; now <= 30000 && g_stub.journal_arms == 0; now += 100) ui.tick(now);
    CHECK_EQ(g_stub.journal_arms, 1);
    bool said = false;
    for (int i = 0; i < 35; ++i) { ui.tick(now += 100); said |= chip_says("Last run not saved"); }
    dump_panel("prep_not_saved");
    CHECK_EQ(said, true);
    for (uint32_t end = now + 2000; now < end; now += 100) ui.tick(now);   // past kPrepNoteMs (4 s from the arm)
    CHECK_EQ(chip_says("Last run not saved"), false);   // the note lapses
}
// BACK while the last run drains: no arm, no run, nothing journaled; the stage drains on at idle.
static void test_a_stop_during_the_save_leaves_no_run() {
    fixture(); two_pdo_charger(); g_stub.stage_busy = 1000;
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    ui.tick(1500); ui.tick(1600);
    CHECK_EQ(g_stub.prep_steps > 0, true);
    press(ui, Button::Back, 1700);
    uint32_t now = 1800;
    for (; now <= 20000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_busy(), false);
    const int steps = g_stub.prep_steps;
    for (int i = 0; i < 20; ++i) ui.tick(now += 100);
    CHECK_EQ(g_stub.prep_steps, steps);               // the page stops stepping the stage
    CHECK_EQ(g_stub.journal_arms, 0);
    CHECK_EQ(g_stub.journal_finishes, 0);
    CHECK_EQ(g_stub.requests, 0);
}
// ---- the Running page in flight: a bounded paint budget, the grid follows the step, a manual scroll holds ----
// An all-tests run (many rows: the verdict grid does not fit its window), started the way the user does and ticked at 100 ms.
static void start_all_run(Ui& ui) {
    fixture();
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
}
static void dump_screen(const char* name);
constexpr int kGridTop = runlay::kCellsY, kGridBottom = runlay::kH;   // Running's cells (the unit's levels)
// The Running cell's outline: a kRunFrame px kFocus rim along the cell's edge. (kFocus is also the amps cyan, so a pixel is not
// enough: text never makes a solid corner whose top and left edges both run 10 px, 2 px deep.) The top-left corners of every
// such rim in the unit row, in reading order.
static std::vector<std::pair<int, int>> running_dots(int x0 = 0, int y0 = kGridTop, int y1 = kGridBottom) {
    std::vector<std::pair<int, int>> out;
    constexpr int t = k2::kit::kRunFrame, run = 10;
    auto on = [](int x, int y) { return x >= 0 && y >= 0 && PANEL[y * LCD_WIDTH + x] == kFocus; };
    for (int y = y0; y + run <= y1; ++y)
        for (int x = x0; x + run <= 224; ++x) {
            if (on(x - 1, y) || on(x, y - 1)) continue;   // a corner, not the middle of an edge
            bool solid = true;
            for (int j = 0; j < t && solid; ++j)
                for (int i = 0; i < run && solid; ++i) solid = on(x + i, y + j) && on(x + j, y + i);
            if (solid) out.emplace_back(x, y);
        }
    return out;
}
// Is a Running cell (the one with the outline) on screen in the cells?
static bool running_cell_visible() { return !running_dots().empty(); }
// The progress bar's filled pixels (kFocus on its middle line, the full width): how far the run has come.
static unsigned run_bar_px() {
    unsigned n = 0;
    for (int x = 0; x < 208; ++x) n += PANEL[(runlay::kBarY + 1) * LCD_WIDTH + x] == kFocus;
    return n;
}
// One text painted over the screen the way the page paints it, compared, undone: does the screen show it there, in that ink?
static bool text_at(const Font& f, int x, int y, std::string_view t, uint16_t ink) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    k2::ContentViewport::Pause direct;   // called from inside a tick too (an engine's start), where a viewport may be mapping
    gfx_text(kContent0, f, int16_t(x), int16_t(y), t, ink, kBg);
    unsigned diff = 0;
    const int w = int(text_width(f, t));
    for (int yy = y; yy < y + f.height; ++yy)
        for (int xx = x; xx < x + w; ++xx) diff += actual[yy * LCD_WIDTH + kOx + xx] != PANEL[yy * LCD_WIDTH + xx];
    std::copy(actual.begin(), actual.end(), g_panel);
    return diff == 0;
}
// Does the Step row name `words` (a stage, a step)? Painted the way the page paints it, in the value column.
static bool chip_says(std::string_view words) {
    const OverlapProbe probe;   // draws on the panel to compare: invisible to the overlap guard
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> actual;
    std::copy_n(g_panel, actual.size(), actual.begin());
    {
        k2::ContentViewport::Pause direct;
        const Font& f = text_cells(words) <= runlay::kStepBigCells ? kSmall : kLabelFont;
        const k2::kit::TextRun run{runlay::kValueX, int16_t(runlay::kStepY + (16 - f.height) / 2), &f, words, kText};
        k2::kit::paint_texts(kContent0, k2::kit::Box{runlay::kValueX, runlay::kStepY, runlay::kValueW, 16}, &run, 1, kBg);
    }
    unsigned diff = 0;
    for (int y = runlay::kStepY; y < runlay::kStepY + 16; ++y)
        for (int x = runlay::kValueX; x < runlay::kValueEnd; ++x) diff += actual[y * LCD_WIDTH + kOx + x] != PANEL[y * LCD_WIDTH + x];
    std::copy(actual.begin(), actual.end(), g_panel);
    return diff == 0;
}
// The Window row's set (font 16, centred in the value column) and the Error row (font 16, left in its kErrCells box).
static bool set_shows(std::string_view set) {
    return text_at(kSmall, runlay::kValueX + (runlay::kValueW - int(text_width(kSmall, set))) / 2, runlay::kSetY, set, kText);
}
static bool err_shows(std::string_view err, uint16_t ink) {
    StrBuf<24> line;
    line.put(err);
    for (int k = int(text_cells(err)); k < runlay::kErrCells; ++k) line.put_char(' ');
    return text_at(kSmall, runlay::kValueX, runlay::kErrY, line.view(), ink);
}
static bool bound_shows(std::string_view t, bool hi, uint16_t ink) {
    return text_at(kLabelFont, hi ? runlay::kValueEnd - int(text_width(kLabelFont, t)) : runlay::kValueX, runlay::kBoundY, t, ink);
}
// The window bar's pass band (rotation 0: logical = panel columns): its first and last kOkT / kOk column, -1 = none.
static std::pair<int, int> bar_band() {
    int lo = -1, hi = -1;
    const int y = runlay::kWinBarY + 1;
    for (int x = runlay::kWinBarX; x < runlay::kWinBarX + runlay::kWinBarW; ++x) {
        const uint16_t p = PANEL[y * LCD_WIDTH + x];
        if (p == kOkT || p == kOk) { if (lo < 0) lo = x; hi = x; }
    }
    return {lo, hi};
}
// The columns of the bar's marks in one ink (their left ends), left first. A band end is one kOk column, a tick
// kit::WindowBar::kTickW, the needle kNeedleW.
static std::vector<int> bar_marks(uint16_t ink) {
    std::vector<int> out;
    const int y = runlay::kWinBarY + 1, end = runlay::kWinBarX + runlay::kWinBarW;
    for (int x = runlay::kWinBarX; x < end;) {
        if (PANEL[y * LCD_WIDTH + x] != ink) { ++x; continue; }
        int e = x;
        while (e < end && PANEL[y * LCD_WIDTH + e] == ink) ++e;
        if (e - x >= k2::kit::WindowBar::kTickW) out.push_back(x);
        x = e;
    }
    return out;
}
static std::string_view handshake_words(int proto);   // below: the words the unit row names a handshake window with
// In flight a tick paints at most the budget: kFlightPx for the items together, kFlightRowPx for the unit row on an otherwise
// idle tick. Between steps (no step in flight) there is no cap. The one exception is the tick that starts a handshake row: it
// also paints the unit row naming the window (kAnnouncePx), which is not counted here.
static void test_a_row_in_flight_paints_inside_the_budget() {
    Ui ui; start_all_run(ui);
    uint32_t now = 1500; unsigned flight_ticks = 0, max_px = 0, settled_ticks = 0, max_settled_px = 0;
    unsigned prev_rev = ~0u, prev_idx = ~0u, same = 0;
    for (; now <= 60000 && ui.charger_test_busy(); now += 100) {
        const unsigned px0 = g_lcd_pixels, starts0 = static_cast<unsigned>(g_stub.fc_starts);
        ui.tick(now);
        // the tick that starts a handshake row also paints the unit row naming it (ChargerTestPage::kAnnouncePx), once
        const unsigned total = g_lcd_pixels - px0;
        const unsigned announce = static_cast<unsigned>(g_stub.fc_starts) != starts0 && !handshake_words(g_stub.fc_proto).empty() ? ChargerTestPage::kAnnouncePx : 0;
        const unsigned px = total > announce ? total - announce : 0;
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || !r.quiet()) { prev_rev = ~0u; same = 0; continue; }
        ++flight_ticks;
        max_px = std::max(max_px, px);
        same = (r.revision() == prev_rev && r.index() == prev_idx) ? same + 1 : 0;
        prev_rev = r.revision(); prev_idx = static_cast<unsigned>(r.index());
        if (same < 20) continue;
        // Twenty ticks into a step the layout and deferred rows have settled; only the hero and clock remain volatile.
        ++settled_ticks; max_settled_px = std::max(max_settled_px, px);
    }
    CHECK_EQ(flight_ticks > 20, true); CHECK_EQ(settled_ticks > 10, true);
    CHECK_EQ(max_px <= static_cast<unsigned>(ChargerTestPage::kFlightRowPx), true);   // a tick never exceeds the tallest row
    CHECK_EQ(max_settled_px <= static_cast<unsigned>(ChargerTestPage::kFlightPx), true);
    std::printf("[flight] ticks=%u max_px=%u settled=%u max_settled_px=%u\n",
                flight_ticks, max_px, settled_ticks, max_settled_px);
}
// The idle hook does not serve an engine window (HS pulses, VOOC slices, UFCS / VIVO frames): there the page paints nothing.
static void test_a_row_in_an_engine_window_paints_nothing() {
    Ui ui; start_all_run(ui);
    uint32_t now = 1500; unsigned blocked = 0, free_px_ticks = 0;
    for (; now <= 40000 && ui.charger_test_busy(); now += 100) {
        g_stub.fc_critical = (now / 1000) % 2 == 0;   // every other second an engine window is open
        const unsigned px0 = g_lcd_pixels;
        const auto starts0 = g_stub.fc_starts;
        ui.tick(now);
        if (ui.charger_test_stage() != kRunningStage || !ui.charger_test_results().quiet()) continue;
        // The tick that starts a handshake row paints the unit row naming it (kAnnouncePx) before the engine starts: the forced
        // window here opens ahead of the start, which a real engine window never does.
        const unsigned announce = g_stub.fc_starts != starts0 && !handshake_words(g_stub.fc_proto).empty() ? ChargerTestPage::kAnnouncePx : 0;
        if (g_stub.fc_critical) {
            ++blocked;
            CHECK_EQ(g_lcd_pixels - px0 <= announce, true);
        }
        else free_px_ticks += g_lcd_pixels != px0;
    }
    g_stub.fc_critical = false;
    CHECK_EQ(blocked > 5, true); CHECK_EQ(free_px_ticks > 0, true);   // the window blocked paints, the rest of the step did not
}
// Every "[CT] gap row=N ... blocked=Mms" line the log holds, by row (the log is emptied, so each tick's lines are read once).
struct GapLine { bool seen = false, has_blocked = false; unsigned blocked = 0; };
static void harvest_gap_lines(std::array<GapLine, 128>& rows) {
    const std::string& log = g_stub.log_text;
    for (size_t at = log.find("[CT] gap row="); at != std::string::npos; at = log.find("[CT] gap row=", at + 1)) {
        const size_t eol = log.find('\n', at);
        const std::string line = log.substr(at, eol == std::string::npos ? std::string::npos : eol - at);
        unsigned row = 0;
        if (std::sscanf(line.c_str(), "[CT] gap row=%u", &row) != 1 || row >= rows.size()) continue;
        rows[row].seen = true;
        const size_t b = line.find("blocked=");
        if (b != std::string::npos && std::sscanf(line.c_str() + b, "blocked=%ums", &rows[row].blocked) == 1) rows[row].has_blocked = true;
    }
    g_stub.log_text.clear();
}
// The page wanted to paint and could not: that continuous time is named per row on the row's `[CT] gap` line, so a freeze the
// operator sees can be read back from the log (hardware 2026-11-11: QC2 1.4 s, QC3 3.1 s, nothing measured it).
static void test_the_gap_line_names_the_blocked_window() {
    Ui ui; start_all_run(ui);
    std::array<GapLine, 128> rows{};
    g_stub.log_text.clear();
    size_t target = ~size_t(0), prev_idx = ~size_t(0); uint32_t first = 0, last_blocked = 0; bool open = false; unsigned expect = 0;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        const auto& r = ui.charger_test_results();
        const bool quiet = ui.charger_test_stage() == kRunningStage && r.quiet();
        if (quiet && r.index() != prev_idx) { prev_idx = r.index(); if (target == ~size_t(0) && prev_idx >= 2 && r.steps()[prev_idx].mv > 5000) { target = prev_idx; first = now + 200; } }
        // Row `target`: an engine window from 200 ms into the row for 300 ms (inside a raised D+/D- row's 500 ms hold, a 5 V row is over by then; this loop reads the
        // index a tick late, so a window cut by the row's end would bill its last tick to the next row).
        g_stub.fc_critical = quiet && r.index() == target && now >= first && now < first + 300;
        const bool was_open = open;
        open = g_stub.fc_critical;
        if (open && !was_open) expect = 0;
        if (open) { expect = now + 100 - first; last_blocked = now; }
        ui.tick(now);
        harvest_gap_lines(rows);
    }
    g_stub.fc_critical = false;
    CHECK_EQ(target != ~size_t(0), true);
    unsigned with_field = 0, seen = 0;
    for (size_t i = 0; i < rows.size(); ++i) {
        if (!rows[i].seen) continue;
        ++seen; with_field += rows[i].has_blocked;
        if (i != target) CHECK_EQ(rows[i].blocked, 0u);   // a row that never wanted to paint in vain reads 0
    }
    CHECK_EQ(seen > 5, true);
    CHECK_EQ(with_field, seen);   // every gap line carries the field
    CHECK_EQ(rows[target].has_blocked, true);
    // The window the page saw: from its first blocked tick to the first free one (tick-sized slack either way).
    CHECK_EQ(rows[target].blocked + 100 >= expect, true);
    CHECK_EQ(rows[target].blocked <= expect + 100, true);
    CHECK_EQ(rows[target].blocked >= 300, true);
    (void)last_blocked;
}
// A row that began and then ended as a skip (the QC2 Class B 20 V wait: "Class A") used to leave no `[CT] gap` line at all, so its
// blocked time was lost. It is logged like any other row that ran.
static void test_a_started_row_that_ends_as_a_skip_still_logs_its_gap() {
    Ui ui; start_all_run(ui);
    std::array<GapLine, 128> rows{};
    g_stub.log_text.clear();
    size_t skipped = ~size_t(0);
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        const auto& r = ui.charger_test_results();
        const bool quiet = ui.charger_test_stage() == kRunningStage && r.quiet();
        const bool b20 = quiet && r.index() < r.steps().size() && r.steps()[r.index()].algorithm == ct::Algorithm::Qc2ClassB;
        if (b20) { g_stub.fc_state = static_cast<int>(k2::fc::State::Failed); skipped = r.index(); }   // the charger stops following
        g_stub.fc_critical = b20;                                                                          // and the page sat blocked
        ui.tick(now);
        harvest_gap_lines(rows);
    }
    g_stub.fc_critical = false;
    CHECK_EQ(skipped != ~size_t(0), true);
    CHECK_EQ(ui.charger_test_results().steps()[skipped].verdict, ct::Verdict::Skip);
    CHECK_EQ(rows[skipped].seen, true);                 // the skipped row that ran has its gap line
    CHECK_EQ(rows[skipped].has_blocked, true);
}
// A screen that stops for the length of a handshake says why first: the Step row names it, painted before the engine starts (never
// inside the window it names), on screen for the whole window, and gone once the window ends. No toast rides over Running for it.
static std::string_view handshake_words(int proto) {
    switch (proto) {
    case int(k2::fc::Proto::Fcp): return "FCP: handshake";
    case int(k2::fc::Proto::Scp): return "SCP: handshake";
    case int(k2::fc::Proto::Vooc): case int(k2::fc::Proto::SuperVooc): case int(k2::fc::Proto::SuperVooc65): return "OPPO: listening";
    case int(k2::fc::Proto::Ufcs): return "UFCS: handshake";
    case int(k2::fc::Proto::Vivo): return "VIVO: handshake";
    default: return {};
    }
}
// footer_says draws the words onto the panel as it compares, so a second look would find its own ink: look without touching.
static bool footer_shows(std::string_view text, uint16_t color) {
    std::array<uint16_t, LCD_WIDTH * LCD_HEIGHT> keep;
    std::copy_n(g_panel, keep.size(), keep.begin());
    const bool shown = footer_says(text, color);
    std::copy_n(keep.begin(), keep.size(), g_panel);
    return shown;
}
static unsigned g_start_calls, g_start_with_words;   // engine starts of a handshake protocol, and how many found the words on screen
static void count_words_at_start(int proto) {
    const auto w = handshake_words(proto);
    if (w.empty()) return;
    ++g_start_calls;
    g_start_with_words += chip_says(w);

}
// The VOOC family is detection only (no voltage asked): its Step row names the unit alone, never a "5V" level (user 2026-12-08).
static void test_the_vooc_chip_names_the_unit() {
  for (int rot = 0; rot < rotations(); ++rot) {
    Ui ui; start_all_run(ui); ui.set_rotation(uint8_t(rot), 1450);
    unsigned seen = 0, bad = 0;
    bool dumped = false;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || g_stub.fc_critical || r.index() >= r.steps().size()) continue;
        const ct::Algorithm a = r.steps()[r.index()].algorithm;
        if (a != ct::Algorithm::Vooc && a != ct::Algorithm::SuperVooc && a != ct::Algorithm::SuperVooc65) continue;
        for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(now += 20);
        if (r.index() >= r.steps().size() || r.steps()[r.index()].algorithm != a) continue;
        ++seen;
        const std::string_view word = a == ct::Algorithm::Vooc ? "VOOC" : a == ct::Algorithm::SuperVooc ? "SVOOC" : "SVOOC65";
        if (rot == 0) bad += !chip_says(word);   // chip_says paints rotation 0
        if (a == ct::Algorithm::SuperVooc65 && !dumped) {   // the widest word, in every rotation
            dumped = true;
            char name[32]; std::snprintf(name, sizeof name, "vooc65_chip_rot%d", rot); dump_screen(name);
        }
    }
    CHECK_EQ(seen > 0, true);
    CHECK_EQ(dumped, true);
    CHECK_EQ(bad, 0u);
  }
}
static void test_a_handshake_window_says_why_the_screen_is_still() {
    Ui ui; start_all_run(ui);
    g_start_calls = g_start_with_words = 0;
    g_stub.fc_open_on_start = true; g_stub.fc_start_hook = count_words_at_start;
    bool seen[11] = {};
    std::string_view words; size_t row = ~size_t(0); uint32_t opened = 0, closed = 0;
    unsigned in_window = 0, with_words = 0, after = 0, after_gone = 0, windows = 0, toasts = 0;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        const auto starts0 = g_stub.fc_starts;
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        const bool quiet = ui.charger_test_stage() == kRunningStage && r.quiet();
        if (g_stub.fc_starts != starts0 && g_stub.fc_critical) {
            opened = now; closed = 0; row = r.index(); words = handshake_words(g_stub.fc_proto); seen[g_stub.fc_proto] = true; ++windows;
        }
        if (g_stub.fc_critical && quiet && !words.empty()) {
            if (now - opened >= 800) { g_stub.fc_critical = false; closed = now; }   // the window ends
            else { ++in_window; with_words += chip_says(words); }
            toasts += ui.context().toast.drawn || !ui.context().toast.view().empty();
        } else if (closed && quiet && r.index() == row && !words.empty() && now - closed <= 500 && now > closed) {
            ++after; after_gone += !chip_says(words);   // the window is over: the row names the unit again
            toasts += ui.context().toast.drawn || !ui.context().toast.view().empty();
        }
    }
    g_stub.fc_critical = false; g_stub.fc_open_on_start = false; g_stub.fc_start_hook = nullptr;
    CHECK_EQ(seen[int(k2::fc::Proto::Fcp)], true); CHECK_EQ(seen[int(k2::fc::Proto::Scp)], true);
    CHECK_EQ(seen[int(k2::fc::Proto::Ufcs)], true);
    CHECK_EQ(seen[int(k2::fc::Proto::Qc2)], false); CHECK_EQ(seen[int(k2::fc::Proto::Qc3)], false);   // the hook serves those: no window, no words
    CHECK_EQ(toasts, 0u);                             // neither in the window nor after it: the chip says it, no pill over the body
    CHECK_EQ(windows > 2, true); CHECK_EQ(in_window > 5, true);
    CHECK_EQ(with_words, in_window);                  // every blocked tick shows the words
    CHECK_EQ(g_start_calls > 2, true);
    CHECK_EQ(g_start_with_words, g_start_calls);      // painted before the engine started, not from inside the window
    CHECK_EQ(after > 0, true); CHECK_EQ(after_gone > 0, true);
}
// The QC2 / QC3 / QC3+ handshake is served from the LCD idle hook (fctrig::service_hs), so its window never stops the page: the
// clock (and the hero, whenever the voltage moves) keeps painting through the first seconds of every QC step. Hardware 2026-11-11:
// the screen froze for 1.4 s (QC2) to 3.1 s (QC3) because the page paid nothing while the engine held the pulse timing.
static void test_the_running_screen_keeps_updating_through_a_qc_handshake() {
    Ui ui; start_all_run(ui);
    g_stub.fc_open_on_start = true;
    bool in_qc = false; uint32_t began = 0; unsigned windows = 0, buckets = 0, dead_buckets = 0, blocked_ticks = 0, bucket_px = 0;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        const auto starts0 = g_stub.fc_starts;
        const unsigned px0 = g_lcd_pixels;
        g_stub.fc_critical = false;   // a window a blocking protocol (FCP, SCP, VOOC...) opened is not this test's business
        ui.tick(now);
        const auto proto = static_cast<k2::fc::Proto>(g_stub.fc_proto);
        const bool qc = proto == k2::fc::Proto::Qc2 || proto == k2::fc::Proto::Qc3 || proto == k2::fc::Proto::Qc3Plus;
        if (g_stub.fc_starts != starts0) { in_qc = qc; began = now; bucket_px = 0; windows += qc; }
        if (!in_qc) continue;
        if (ui.charger_test_stage() != kRunningStage || !ui.charger_test_results().quiet()) { in_qc = false; continue; }
        blocked_ticks += g_stub.fc_critical;
        bucket_px += g_lcd_pixels - px0;
        const uint32_t into = now - began;
        if (into >= 1000 && into % 1000 == 0 && into <= 3000) { ++buckets; dead_buckets += bucket_px == 0; bucket_px = 0; }
    }
    g_stub.fc_critical = false; g_stub.fc_open_on_start = false;
    CHECK_EQ(windows > 2, true); CHECK_EQ(buckets > 2, true);
    CHECK_EQ(blocked_ticks, 0u);      // the engine reports no window the page must wait out
    CHECK_EQ(dead_buckets, 0u);       // and every second of the handshake the screen changed
}
// The grid follows the step under test: the Running cell is on screen a few ticks after every step starts, with no scrolling.
// A Light run plans most of its rows away (advertised PD items are skips from the start): its bar must start at 0 and then only fill
// with the rows that ran, never jump in on the plan-time skips.
static void test_a_light_run_bar_starts_empty_and_only_fills() {
    fixture();
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    unsigned prev = 0, ticks_running = 0; bool first = true, grew = false;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        ui.tick(now);
        if (ui.charger_test_stage() != kRunningStage) continue;
        if (!ui.charger_test_results().quiet()) continue;
        const unsigned px = run_bar_px();
        if (first) { CHECK_EQ(px, 0u); dump_screen("light_start"); first = false; }   // K2_DUMP: the Light run's first screen
        CHECK_EQ(px >= prev, true); grew |= px > prev; prev = px; ++ticks_running;
    }
    CHECK_EQ(ticks_running > 0, true);
    CHECK_EQ(grew, true);
}
// Running shows the unit under test only: its row is the one line of the grid, with the step's cell outlined a few ticks after
// every step starts (the outline moves at once; a new unit's row is one budgeted paint), and the bar starts empty.
static void test_the_unit_row_shows_the_step_under_test() {
    Ui ui; start_all_run(ui);
    uint32_t now = 1500; size_t seen_idx = ~size_t(0); unsigned steps_followed = 0, worst_lag = 0, lag = 0, missed = 0, double_dots = 0;
    bool waiting = false, early_done = false, mid_done = false;
    for (; now <= 400000 && ui.charger_test_busy(); now += 100) {
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage) continue;
        if (r.index() != seen_idx) { seen_idx = r.index(); lag = 0; waiting = true; }
        double_dots += running_dots().size() > 1;
        if (!waiting || !r.quiet()) continue;   // follow what a step in flight shows
        if (running_cell_visible()) {
            waiting = false; ++steps_followed; worst_lag = std::max(worst_lag, lag);
            char name[24]; std::snprintf(name, sizeof name, "flight_step%02zu", r.index());
            dump_screen(name);   // K2_DUMP: the unit row on the step under test, for the design review
            const unsigned total = static_cast<unsigned>(r.steps().size());
            if (!early_done) { CHECK_EQ(run_bar_px(), 0u); dump_screen("follow_early"); early_done = true; }   // the first executed row: the bar starts empty
            if (!mid_done && r.index() >= total / 2) { dump_screen("follow_mid"); mid_done = true; }
        }
        else if (++lag > 8) { ++missed; waiting = false; }   // one budgeted row: never more than 8 ticks
    }
    // A step whose chip the layout merged into one already decided (the same volts at another current) has no cell of its own to
    // light: its row is on screen all the same. Those are the rare ones.
    for (unsigned k = 0; k < 5; ++k) ui.tick(now += 100);
    for (int i = 0; i < 60 && ui.painting(); ++i) ui.tick(now += 20);
    dump_screen("results_end");   // K2_DUMP: the finished run's Results grid, the skipped units struck out
    CHECK_EQ(steps_followed > 5, true); CHECK_EQ(missed * 4 <= steps_followed, true);
    CHECK_EQ(double_dots, 0u);
    std::printf("[flight] unit row on %u steps (%u without a cell of their own), worst lag %u ticks\n", steps_followed, missed, worst_lag);
}
// The pair the user watches: the window line's set and the cells' outline. On every step that moves the target the set names the
// new target within three ticks, and the cells never show two outlines; the error shows only while the step holds, kOk inside
// the window and kError outside. In a run whose rows all pass and in one whose legacy units all fail.
static void window_and_dot_move_together(bool fail_legacy) {
    Ui ui; start_all_run(ui);
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 1000);   // a D+/D- hold long enough to see its repaint (the default ends at once)
    if (fail_legacy) g_stub.fc_start_fail = static_cast<int>(k2::fc::Fail::NoResponse);
    uint32_t now = 1500; size_t prev_idx = ~size_t(0); int prev_mv = -1;
    unsigned moves = 0, label_late = 0, double_dots = 0, ticks = 0, err_checked = 0, err_wrong = 0, lag = 0, held = 0;
    bool want_label = false;
    runview::Bounds want;
    for (; now <= 400000 && ui.charger_test_busy(); now += 100) {
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || r.steps().empty() || r.interlude() != ct::Interlude::None) { prev_idx = ~size_t(0); want_label = false; continue; }
        const size_t at = std::min(r.index(), r.steps().size() - 1);
        const auto& st = r.steps()[at];
        const int mv = static_cast<int>(st.mv);
        ++ticks;
        double_dots += running_dots().size() > 1;
        const ct::PassBand band = r.band_now();
        const bool plain = band.hi >= band.lo && band.centred && !r.sweep_live().active;
        if (prev_idx != ~size_t(0) && at != prev_idx && mv != prev_mv && mv > 0 && plain) {
            ++moves; want_label = true; lag = 0;
            want = {};
            runview::put_bounds(want, mv, band, runview::bounds_as_offsets(st));
        }
        if (want_label && at == prev_idx) {
            if (set_shows(want.set.view())) want_label = false;
            else if (++lag >= 3) { ++label_late; want_label = false; }
        }
        held = r.state() == ct::State::Holding && at == prev_idx ? held + 1 : 0;
        if (!want_label && plain && mv > 0 && r.quiet()) {
            StrBuf<24> err;
            runview::put_err(err, g_stub.pm.vbus_mv - mv);
            if (held >= 2) {   // held: the error green inside the window, red outside (the hold repaints the window at once)
                const int v = g_stub.pm.vbus_mv;
                const uint16_t ink = v >= band.lo && v <= band.hi ? kOk : kError;
                if (!err_shows("\xce\x94", kFaint)) { ++err_checked; err_wrong += !err_shows(err.view(), ink); }   // after the hero's beat
            }
            else if (r.state() == ct::State::Requesting) err_wrong += err_shows(err.view(), kOk) || err_shows(err.view(), kError);
        }
        prev_idx = at; prev_mv = mv;
    }
    g_stub.fc_start_fail = 0;
    CHECK_EQ(ticks > 20, true); CHECK_EQ(moves > 5, true);
    CHECK_EQ(label_late, 0u);
    CHECK_EQ(double_dots, 0u);
    CHECK_EQ(err_wrong, 0u);
    if (!fail_legacy) CHECK_EQ(err_checked > 5, true);
    ct::legacy_tune_reset();
    std::printf("[flight] window+dot (%s): %u ticks, %u target changes, %u late sets, %u double dots, error checked %u, wrong %u\n",
                fail_legacy ? "legacy fails" : "all pass", ticks, moves, label_late, double_dots, err_checked, err_wrong);
}
static void test_the_graph_label_and_the_dot_follow_the_step() {
    window_and_dot_move_together(false);
    window_and_dot_move_together(true);
}
// Hardware 2026-11-21: in a Deep run the QC2 unit's dot sat on its first (5 V) cell while the 9 V and 12 V steps ran. The dot is on
// the cell of the level under test, at every level of the plan (Medium and Deep alike).
static void running_dot_follows_the_qc2_level(ct::Level level) {
    fixture();
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(level)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    unsigned checked = 0, wrong = 0, none = 0, seen_mv = 0;
    for (uint32_t now = 1500; now <= 400000 && ui.charger_test_busy(); now += 100) {
        if (g_stub.fc_proto == int(k2::fc::Proto::Qc2) && g_stub.fc_state == int(k2::fc::State::Active) && g_stub.fc_target_mv > 0) g_stub.pm.vbus_mv = g_stub.fc_target_mv;   // the charger follows the Request
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || r.steps().empty() || r.index() >= r.steps().size() || !r.quiet()) continue;
        const ct::Step& st = r.steps()[r.index()];
        if (st.algorithm != A::Qc2 || st.verdict != ct::Verdict::Running) continue;
        for (int i = 0; i < 8 && ui.painting(); ++i) ui.tick(now += 20);   // the budgeted rows settle
        // The QC2 row's chips, ascending: one per distinct level of the Class A algorithm (Class B 20 V is its own row).
        unsigned lv[8], n = 0;
        for (const auto& x : r.steps())
            if (x.algorithm == A::Qc2 && x.mv) {
                bool have = false;
                for (unsigned k = 0; k < n; ++k) have |= lv[k] == x.mv;
                if (!have && n < 8) lv[n++] = x.mv;
            }
        std::sort(lv, lv + n);
        unsigned cell = 0;
        while (cell < n && lv[cell] != st.mv) ++cell;
        if (cell == n) continue;
        const auto dots = running_dots();
        if (dots.empty()) { ++none; continue; }
        // the cells run the full width, no label strip
        const Surface sub{int16_t(kOx), 0, int16_t(runlay::kW), kTwinContentH};
        const int want_x = k2::kit::result_cell_rect(sub, runlay::kCellsY, 26, int(n), int(cell), k2::kit::kResultLabelMinW).x;
        ++checked; seen_mv |= 1u << (st.mv / 1000 - 1);
        if (dots.size() != 1 || dots[0].first != want_x) ++wrong;
    }
    CHECK_EQ(checked > 3, true);
    CHECK_EQ(seen_mv & (1u << 8), 1u << 8);    // 9 V
    CHECK_EQ(seen_mv & (1u << 11), 1u << 11);  // 12 V
    CHECK_EQ(wrong, 0u);
    (void)none;
}
static void test_the_running_dot_follows_the_qc2_level() {
    running_dot_follows_the_qc2_level(ct::Level::Medium);
    running_dot_follows_the_qc2_level(ct::Level::Deep);
}
static uint32_t grid_labels_hash();
static uint32_t grid_hash() {   // the Step row and the unit's cells
    uint32_t h = grid_labels_hash();
    for (int y = kGridTop; y < kGridBottom; ++y)
        for (int x = 0; x < 224; ++x) h = (h ^ PANEL[y * LCD_WIDTH + x]) * 16777619u;
    return h;
}
// Hardware 2026-11-23 (Baseus 140W): while the PD spec stage swept PPS / AVS the header read "QC2 5V, target 5V" and the outline sat on
// the QC2 5 V chip, because the plan's index already stands on the next unit there. Inside the stage the header names the engine's
// point, the outline is on that level's chip (none for a reset), the gauge target follows it, and the counter holds still.
static uint32_t grid_labels_hash() {   // the Step row: what the run names
    uint32_t h = 2166136261u;
    for (int y = runlay::kStepY; y < runlay::kStepY + 16; ++y)
        for (int x = runlay::kValueX; x < runlay::kValueEnd; ++x) h = (h ^ PANEL[y * LCD_WIDTH + x]) * 16777619u;
    return h;
}
// The SuperVOOC ceiling stage and the identity-probe window sit between two units, with the plan's index on the finished row
// (ceiling) or the next unit's first row (probe window). The header names what the K2 is doing, under the family of the last
// finished row, with no target, dot or gauge band.
static void vooc_detects(int proto);
// rot: the run's rotation; the checks read rotation 0 (K2_DUMP runs 1..3 too, for their renders: a probe is one short window per
// run, so each rotation gets a run of its own rather than a rotation cycled mid-stage).
static void interludes_in_rotation(uint8_t rot) {
    fixture();
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    g_stub.caps.spec_rev = 2; g_stub.caps.epr = true;
    g_stub.vbus_ceiling_mv = 36000; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
    g_stub.caps.num_pdos = 9;
    for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    g_stub.svooc_n_asks = 0;   // the adapter never judges: the ceiling stage runs to its time cap, many ticks long (an instant one is a tick)
    Ui ui; ui.init(0); ui.set_rotation(rot, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.fc_start_hook = vooc_detects;
    auto last_req = g_stub.requests;
    unsigned framed = 0, il_ticks = 0;   // every tick of an interlude, settled or not: no level cell framed (UI_SYSTEM 5.13, no level is asked)
    int probes = g_stub.probes; uint32_t probe_end = 0;   // the charger takes its time over the identity questions
    auto tick = [&](uint32_t t) {
        ui.tick(t);
        if (g_stub.probes != probes) { probes = g_stub.probes; probe_end = t + 700; g_stub.probe.state = pd::ProbeState::Running; }
        if (probe_end && t >= probe_end) { probe_end = 0; g_stub.probe.state = pd::ProbeState::Done; }
        if (g_stub.requests != last_req) { last_req = g_stub.requests; g_stub.sink.accept_at = t; g_stub.sink.ps_rdy_at = t + 5; }
        const ct::Interlude il = ui.charger_test_results().interlude();
        if (!rot && (il == ct::Interlude::Probe || il == ct::Interlude::Ceiling) && ui.charger_test_stage() == kRunningStage) {
            ++il_ticks;
            framed += !running_dots().empty();
        }
    };
    const auto settle = [&](uint32_t& t) { for (int i = 0; i < 64 && ui.painting(); ++i) tick(t += 20); };
    unsigned seen[4] = {}, bad_name = 0, bad_counter = 0, bad_dot = 0, bad_band = 0, bad_phase = 0;
    unsigned bad_window = 0, bad_rot = 0, rot_checked = 0;
    uint32_t window_hash[4] = {};
    // Everything one settled tick of the interlude must show.
    const auto check = [&](ct::Interlude il) {
        const auto& r = ui.charger_test_results();
        const auto name = step_label::interlude_label(il);
        const auto work = result_layout::run_progress(r.steps());
        StrBuf<16> want;
        want.put_u32(work.done).put_char('/').put_u32(work.total);
        bad_name += !chip_says(name.view());     // the unit row's lone cell names the stage
        bad_counter += !counter_says(want.view());
        if (il == ct::Interlude::Probe) {   // Step says "Charger ID", so Phase stays blank (no "Charger ID" twice)
            unsigned ink = 0;
            for (int y = runlay::kPhaseY; y < runlay::kPhaseY + kSmall.height; ++y)
                for (int x = runlay::kValueX; x < runlay::kValueX + runlay::kPhaseCells * kSmall.adv; ++x) ink += g_panel[y * LCD_WIDTH + kOx + x] != kBg;
            bad_phase += ink != 0;
        }
        bad_dot += running_dots(0, 0, runlay::kH).size() != 0;   // no cell's rim, and none on the Step row
        // no empty bar: the probe shows the vSafe5V baseline (4.75 ... 5.00 ... 5.50), the SVOOC ceiling its family's range
        bad_band += bar_band().first < 0;
        bad_band += il == ct::Interlude::Probe ? !bound_shows("4.75", false, kDim) || !bound_shows("5.50", true, kDim) || !set_shows("5.00")
                                               : !bound_shows("4.25", false, kDim) || !bound_shows("12.10", true, kDim);
    };
    int last = 0;
    for (uint32_t now = 1500; now <= 3600000 && ui.charger_test_busy(); now += 100) {
        tick(now);
        const auto& r = ui.charger_test_results();
        const ct::Interlude il = r.interlude();
        if ((il != ct::Interlude::Probe && il != ct::Interlude::Ceiling) || ui.charger_test_stage() != kRunningStage) { last = 0; continue; }
        for (int i = 0; i < 3; ++i) tick(now += 20);   // the page paints what the runner moved to a tick or two later
        settle(now);
        if (r.interlude() != il || ui.painting()) continue;
        ++seen[unsigned(il)];
        if (rot) {   // a render run: the first settled frame of each stage, in this run's rotation
            if (last != int(il) && std::getenv("K2_DUMP")) {
                char nm[40];
                std::snprintf(nm, sizeof nm, "interlude_%s_rot%u", il == ct::Interlude::Ceiling ? "ceiling" : "probe", unsigned(rot));
                dump_screen(nm);
            }
            last = int(il);
            continue;
        }
        check(il);
        // the window holds for the whole interlude: the row labels do not move between its settled ticks
        if (last != int(il)) window_hash[unsigned(il)] = grid_labels_hash();
        else bad_window += grid_labels_hash() != window_hash[unsigned(il)];
        if (last != int(il) && std::getenv("K2_DUMP")) {   // the render, then a trip through the other rotations: the same words after it
            char nm[40];
            std::snprintf(nm, sizeof nm, "interlude_%s_rot0", il == ct::Interlude::Ceiling ? "ceiling" : "probe");
            dump_screen(nm);
            for (uint8_t q = 1; q < 4; ++q) { ui.set_rotation(q, now += 100); tick(now += 100); settle(now); }
            ui.set_rotation(0, now += 100); tick(now += 100);
            settle(now);
            if (r.interlude() == il && !ui.painting()) { ++rot_checked; const unsigned before = bad_name + bad_dot + bad_band; check(il); bad_rot += bad_name + bad_dot + bad_band != before; }
        }
        last = int(il);
    }
    g_stub.fc_start_hook = nullptr;
    if (rot) return;
    CHECK_EQ(seen[unsigned(ct::Interlude::Ceiling)] > 0, true);   // both stages ran, or the checks prove nothing
    CHECK_EQ(seen[unsigned(ct::Interlude::Probe)] > 0, true);
    CHECK_EQ(bad_name, 0u);
    CHECK_EQ(bad_counter, 0u);
    CHECK_EQ(bad_phase, 0u);
    CHECK_EQ(bad_dot, 0u);
    CHECK_EQ(bad_band, 0u);
    CHECK_EQ(bad_window, 0u);
    CHECK_EQ(bad_rot, 0u);
    CHECK_EQ(il_ticks > 20, true); CHECK_EQ(framed, 0u);
    (void)rot_checked;
}
static void test_interludes_name_their_own_activity() { interludes_in_rotation(0); }
// The PD spec stage judges a level point once it has settled the way a row does (Runner::spec_settled): never while an unloaded output
// is still falling to it, green once it has held its band, red once a point that stays out of its band passes the row's Requesting
// timeout. The harness ramps VBUS like an unloaded output (kRampMvPerS, the stub's own jumps undone) through the whole stage, every
// kind (the engine's guard holds the old level while a PPS fall comes down), and holds a point by answering its
// Request late (the engine waits for the Accept; the sink's contract is already Ready), so a fixed point stays on screen long enough to
// check it like a row: the window is its level +- vSrcNew, the PDO's cell framed, the limit shown, the error judged. K2_DUMP: the first
// held point of each kind in all four rotations, spec_stage_<kind>_rot<r> (one point per kind, the same one in every rotation).
static unsigned ink_px(int x0, int y0, int x1, int y1, uint16_t ink) {
    unsigned n = 0;
    for (int y = y0; y < y1; ++y)
        for (int x = x0; x < x1; ++x) n += PANEL[y * LCD_WIDTH + x] == ink;
    return n;
}
// kError on the Window row, the bar (needle) or the Error row (rotation 0).
static unsigned window_red() {
    return ink_px(runlay::kWinBarX, runlay::kSetY, runlay::kValueEnd, runlay::kErrY + kSmall.height, kError);
}
// K2_DUMP: every Running state the view has, in the four rotations: a fixed hold inside and outside its window,
// a PPS and an AVS sweep, a handshake window, the spec stage, the SVOOC ceiling, the identity probe, an EPR AVS hold, and a
// charger that answers no handshake. The source follows each request (the hold-out scene asks 1.5 V below it).
static unsigned g_hs_rot = 0, g_hs_dumped = 0, g_ufcs_dumped = 0, g_oppo_dumped = 0;
static void dump_handshake_at_start(int proto) {
    vooc_detects(proto);
    if (proto == int(k2::fc::Proto::Vooc) && !(g_oppo_dumped >> g_hs_rot & 1u)) {   // the OPPO listening window: its chip
        g_oppo_dumped |= 1u << g_hs_rot;
        char nm[48]; std::snprintf(nm, sizeof nm, "running_oppo_listen_rot%u", g_hs_rot);
        dump_screen(nm);
    }
    if (proto == int(k2::fc::Proto::Ufcs) && !(g_ufcs_dumped >> g_hs_rot & 1u)) {   // the UFCS window: its chip, no pill over the body
        g_ufcs_dumped |= 1u << g_hs_rot;
        char nm[48]; std::snprintf(nm, sizeof nm, "running_ufcs_window_rot%u", g_hs_rot);
        dump_screen(nm);
    }
    if (handshake_words(proto).empty() || (g_hs_dumped >> g_hs_rot & 1u)) return;
    g_hs_dumped |= 1u << g_hs_rot;
    char nm[48]; std::snprintf(nm, sizeof nm, "running_handshake_rot%u", g_hs_rot);
    dump_screen(nm);
}
static void running_states_in(uint8_t rot, bool no_reply) {
    fixture();
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 1000);   // the QC3 hold scene needs a few samples into a D+/D- hold
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    g_stub.caps.spec_rev = 2; g_stub.caps.epr = true;
    g_stub.vbus_ceiling_mv = 36000; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
    g_stub.caps.num_pdos = 9;
    for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    g_stub.svooc_n_asks = 0;
    g_stub.fc_caps.scp = {.min_mv = 3400, .max_mv = 11000, .min_ma = 1000, .max_ma = 4000, .valid = true};   // the SCP sweep's limits
    Ui ui; ui.init(0); ui.set_rotation(rot, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_hs_rot = rot;
    g_stub.fc_start_hook = dump_handshake_at_start;
    if (no_reply) g_stub.fc_start_fail = static_cast<int>(k2::fc::Fail::NoResponse);
    int offset = 0;
    auto last_req = g_stub.requests;
    uint32_t asked_at = 0;   // a Request the next tick answers
    const auto tick = [&](uint32_t t) {
        if (asked_at) { g_stub.sink.accept_at = asked_at; g_stub.sink.ps_rdy_at = asked_at + 5; asked_at = 0; }
        const auto& r = ui.charger_test_results();
        const ctsweep::Live live = r.sweep_live();
        if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
        else if (!r.steps().empty() && r.interlude() == ct::Interlude::None && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                 (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
            g_stub.pm.vbus_mv = r.steps()[r.index()].mv + offset;
        else g_stub.pm.vbus_mv = r.state() == ct::State::Detach ? 0 : 5000;   // the source drops its output on a detach
        ui.tick(t);
        if (g_stub.requests != last_req) { last_req = g_stub.requests; asked_at = t; }
    };
    unsigned done = 0;   // a bit per scene
    const auto scene = [&](unsigned bit, const char* name, uint32_t& t) {
        if (done & bit) return;
        for (int i = 0; i < 64 && ui.painting(); ++i) tick(t += 20);
        if (ui.painting()) return;
        done |= bit;
        char nm[48]; std::snprintf(nm, sizeof nm, "running_%s_rot%u", name, unsigned(rot));
        dump_screen(nm);
    };
    for (uint32_t now = 1500; now <= 3600000 && ui.charger_test_busy(); now += 100) {
        tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || r.steps().empty()) continue;
        const ct::Interlude il = r.interlude();
        const ctsweep::Live live = r.sweep_live();
        const ct::Step& st = r.steps()[std::min(r.index(), r.steps().size() - 1)];
        if (no_reply) {
            if (st.group != ct::Group::Pd && result_layout::run_progress(r.steps()).done > 3) scene(1u, "no_reply", now);
            continue;
        }
        if (il == ct::Interlude::Ceiling) scene(1u << 2, "ceiling", now);
        else if (il == ct::Interlude::Probe) scene(1u << 3, "probe", now);
        else if (il != ct::Interlude::None) continue;
        else if (live.active && live.n >= 12)
            scene(st.group == ct::Group::Scp ? 1u << 11 : st.algorithm == A::Pps ? 1u << 4 : 1u << 5,
                  st.group == ct::Group::Scp ? "sweep_scp" : st.algorithm == A::Pps ? "sweep_pps" : "sweep_avs", now);
        else if (live.active) continue;
        else if (r.state() == ct::State::Holding && st.group == ct::Group::Pd && st.mv == 9000 && !(done & 1u << 6)) {
            for (int i = 0; i < 4; ++i) tick(now += 100);   // a few samples into the hold
            if (r.state() == ct::State::Holding) scene(1u << 6, "hold_in", now);
            offset = -1500;   // the next hold asks 1.5 V below the target
        } else if (offset && r.state() == ct::State::Holding && st.group == ct::Group::Pd && !(done & 1u << 7)) {
            for (int i = 0; i < 4; ++i) tick(now += 100);
            if (r.state() == ct::State::Holding) { scene(1u << 7, "hold_out", now); offset = 0; }
        }
        if (il == ct::Interlude::None && !live.active && r.state() == ct::State::Holding) {
            if (st.algorithm == A::Qc3 && st.mv) {   // a few samples into a QC3 hold
                for (int i = 0; i < 4 && !(done & 1u << 10); ++i) tick(now += 100);
                if (r.state() == ct::State::Holding) scene(1u << 10, "qc3", now);
            }
            if (st.algorithm == A::EprAvs) scene(1u << 8, "epr_avs", now);
        }
    }
    g_stub.fc_start_hook = nullptr; g_stub.fc_start_fail = 0;
    std::printf("[running-states] rot %u%s: scenes 0x%03x\n", unsigned(rot), no_reply ? " no reply" : "", done);
    if (no_reply) CHECK_EQ(done, 1u);
    else CHECK_EQ(done & 0xCFCu, 0xCCCu);   // every scene but the EPR AVS hold (bit 8) came up; no PPS / AVS sweep (bits 4, 5): PD Spec's
    ct::legacy_tune_reset();
}
// The Running view's pass window of a sweep point: +-150 mV for the QC3 sweep (its levels sit up to half a 200 mV pulse off the
// request), +-100 mV for every other sweep.
static void test_qc3_sweep_window_is_150mv() {
    six_pdo_fixture();
    constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Qc3)};
    Ui ui; open(ui); settle(ui, 1050);
    CHECK_EQ(ui.charger_test_set_units(kUnits), true);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    unsigned seen = 0, wrong = 0;
    for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy() && seen < 40; t += 100) {
        const auto& r = ui.charger_test_results();
        const ctsweep::Live live = r.sweep_live();
        if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
        else if (!r.steps().empty() && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                 (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
            g_stub.pm.vbus_mv = r.steps()[r.index()].mv;
        else g_stub.pm.vbus_mv = 5000;
        ui.tick(t);
        const ctsweep::Live now = r.sweep_live();
        const kit::BarModel* m = ui.charger_test_bar();
        if (!m || ui.painting() || !now.active || !now.set_mv || now.set_mv != live.set_mv || m->band_hi < m->band_lo) continue;
        if (m->lo_mv >= now.set_mv || m->hi_mv <= now.set_mv) continue;   // the scale of the point before: latched a beat later
        ++seen;
        wrong += m->band_lo != now.set_mv - 150 || m->band_hi != now.set_mv + 150;
    }
    CHECK_EQ(seen > 10, true);
    CHECK_EQ(wrong, 0u);
}
// The window bar keeps its scale through a row: it rescales only when the row (or interlude) changes, when a walk starts and once when
// its base is reached, never on a reading. A Deep run on the 9-PDO EPR offer, VBUS on every target, and again 1.5 V below them.
static void bar_rescales_by_row(int offset) {
    fixture();
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    g_stub.caps.spec_rev = 2; g_stub.caps.epr = true;
    g_stub.vbus_ceiling_mv = 36000; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
    g_stub.caps.num_pdos = 9;
    for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    Ui ui; ui.init(0); ui.set_rotation(0, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    auto last_req = g_stub.requests;
    uint64_t prev_key = 0;
    unsigned prev_rescales = 0, keys = 0, within = 0, ticks = 0, ends_checked = 0, bad_ends = 0, zoom_checked = 0, bad_zoom = 0;
    for (uint32_t now = 1500; now <= 3600000 && ui.charger_test_busy(); now += 100) {
        const auto& r = ui.charger_test_results();
        const ctsweep::Live live = r.sweep_live();
        if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + offset;
        else if (!r.steps().empty() && r.interlude() == ct::Interlude::None && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                 (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
            g_stub.pm.vbus_mv = int(r.steps()[r.index()].mv) + offset;
        else g_stub.pm.vbus_mv = r.state() == ct::State::Detach ? 0 : 5000;
        ui.tick(now);
        if (g_stub.requests != last_req) { last_req = g_stub.requests; g_stub.sink.accept_at = now; g_stub.sink.ps_rdy_at = now + 5; }
        if (ui.charger_test_stage() != kRunningStage || r.steps().empty()) { prev_key = 0; continue; }
        // a sweep zooms on its set point (user, 2026-11-28): every point is a scale of its own
        const ctsweep::Live l2 = r.sweep_live();
        const uint64_t key = uint64_t(r.index()) << 48 | uint64_t(r.interlude()) << 4 |
                             (l2.active ? 8u | uint64_t(l2.set_mv) << 32 : 0u);
        const unsigned rs = ui.charger_test_bar_rescales();
        ++ticks;
        if (const kit::BarModel *m = ui.charger_test_bar(); m && !ui.painting()) {
            ++ends_checked;
            bad_ends += m->hi_mv <= m->lo_mv;
            if (l2.active && l2.set_mv) {   // the window around the point, the +-100 mV bracket readable: never the whole range
                ++zoom_checked;
                bad_zoom += m->hi_mv - m->lo_mv > 1000 || m->lo_mv >= l2.set_mv || m->hi_mv <= l2.set_mv;
            }
        }
        if (key != prev_key) ++keys;
        // a sweep point's scale follows its latched set point a beat later (the zoom check covers sweeps)
        else within += rs != prev_rescales && !l2.active;
        prev_key = key; prev_rescales = rs;
    }
    std::printf("[bar] offset %d: %u ticks, %u row keys, %u rescales, %u within a row\n", offset, ticks, keys, prev_rescales, within);
    CHECK_EQ(ticks > 100, true);
    CHECK_EQ(prev_rescales > 5, true);
    CHECK_EQ(prev_rescales <= keys, true);
    CHECK_EQ(within, 0u);
    std::printf("[bar] offset %d: scales checked on %u ticks, %u wrong\n", offset, ends_checked, bad_ends);
    CHECK_EQ(ends_checked > 100, true);
    CHECK_EQ(bad_ends, 0u);
    std::printf("[bar] offset %d: sweep zoom checked on %u ticks, %u wrong\n", offset, zoom_checked, bad_zoom);
    CHECK_EQ(bad_zoom, 0u);   // (the zoom count was the PD sweeps'; the SCP sweep's live bar is checked when it shows)
}
static void test_the_bar_rescales_only_at_a_row_change() { bar_rescales_by_row(0); bar_rescales_by_row(-1500); }
// The window line on real Deep rows: a fixed row's bounds are absolute volts ("8.55" ... "9.45"), a PPS / AVS row's are offsets
// ("-0.xx" / "+0.xx"); held inside its window both bounds stay kDim and the error kOk; held 1.5 V below, the low bound and the
// error turn kError. VOOC's range row shows its bounds alone.
static void window_on_real_rows(int offset) {
    fixture();
    ct::legacy_tune_set(uint8_t(ct::LegacyKnob::HoldMs), 1000);   // the whole hold: the line needs a few 100 ms samples to settle
    constexpr uint32_t kOffer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    g_stub.caps.spec_rev = 2; g_stub.caps.epr = true;
    g_stub.vbus_ceiling_mv = 36000; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
    g_stub.caps.num_pdos = 9;
    for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(kOffer[i]);
    Ui ui; ui.init(0); ui.set_rotation(0, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    auto last_req = g_stub.requests;
    unsigned fixed = 0, prog = 0, bad = 0, held = 0;
    size_t prev = ~size_t(0), done_at = ~size_t(0);
    for (uint32_t now = 1500; now <= 3600000 && ui.charger_test_busy(); now += 100) {
        const auto& r = ui.charger_test_results();
        if (!r.steps().empty() && r.interlude() == ct::Interlude::None && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
            (r.state() == ct::State::Requesting || r.state() == ct::State::Holding) && !r.sweep_live().active)
            g_stub.pm.vbus_mv = int(r.steps()[r.index()].mv) + offset;
        else g_stub.pm.vbus_mv = r.state() == ct::State::Detach ? 0 : 5000;
        ui.tick(now);
        if (g_stub.requests != last_req) { last_req = g_stub.requests; g_stub.sink.accept_at = now; g_stub.sink.ps_rdy_at = now + 5; }
        if (ui.charger_test_stage() != kRunningStage || r.steps().empty() || r.interlude() != ct::Interlude::None ||
            r.sweep_live().active || r.index() >= r.steps().size()) { held = 0; continue; }
        const ct::Step& st = r.steps()[r.index()];
        held = r.state() == ct::State::Holding && r.index() == prev ? held + 1 : 0;
        prev = r.index();
        const ct::PassBand b = r.band_now();
        if (held < 2 || done_at == r.index() || !st.mv || b.hi < b.lo || !b.centred || ui.painting()) continue;
        if (err_shows("\xce\x94", kFaint) && held < 10) continue;   // the error waits for the hero's beat on the new step
        done_at = r.index();
        const bool offs = runview::bounds_as_offsets(st);
        runview::Bounds bd; runview::put_bounds(bd, int(st.mv), b, offs);
        const int v = g_stub.pm.vbus_mv, sd = runview::side(v, b);
        StrBuf<16> err; runview::put_err(err, v - int(st.mv));
        const bool lo_ok = bound_shows(bd.lo.view(), false, sd < 0 ? kError : kDim), hi_ok = bound_shows(bd.hi.view(), true, sd > 0 ? kError : kDim);
        const bool form = offs ? bd.lo.view()[0] == '-' && bd.hi.view()[0] == '+' : bd.lo.view()[0] != '-' && bd.hi.view()[0] != '+';
        bad += !lo_ok || !hi_ok || !form || !set_shows(bd.set.view()) || !err_shows(err.view(), sd ? kError : kOk);
        if (offset && !sd) ++bad;   // 1.5 V below is out of every window
        (offs ? prog : fixed) += 1;
    }
    std::printf("[window] offset %d: %u fixed rows, %u PPS/AVS rows, %u wrong\n", offset, fixed, prog, bad);
    CHECK_EQ(fixed > 3, true); CHECK_EQ(prog > 0, true);
    CHECK_EQ(bad, 0u);
    ct::legacy_tune_reset();
}
static void test_the_window_line_on_real_rows() { window_on_real_rows(0); window_on_real_rows(-1500); }
// Without K2_DUMP: the rotation-0 walk alone, for its pixel checks (the limit cell of a step with no announced limit stays blank).
static void test_running_states_checks() {
    if (!std::getenv("K2_DUMP")) running_states_in(0, false);
}
static void test_running_states_in_four_rotations() {
    if (!std::getenv("K2_DUMP")) return;
    g_hs_dumped = 0;
    for (uint8_t rot = 0; rot < rotations(); ++rot)
        for (const bool no_reply : {false, true})
            if (wide_run() || rot == no_reply) running_states_in(rot, no_reply);   // quick: upright, and scaled without a reply
}
// Running has nothing to scroll: + and - change nothing on screen (the strip shows them blank).
static void test_plus_and_minus_leave_running_as_it_is() {
    Ui ui; start_all_run(ui);
    unsigned presses = 0, moved = 0;
    for (uint32_t now = 1500; now <= 200000 && ui.charger_test_busy() && presses < 6; now += 100) {
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || !r.quiet() || r.index() < 6 || ui.painting()) continue;
        const uint32_t before = grid_hash();
        press(ui, presses % 2 ? Button::Plus : Button::Minus, now);
        moved += grid_hash() != before && r.quiet();
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        ++presses;
        now += 3000;
    }
    CHECK_EQ(presses, 6u);
    CHECK_EQ(moved, 0u);
}
// The VBUS digits repaint at most twice a second while a step is in flight (the reading flickers every tick here).
static void test_the_hero_repaints_at_most_twice_a_second() {
    Ui ui; start_all_run(ui);
    const auto hero_hash = [] {
        uint32_t h = 2166136261u;
        for (int y = runlay::kHeroY; y < runlay::kHeroY + 30; ++y)
            for (int x = runlay::kValueX - 20; x < runlay::kHeroRight; ++x) h = (h ^ PANEL[y * LCD_WIDTH + x]) * 16777619u;
        return h;
    };
    uint32_t last_change = 0, prev = 0, worst = ~0u;
    unsigned changes = 0;
    const int base = g_stub.pm.vbus_mv;
    for (uint32_t now = 1500; now <= 60000 && ui.charger_test_busy(); now += 100) {
        g_stub.pm.vbus_mv = base + int(now / 100 % 2) * 130;
        ui.tick(now);
        const auto& r = ui.charger_test_results();
        if (ui.charger_test_stage() != kRunningStage || !r.quiet()) { prev = 0; continue; }
        const uint32_t h = hero_hash();
        if (prev && h != prev) {
            if (last_change) worst = std::min(worst, now - last_change);
            last_change = now; ++changes;
        }
        prev = h;
    }
    g_stub.pm.vbus_mv = base;
    CHECK_EQ(changes > 10, true);
    CHECK_EQ(worst >= ChargerTestPage::kHeroMs, true);
    std::printf("[flight] hero: %u repaints, closest two %u ms apart\n", changes, worst);
}
// ---- the resume on a K2 that nothing but the host powers: a USB-C source never turns VBUS on without an Rd ----
// A plain HID-powered boot is passive (no Rd), so the Resume stage presents it the way START does, then resumes once VBUS has
// been steady. (Hardware 2026-11-07, Baseus 70W on the top plug: "Waiting for stable 5V" forever.)
static void hid_interrupted_run(bool unattended) {
    interrupted_run(unattended);
    g_stub.self_powered = false; g_stub.bus_powered = false; g_stub.supply_decided = true;
    g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
}
static void set_lines(int cc1, int cc2) { k2::adc::Reading r{}; r.cc1_mv = cc1; r.cc2_mv = cc2; g_stub.adc = r; }
// One step per 20 ms with the PD engine's service(), until the stage leaves Resume (or `end`).
static uint32_t resume_run_out(Ui& ui, uint32_t now, uint32_t end) {
    for (; now <= end && ui.charger_test_stage() == kResumeStage; now += 20) { fusb302::service(); ui.tick(now); }
    return now;
}
static void test_resume_host_powered_presents_rd() {
    hid_interrupted_run(true);
    static bool rd_at_scan; rd_at_scan = true; g_stub.on_scan = [] { rd_at_scan = g_stub.rd_run; };
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(g_stub.rd_run, true);                    // no Rd on the line, so a charger never turns VBUS on: the resume presents it
    CHECK_EQ(g_stub.scans, 1); CHECK_EQ(rd_at_scan, false);   // the cable's e-marker is read first, as START does on a dead line
    CHECK_EQ(g_stub.journal_resumes, 0);              // not before VBUS has been steady
    resume_run_out(ui, 1020, 8000);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(g_stub.journal_resumes, 1);
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.pm.vbus_mv, 5000);
}
// BACK ends the wait for the charger: results kept, the journal closed, the Rd dropped and never presented again.
static void test_resume_host_powered_back_drops_the_rd() {
    hid_interrupted_run(true);
    g_stub.vbus_on_rd = false;                        // the charger never answers
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    resume_run_out(ui, 1020, 3000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    CHECK_EQ(g_stub.rd_run, true);
    press(ui, Button::Back, 3100);
    CHECK_EQ(ui.charger_test_stage() == kResumeStage, false);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.journal_finishes, 1);
    for (uint32_t now = 3120; now <= 6000; now += 20) { fusb302::service(); ui.tick(now); }
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(g_stub.journal_resumes, 0);
}
// Self-powered and bus-powered boots keep today's resume: nothing of ours goes on the line.
static void test_resume_self_and_bus_powered_present_no_rd() {
    interrupted_run(true);                            // self-powered (the Rd is pinned by the boot keys), VBUS up
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0);
        resume_run_out(ui, 1020, 3000);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    interrupted_run(false);
    g_stub.self_powered = false; g_stub.bus_powered = true;   // an A-port charger through an A-to-C cable
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0);
        resume_run_out(ui, 1020, 3000);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    hid_interrupted_run(true);                        // a host-powered K2 whose VBUS is already up (a charger that needs no Rd)
    g_stub.pm.vbus_mv = 5000; g_stub.vbus_on_rd = false;
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0);
    }
}
// The supply is not known yet (the host window is open): no Rd until it is decided; a sink inline never gets one.
static void test_resume_host_powered_refusals() {
    hid_interrupted_run(true);
    g_stub.supply_decided = false;
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        resume_run_out(ui, 1020, 3000);
        CHECK_EQ(g_stub.rd_run_changes, 0);
        g_stub.supply_decided = true;
        resume_run_out(ui, 3020, 3100);
        CHECK_EQ(g_stub.rd_run, true);
    }
    hid_interrupted_run(true);
    g_stub.inl = true; g_stub.link_inline = true;     // a live sink inline: 500 mA flowing on a part-way VBUS, the link latches it
    g_stub.pm.vbus_mv = 3000; g_stub.pm.current_ma = 500;
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        resume_run_out(ui, 1020, 6000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.scans, 0); CHECK_EQ(g_stub.ra_ons, 0);
    }
}
// A journaled identity is armed (Ra on CC1) before the Rd, and only for a charger directly on the plug (the Ra guard reads the
// lines first, K2 passive). Through a cable nothing is armed and no Rd goes on; the resume keeps waiting.
static void test_resume_host_powered_identity_follows_the_guard() {
    const auto setup = [] {
        hid_interrupted_run(true);
        g_stub.journal.meta.cable_kind = static_cast<uint8_t>(kBuiltin.kind); g_stub.journal.meta.cable_seq = kBuiltin.seq;
        g_stub.spoof_arms = g_stub.ra_ons = 0; g_stub.ra_on = g_stub.spoof_on = false;
    };
    setup();
    set_lines(3300, 3300);                            // a receptacle charger: Rp on both lines
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        resume_run_out(ui, 1020, 8000);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
        CHECK_EQ(g_stub.rd_run, true); CHECK_EQ(g_stub.scans, 0);   // the identity answers: no e-marker scan with our VCONN
        CHECK_EQ(ui.charger_test_cable_info().run == kBuiltin, true);
        CHECK_EQ(g_stub.journal_resumes, 1);
    }
    setup();
    set_lines(3300, 0);                               // one Rp: a cable in between
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        resume_run_out(ui, 1020, 8000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run_changes, 0);
        CHECK_EQ(g_stub.journal_resumes, 0);
        set_lines(3300, 3300);                        // replugged straight into the top plug: it goes on by itself
        resume_run_out(ui, 8020, 14000);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.rd_run, true);
    }
}
// The replayed journal (~2.6 KB) is transient: it lives in the scratch arena for the duration of boot_restore() only, and a
// pending resume keeps just what it copied out (the Runner's steps, options, cable). Nothing holds the arena afterwards, so
// emlib / msc / transcap / the Black Box can lease it while the Resume stage waits.
static void test_resume_replay_is_transient_scratch() {
    using namespace k2;
    interrupted_run(false);
    {
        Ui ui; ui.init(0); ui.set_rotation(0, 0);
        CHECK_STR(g_stub.journal_load_owner ? g_stub.journal_load_owner : "(none)", "cjrn.boot");   // load() ran under the boot lease ...
        CHECK_EQ(g_stub.journal_load_in_arena, true);        // ... into the arena itself, not a static
        CHECK_EQ(scratch::held(), false);                    // released again before the page waits
        ui.tick(1000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        {   // the arena is free for its other users while the resume is pending, and they may scribble all over it
            scratch::Lease l("test.other");
            std::memset(scratch::arena(), 0xEE, scratch::kSize);
        }
        for (uint32_t now = 1100; now <= 2600; now += 100) ui.tick(now);   // the auto-resume still has every step it needs
        CHECK_EQ(ui.charger_test_stage() != kResumeStage, true);
        CHECK_EQ(int(ui.charger_test_results().steps().size()) == int(g_stub.journal.count), true);
        CHECK_EQ(g_stub.journal_resumes, 1);
    }
    // BACK held at boot (nothing to resume): the lease is gone too, and the closing finish() ran outside it.
    interrupted_run(true);
    {
        Ui ui; ui.init(0, true);
        CHECK_EQ(scratch::held(), false);
        CHECK_EQ(g_stub.journal_finishes, 1);
    }
}
static void test_no_journal_releases_an_inherited_rd() {
    fixture(); g_stub.rd_inherited = true; g_stub.self_powered = true;
    Ui ui; ui.init(0);
    CHECK_EQ(g_stub.rd_releases, 1);
}
// ---- the Ra guard: a spoof needs the charger directly on the plug (include/k2/pd/ra_guard.hpp) ----
static void dump_screen(const char* name) {   // $K2_DUMP/k2_<name>.panel (240x240 RGB565 LE; tools/panel2png.py)
    k2::trunc::context(name);
    k2::trunc::settled();   // every dumped screen is a settled frame: overlapping text fails the run
    const char* dir = std::getenv("K2_DUMP");
    if (!dir) return;
    const std::string path = std::string(dir) + "/k2_" + name + ".panel";
    if (FILE* f = std::fopen(path.c_str(), "wb")) { std::fwrite(g_panel, 2, LCD_WIDTH * LCD_HEIGHT, f); std::fclose(f); }
}
static void set_cc(int cc1, int cc2) { k2::adc::Reading r{}; r.cc1_mv = cc1; r.cc2_mv = cc2; g_stub.adc = r; }
// From Review: open the identity list, pick `row` (which returns to Review), START's two OKs (the lines read cc1 / cc2 all
// along). The guard speaks on the second one: a refusal opens the Refuse stage, otherwise the identity is armed and START sits
// in Waiting (a charger that is not up yet) or the run has begun (VBUS already up). The wait is not run out here.
static void pick_and_start(Ui& ui, int row, uint32_t now) {
    open_row(ui, kSpoofRow, now); pick_row(ui, row, now);
    start_press(ui, now + 100); confirm_press_nowait(ui, now + 100);
}
static void pick_builtin(Ui& ui, uint32_t now = 1300) { pick_and_start(ui, kBuiltinRow, now); }
static void nothing_armed() {
    CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.rd_run_changes, 0); CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.scans, 0);
}
static void test_ra_guard_refuses_a_cable() {
    for (const auto& lines : {std::pair{3300, 0}, std::pair{0, 3300}, std::pair{3300, 1707}, std::pair{3300, 320}}) {
        // Rp on ONE line: a cable in between. The spoof is refused before anything is armed; the dialog says why.
        rd_fixture(); set_cc(lines.first, lines.second);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); CHECK_EQ(ui.charger_test_cursor(), 0);
        CHECK_EQ(ui.list_state().count, 2);              // Start anyway, Start, skip spoof
        nothing_armed();
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
        ui.tick(1500); settle(ui, 1500);
        check_row_text(0, "Start anyway", kCaution, kFocusFill, -1, 150, kRefuseY, kit::text_x(false));
        check_row_text(1, "Start, skip spoof", kText, kBg, -1, 150, kRefuseY, kit::text_x(false));
        if (lines.first == 3300 && lines.second == 0) dump_screen("ra_guard_refuse");   // K2_DUMP: the screen for the design review
        move(ui, 5, 1600);                               // the cursor stops on the last answer
        CHECK_EQ(ui.charger_test_cursor(), 1);
        const unsigned pref_sets = g_stub.cable_pref_sets;
        press(ui, Button::Ok, 1800);                     // OK on "Start, skip spoof": the plain START, no spoof, no Ra
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0);
        CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
        CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);   // the stored pick is untouched, not OFF
        CHECK_EQ(g_stub.cable_pref_sets, pref_sets);                     // /cable.cfg was not rewritten
    }
    { // BACK leaves the refusal (there is no Cancel row any more); "Start, skip spoof" starts without the identity
        rd_fixture(); set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage);
        press(ui, Button::Back, 1600);
        CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed();
        CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
        pick_builtin(ui, 1700);
        move(ui, 2, 1800); CHECK_EQ(ui.charger_test_cursor(), 1);   // the cursor stops on the last answer
        press(ui, Button::Ok, 1900);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
        CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    }
    { // nothing on either line: no charger waiting, same refusal
        rd_fixture(); set_cc(0, 0);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); nothing_armed();
    }
    { // a saved clone is refused the same way
        rd_fixture(); g_stub.lib = {saved(1)}; set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        pick_and_start(ui, kSavedRow, 1300);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); nothing_armed();
    }
    { // "Start anyway": the identity runs armed against the refused reading, the reading goes on the card
        rd_fixture(); set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); CHECK_EQ(ui.charger_test_cursor(), 0);
        press(ui, Button::Ok, 1800);
        CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_ons, 1);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    }
}
// The Refuse stage's wording: the alert band says "Cable connected", the two lines below say the spoof won't reach
// the charger, and the two options are "Start anyway" and "Start, skip spoof" (BACK returns to Review, there is no
// Cancel row). "Start, skip spoof" runs without the identity but leaves the stored pick (/cable.cfg) alone.
static void test_refuse_stage_wording_and_skip_spoof_keeps_the_pick() {
    rd_fixture(); set_cc(3300, 0);
    Ui ui; open(ui); review(ui);
    pick_builtin(ui);
    CHECK_EQ(ui.charger_test_stage(), kRefuseStage); CHECK_EQ(ui.charger_test_cursor(), 0);
    ui.tick(1500); settle(ui, 1500);
    check_text_at(kMid, kit::kBodyY + (kit::kAlertH - kMid.height) / 2, "Cable connected", kBg, kCaution, 26);   // the alert band's word
    check_text_at(kSmall, kRefuseY - 46, "the spoof won't reach", kText, kBg, 6);   // the two explanation lines
    check_text_at(kSmall, kRefuseY - 26, "the charger.", kText, kBg, 6);
    CHECK_EQ(ui.list_state().count, 2);
    check_row_text(0, "Start anyway", kCaution, kFocusFill, -1, 150, kRefuseY, kit::text_x(false));
    check_row_text(1, "Start, skip spoof", kText, kBg, -1, 150, kRefuseY, kit::text_x(false));
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    const unsigned pref_sets = g_stub.cable_pref_sets;
    move(ui, 1, 1700);                               // the cursor on "Start, skip spoof"
    press(ui, Button::Ok, 1800);                     // "Start, skip spoof": this run without the identity
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);      // the run carries no identity
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);   // the stored pick is unchanged
    CHECK_EQ(g_stub.cable_pref_sets, pref_sets);                   // /cable.cfg was not rewritten
    CHECK_EQ(g_stub.cable_pref == kBuiltin, true);
    // BACK on a fresh refusal returns to Review, nothing armed, the pick intact
    rd_fixture(); set_cc(3300, 0);
    Ui ui2; open(ui2); review(ui2);
    pick_builtin(ui2, 2000);
    CHECK_EQ(ui2.charger_test_stage(), kRefuseStage);
    press(ui2, Button::Back, 2100);
    CHECK_EQ(ui2.charger_test_stage(), 4); nothing_armed();
    CHECK_EQ(ui2.charger_test_cable_info().choice == kBuiltin, true);
}
// A spoof chosen on a pulsing USB-A port (pattern usb-a-sink-probe-pulse; user 2026-12-18): START warns before anything is armed,
// in the "Cable connected" style with its two choices, and logs the line ct_start prints for its exit 6. The lines read a direct
// receptacle here, so the pulse alone makes the warning.
static void test_spoof_on_a_pulsing_port_warns() {
    const auto latched = [](Ui& ui) {
        fixture(); g_stub.vbus_on_rd = true; set_cc(3300, 3300); pulse_to(1000);
        open(ui); review(ui);
        pulse_ticks(ui, 1200, 4300);
        pulse_to(4300);
        g_stub.log_text.clear();
    };
    { // the warning, then "Start, skip spoof": the run without the identity, the stored pick kept
        Ui ui; latched(ui);
        pick_builtin(ui, 4300);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); CHECK_EQ(ui.charger_test_cursor(), 1);   // on the advised choice
        nothing_armed();
        CHECK_EQ(g_stub.log_text.find("[TEST] spoof refused: VBUS pulses, a USB-A port") != std::string::npos, true);
        CHECK_EQ(ui.charger_test_view().topology, uint8_t(raguard::Topology::CableSingleCc));
        ui.tick(4500); settle(ui, 4500);
        check_text_at(kMid, kit::kBodyY + (kit::kAlertH - kMid.height) / 2, "USB-A port", kBg, kCaution, 26);
        check_text_at(kSmall, kRefuseY - 46, "USB-A has no e-marker.", kText, kBg, 6);
        check_text_at(kSmall, kRefuseY - 26, "The spoof won't apply.", kText, kBg, 6);
        CHECK_EQ(footer_says("Skip spoof on USB-A", kCaution), true);
        check_row_text(0, "Start anyway", kCaution, kBg, -1, 150, kRefuseY, kit::text_x(false));
        check_row_text(1, "Start, skip spoof", kText, kFocusFill, -1, 150, kRefuseY, kit::text_x(false));
        dump_screen("pulse_spoof_refuse_rot0");   // K2_DUMP: the warning for the design review, all four rotations
        for (uint8_t rot = 1; rot < rotations(); ++rot) {
            char name[32]; std::snprintf(name, sizeof name, "pulse_spoof_refuse_rot%u", unsigned(rot));
            ui.set_rotation(rot, 4500); settle(ui, 4500); dump_screen(name);
        }
        ui.set_rotation(0, 4500); settle(ui, 4500);
        press(ui, Button::Ok, 4700);   // OK at once: "Start, skip spoof"
        CHECK_EQ(ui.charger_test_stage() == kWaitStage || ui.charger_test_stage() == kRunningStage, true);
        CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0); CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
        CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);
    }
    { // "Start anyway": the identity runs, the card records a cable reading overruled (the one-wire fallback stays the backstop)
        Ui ui; latched(ui);
        pick_builtin(ui, 4300);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage);
        press(ui, Button::Minus, 4450);   // up to "Start anyway"
        CHECK_EQ(ui.charger_test_cursor(), 0);
        press(ui, Button::Ok, 4500);
        CHECK_EQ(g_stub.spoof_arms, 1);
        CHECK_EQ(ui.charger_test_view().run_guard, uint8_t((1 + uint8_t(raguard::Topology::CableSingleCc)) | 0x80));
    }
    { // BACK leaves the warning: Review, nothing armed; the next START with OFF runs with no warning
        Ui ui; latched(ui);
        pick_builtin(ui, 4300);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage);
        press(ui, Button::Back, 4500);
        CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed();
    }
    { // the same direct lines with steady VBUS: no warning, the identity is armed
        fixture(); g_stub.vbus_on_rd = true; set_cc(3300, 3300); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage() != kRefuseStage, true);
        CHECK_EQ(g_stub.spoof_arms, 1);
    }
}
// The guard belongs to the second OK: the first one opens the confirmation and refuses nothing a cable could cause; the refusal
// (still before anything is armed) comes with the second, and "Start, skip spoof" then goes on to the Rd and the wait.
static void test_ra_guard_speaks_on_the_second_ok() {
    rd_fixture(); set_cc(3300, 0);
    Ui ui; open(ui); review_with(ui, kBuiltinRow);
    start_press(ui, 1400);
    CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed();
    confirm_press_nowait(ui, 1600);
    CHECK_EQ(ui.charger_test_stage(), kRefuseStage); nothing_armed();
    move(ui, 1, 1650); press(ui, Button::Ok, 1700);      // Start, skip spoof: no confirmation again, Rd and the wait
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
    CHECK_EQ(ui.charger_test_cable_info().choice == kBuiltin, true);   // the stored pick stays
    CHECK_EQ(g_stub.rd_run, true); CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0);
    finish_wait(ui, 1700);                               // the charger comes up on the Rd: the run starts by itself
    CHECK_EQ(ui.charger_test_stage(), kRunningStage); CHECK_EQ(ui.charger_test_busy(), true);
}
static void test_ra_guard_lets_a_direct_charger_through() {
    { // Rp on BOTH lines: the receptacle charger on the top plug, the spoof runs as before
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.rd_run, true);
    }
    { // OFF is never refused, whatever the lines show
        rd_fixture(); set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400);   // Off is the default choice
        CHECK_EQ(ui.charger_test_stage(), kWaitStage); CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_run_guard(), 0);                // a cable reading is not recorded for a run with no identity
    }
    { // a direct plug is recorded with no identity too: the card says so (legacy-off-on-direct-plug)
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_run_guard(), uint8_t(1 + uint8_t(raguard::Topology::DirectReceptacle)));
        CHECK_EQ(g_stub.spoof_arms, 0);
    }
    { // no ADC reading yet: not judged, not blocked
        rd_fixture();
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage); CHECK_EQ(g_stub.ra_on, true);
    }
    { // VBUS already up: a source is attached to something already, the guard does not judge; no Waiting, the run begins
        fixture(); g_stub.pm.vbus_mv = 5000; set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);   // the live source is detached by the Ra: the Rd stays off for the gap first
        CHECK_EQ(g_stub.rd_run, false);
        for (uint32_t t = 1400; t <= 4000 && ui.charger_test_stage() == kWaitStage; t += 20) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // a PLUS press sags CC2 for a moment: the peak over the window keeps the receptacle verdict
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        for (uint32_t t = 1400; t <= 1800; t += 100) ui.tick(t);   // the window runs from the Spoof list on
        set_cc(3300, 1700);                              // the sag
        for (uint32_t t = 1900; t <= 2100; t += 100) ui.tick(t);
        pick_and_start(ui, kBuiltinRow, 2200);           // START with CC2 still down
        CHECK_EQ(ui.charger_test_stage(), kWaitStage); CHECK_EQ(g_stub.ra_on, true);
    }
    { // the window follows a real change: a charger unplugged and a cable plugged in while the dialog stays open
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        for (uint32_t t = 1400; t <= 1800; t += 100) ui.tick(t);
        set_cc(3300, 0);
        for (uint32_t t = 1900; t <= 3000; t += 100) ui.tick(t);   // longer than the window
        pick_and_start(ui, kBuiltinRow, 3100);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); nothing_armed();
    }
    { // a K2 already presenting Rd (a run's own Rd, a pinned boot Rd) is not passive: not judged
        rd_fixture(); set_cc(3300, 0); g_stub.rd_run = true;
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage() == kRefuseStage, false);
    }
    // A PLUS boot (Rd pinned on CC2): PLUS pulls CC2 down, so the lines can never both read as Rp. The guard cannot judge
    // and assumes the direct receptacle: the charger powers the K2 through the top plug, so no "cable on plug" refusal speaks
    // and no warning of any kind: the START goes straight on (test_self_supplied_start, below).
    for (const int vbus : {0, 5000}) {
        for (const auto& lines : {std::pair{3300, 600}, std::pair{3300, 0}, std::pair{0, 3300}}) {
            fixture(); g_stub.pm.vbus_mv = vbus; g_stub.vbus_on_rd = true; g_stub.self_powered = true;
            set_cc(lines.first, lines.second);
            Ui ui; open(ui); review(ui);
            pick_builtin(ui);
            CHECK_EQ(ui.charger_test_stage() == kRefuseStage, false);
            CHECK_EQ(g_stub.spoof_arms, 1);
        }
    }
}
// A K2 that runs on the measured port (PLUS boot: pinned Rd; or bus-powered) is attached to the charger before it can show a
// cable, and a charger that reads the e-marker does so at its attach (docs/features/CHARGER_QUIRKS.md `cable-look-at-attach`). There is no
// warning for that any more: START with an identity goes straight on, with the identity armed and no Refuse stage. Only the
// topology-based "Cable connected" refusal keeps its own screen. The planned re-attach (below) is a footer note, not a stage.
static void self_supplied_start(Ui& ui, bool plus) {
    fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
    if (plus) g_stub.self_powered = true; else g_stub.bus_powered = true;
    set_cc(3300, plus ? 600 : 3300);   // PLUS sags CC2; a bus-powered K2 on a receptacle charger reads Rp on both
    ui.init(0);
}
static void test_self_supplied_start() {
    for (const bool plus : {true, false}) {
        { // the identity is armed beside the pinned Rd and the START waits for the charger: no stage in between
            Ui ui; self_supplied_start(ui, plus); open(ui); review(ui);
            pick_builtin(ui);
            CHECK_EQ(ui.charger_test_stage(), kWaitStage);
            CHECK_EQ(g_stub.spoof_arms, 1); CHECK_EQ(g_stub.ra_ons, 1);
            CHECK_EQ(ui.charger_test_run_guard() != 0 && (ui.charger_test_run_guard() & 0x80) == 0, true);   // a reading, no "started anyway" bit
        }
        { // the spoof skipped (Off pick): no identity, no Ra, the Rd and the wait as for any plain START
            Ui ui; self_supplied_start(ui, plus); open(ui); review(ui);
            start_press(ui, 1300); confirm_press_nowait(ui, 1400);
            CHECK_EQ(g_stub.spoof_arms, 0); CHECK_EQ(g_stub.ra_ons, 0);
            CHECK_EQ(ui.charger_test_cable_info().run == kOff, true);
            CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        }
        { // the confirmation window on a self-supplied K2 is the plain one unless the planned re-attach applies
            Ui ui; self_supplied_start(ui, plus); g_stub.pm.vbus_mv = 5000; open(ui); review(ui);   // the charger is the supply: VBUS is up
            open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
            start_press(ui, 1400); ui.tick(1500);
            CHECK_EQ(ui.charger_test_confirm_reattach(), false);
            CHECK_EQ(footer_says("Press again to start", kCaution), true);
            nothing_armed();
        }
    }
    { // a K2 powered on its own (HID) goes straight on too: its START detaches and the Ra goes on first
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        CHECK_EQ(g_stub.spoof_on, true); CHECK_EQ(g_stub.ra_on, true);
    }
    { // the cable-on-plug refusal keeps its own screen and precedence on a K2 that is not self-supplied
        rd_fixture(); set_cc(3300, 0);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage);
        ui.tick(1500); settle(ui, 1500);
        check_row_text(0, "Start anyway", kCaution, kFocusFill, -1, 150, kRefuseY, kit::text_x(false));
        check_row_text(1, "Start, skip spoof", kText, kBg, -1, 150, kRefuseY, kit::text_x(false));
        CHECK_EQ(footer_says("Direct plug is the sure way", kCaution), true);
        CHECK_EQ(ui.charger_test_run_guard(), 0);
        press(ui, Button::Ok, 1600);   // Start anyway: the identity runs and the run records that the reading was overruled
        CHECK_EQ(g_stub.spoof_arms, 1);
        CHECK_EQ(ui.charger_test_run_guard() & 0x80, 0x80);
    }
    { // an Ra refusal says why on the footer, never the bare "tool busy"
        rd_fixture(); set_cc(3300, 3300); g_stub.ra_refuse = true;
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(ui.charger_test_stage(), 4);
        ui.tick(1700); settle(ui, 1700);
        CHECK_EQ(footer_says("Ra refused. Contract live", kCaution), true);
    }
}
// ---- the planned re-attach (rdintent::plan_reattach, src/ui/ui_charger_test.cpp reattach_*) -------------------------------------
// A self-powered K2 on the CC2-pinned Rd, a source whose offer the cable holds down (3 A levels, a claim far above them) and a cable
// that claims 5 A: the run is journaled, the intent marker written, then the Rd drops for a moment with the Ra kept, so the
// charger reads the cable at a real attach. The K2 normally dies in the dark and the comeback boot (rd_comeback.cpp) finishes the
// story; here it survives and the run goes on.
// The source's offer is a list of raw PDO words (the lab captures, decoded), its claim the Source_Caps_Ext PDP (0 = never answered).
static void set_offer(std::initializer_list<uint32_t> raws, unsigned claim_w) {
    g_stub.caps.num_pdos = 0;
    for (const uint32_t r : raws) g_stub.caps.pdos[g_stub.caps.num_pdos++] = pd::decode_pdo(r);
    g_stub.ext.caps_ext = {};
    if (claim_w) { g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = uint8_t(claim_w); }
}
// A 120 W charger held at 3 A by the cable it read: 5/9/12/15/20 V at 3 A and two 3 A PPS ranges (60 W best), claim 120 W.
static void cable_limited_offer(unsigned claim_w = 120) {
    set_offer({167874860u, 184620u, 246060u, 307500u, 409900u, 3369873980u, 3381670460u}, claim_w);
}
// A 30 W brick: 12 V 2.5 A, 15 V 2 A, 20 V 1.5 A and a 33 W PPS, claim 30 W.
static void small_charger_offer(unsigned claim_w = 30) {
    set_offer({184652076u, 184620u, 246010u, 307400u, 409750u, 3369869628u}, claim_w);
}
static void planned_fixture() {
    fixture(); g_stub.self_powered = true; g_stub.sink.state = pd::SinkState::Ready;
    cable_limited_offer();
    set_cc(3300, 600);
}
// Ticks in 20 ms steps from `t` (the PD engine's service() each pass) until `stop()` holds, at most `max` ticks.
static uint32_t tick_until(Ui& ui, uint32_t t, bool (*stop)(), unsigned max = 600) {
    for (unsigned n = 0; n < max && !stop(); ++n) { t += 20; fusb302::service(); ui.tick(t); }
    return t;
}
static void test_planned_reattach() {
    { // applies: the confirmation announces the blink, the run takes its journal, the marker and the gap come in that order
        planned_fixture();
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); ui.tick(1450);
        CHECK_EQ(ui.charger_test_confirm_reattach(), true);
        CHECK_EQ(footer_says("Press again. K2 blinks once", kCaution), true);
        CHECK_EQ(g_stub.rdc_begins, 0); CHECK_EQ(g_stub.glitch_begins, 0);   // nothing yet: the second press starts it
        dump_screen("planned_reattach_confirm");
        confirm_press_nowait(ui, 1500);
        CHECK_EQ(ui.charger_test_reattach_planned(), true);
        CHECK_EQ(g_stub.rdc_run_cable.kind == ctcable::Kind::Builtin, true);   // the follower records the run's identity
        CHECK_EQ(g_stub.glitch_begins, 0);                                    // the journal comes first
        uint32_t t = tick_until(ui, 1500, [] { return g_stub.glitch_begins > 0; });
        CHECK_EQ(g_stub.glitch_begins, 1); CHECK_EQ(g_stub.rdc_begins, 1);
        CHECK_EQ(g_stub.rdc_begin_cable.kind == ctcable::Kind::Builtin, true);   // the marker names the cable the run presents
        CHECK_EQ(g_stub.journal_arm_open, false);                                // after the journal's meta record
        CHECK_EQ(g_stub.ra_on_at_glitch, true);                                  // the Ra is on before the Rd edge
        CHECK_EQ(ui.charger_test_reattach_state(), 1);
        CHECK_EQ(g_stub.glitch_ends, 0); CHECK_EQ(g_stub.rdc_ends, 0);
        g_stub.sink.state = pd::SinkState::Idle;    // the charger's contract is gone while the Rd is back
        for (unsigned n = 0; n < 4; ++n) { t += 20; fusb302::service(); ui.tick(t); }
        CHECK_EQ(g_stub.glitch_ends, 1);            // the gap is over (30 ms)
        CHECK_EQ(ui.charger_test_reattach_state(), 2);
        CHECK_EQ(g_stub.rdc_ends, 0);               // not alive until the new contract
        g_stub.sink.state = pd::SinkState::Ready;
        t += 20; ui.tick(t);
        CHECK_EQ(ui.charger_test_reattach_state(), 0); CHECK_EQ(g_stub.rdc_ends, 1);
        CHECK_EQ(g_stub.glitch_ends, 1);            // closed once
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // a K2 that survives with no new contract goes on after 5 s
        planned_fixture();
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        uint32_t t = tick_until(ui, 1500, [] { return g_stub.glitch_begins > 0; });
        g_stub.sink.state = pd::SinkState::Idle;
        t += 100; ui.tick(t);
        CHECK_EQ(ui.charger_test_reattach_state(), 2);
        t += 4900; ui.tick(t);
        CHECK_EQ(ui.charger_test_reattach_state(), 2);
        t += 200; ui.tick(t);
        CHECK_EQ(ui.charger_test_reattach_state(), 0); CHECK_EQ(g_stub.rdc_ends, 1);
    }
    { // the marker did not make it to the volume: no blink (the K2 would not be known to come back), the run goes on
        planned_fixture(); g_stub.rdc_begin_ok = false;
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        tick_until(ui, 1500, [] { return g_stub.rdc_begins > 0; });
        CHECK_EQ(g_stub.rdc_begins, 1);
        CHECK_EQ(g_stub.glitch_begins, 0); CHECK_EQ(g_stub.glitch_ends, 0); CHECK_EQ(g_stub.rdc_ends, 0);
        CHECK_EQ(ui.charger_test_reattach_state(), 0); CHECK_EQ(ui.charger_test_reattach_planned(), false);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // BACK / a stop during the gap: the Rd comes back, the marker is the follower's again
        planned_fixture();
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        tick_until(ui, 1500, [] { return g_stub.glitch_begins > 0; });
        CHECK_EQ(ui.charger_test_reattach_state(), 1);
        ui.cancel_charger_test();
        CHECK_EQ(g_stub.glitch_ends, 1); CHECK_EQ(g_stub.rdc_ends, 1); CHECK_EQ(ui.charger_test_reattach_state(), 0);
        CHECK_EQ(g_stub.rdc_run_cable.kind == ctcable::Kind::Off, true);   // the run's identity is no longer recorded
    }
    { // a stop after the gap (waiting for the contract) ends the marker's hand-over once and does not touch the Rd again
        planned_fixture();
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        uint32_t t = tick_until(ui, 1500, [] { return g_stub.glitch_begins > 0; });
        g_stub.sink.state = pd::SinkState::Idle;
        for (unsigned n = 0; n < 4; ++n) { t += 20; ui.tick(t); }
        CHECK_EQ(ui.charger_test_reattach_state(), 2);
        ui.cancel_charger_test();
        CHECK_EQ(g_stub.glitch_ends, 1); CHECK_EQ(g_stub.rdc_ends, 1);
    }
    // Not applicable: no blink, no marker, the plain footer, and the run starts as it always did.
    struct Case { const char* what; void (*set)(); bool cable_on; };
    static const Case cases[] = {
        {"a 30 W charger offering its whole claim", [] { small_charger_offer(); }, true},
        {"the offer is the source's own limit (20 V 5 A, claim 120 W)", [] { set_offer({167874860u, 184620u, 410100u}, 120); }, true},
        {"the claim is 65 W over a 60 W offer", [] { cable_limited_offer(65); }, true},
        {"not self-powered (HID or bus power)", [] { g_stub.self_powered = false; g_stub.bus_powered = true; }, true},
        {"spoof off", [] {}, false},
    };
    for (const auto& c : cases) {
        planned_fixture(); c.set();
        Ui ui; open(ui); review(ui);
        if (c.cable_on) { open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300); }
        start_press(ui, 1400); ui.tick(1450);
        CHECK_EQ(ui.charger_test_confirm_reattach(), false);
        CHECK_EQ(footer_says("Press again to start", kCaution), true);
        confirm_press_nowait(ui, 1500);
        tick_until(ui, 1500, [] { return false; }, 300);
        CHECK_EQ(ui.charger_test_reattach_planned(), false);
        CHECK_EQ(g_stub.rdc_begins, 0); CHECK_EQ(g_stub.glitch_begins, 0); CHECK_EQ(g_stub.glitch_ends, 0); CHECK_EQ(g_stub.rdc_ends, 0);
        if (c.what[0] == 'c') CHECK_EQ(g_stub.rdc_run_cable.kind == ctcable::Kind::Off, true);
        (void)c.what;
    }
    { // no claim in hand at START: the footer promises nothing, the arm asks the source, and a source that never answers is judged by
      // the shape of its offer (top level 20 V at exactly 3 A, nothing above)
        planned_fixture(); cable_limited_offer(0);
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); ui.tick(1450);
        CHECK_EQ(ui.charger_test_confirm_reattach(), false);
        CHECK_EQ(footer_says("Press again to start", kCaution), true);
        confirm_press_nowait(ui, 1500);
        tick_until(ui, 1500, [] { return g_stub.glitch_begins > 0; });
        CHECK_EQ(g_stub.probes >= 1, true);                 // the claim was asked for before the decision
        CHECK_EQ(ui.charger_test_reattach_planned(), true); CHECK_EQ(g_stub.glitch_begins, 1);
    }
    { // the same without a claim, and the offer is a 30 W brick's: no blink
        planned_fixture(); small_charger_offer(0);
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        tick_until(ui, 1500, [] { return false; }, 300);
        CHECK_EQ(g_stub.probes >= 1, true);
        CHECK_EQ(ui.charger_test_reattach_planned(), false); CHECK_EQ(g_stub.glitch_begins, 0); CHECK_EQ(g_stub.rdc_begins, 0);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // the claim arrives from the probe the arm started: it decides alone (a 30 W claim over a 3 A shape: no blink)
        planned_fixture(); cable_limited_offer(0);
        g_stub.probe.state = pd::ProbeState::Running;
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        uint32_t t = tick_until(ui, 1500, [] { return g_stub.probes > 0; });   // the arm asked
        CHECK_EQ(g_stub.probes >= 1, true);
        t = tick_until(ui, t, [] { return false; }, 25);   // 500 ms: the probe is still running, the decision waits
        CHECK_EQ(ui.charger_test_reattach_planned(), false); CHECK_EQ(g_stub.glitch_begins, 0);
        g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.pdp_w = 60;   // the source claims 60 W: the 60 W offer is all of it
        g_stub.probe.state = pd::ProbeState::Done;
        tick_until(ui, t, [] { return false; }, 100);
        CHECK_EQ(ui.charger_test_reattach_planned(), false); CHECK_EQ(g_stub.glitch_begins, 0); CHECK_EQ(g_stub.rdc_begins, 0);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    }
    { // a probe that never ends: the decision comes after the claim wait (1 s) from the offer's shape, the run is not held for more
        planned_fixture(); cable_limited_offer(0);
        g_stub.probe.state = pd::ProbeState::Running;
        Ui ui; open(ui); review(ui);
        open_row(ui, kSpoofRow, 1300); pick_row(ui, kBuiltinRow, 1300);
        start_press(ui, 1400); confirm_press_nowait(ui, 1500);
        uint32_t t = tick_until(ui, 1500, [] { return g_stub.probes > 0; });
        t = tick_until(ui, t, [] { return false; }, 25);
        CHECK_EQ(g_stub.glitch_begins, 0);
        tick_until(ui, t, [] { return g_stub.glitch_begins > 0; }, 200);
        CHECK_EQ(g_stub.glitch_begins, 1);
    }
    { // an HID-powered START presents the Ra before the Rd (apply_cable arms the identity, then the Rd goes on), and never blinks
        rd_fixture(); set_cc(3300, 3300);
        Ui ui; open(ui); review(ui);
        pick_builtin(ui);
        CHECK_EQ(g_stub.ra_at_first_rd, 1);
        CHECK_EQ(g_stub.rd_run, true);
        tick_until(ui, 1500, [] { return false; }, 100);
        CHECK_EQ(g_stub.glitch_begins, 0); CHECK_EQ(g_stub.rdc_begins, 0);
    }
}
// ---- the session outlives the page (the page arena builds the page only while it is shown) -----------------------------------
// A finished run's results are in the session, not in the page: the page can be gone and the next one shows them again.
static void test_results_and_cursor_outlive_the_page() {
    fixture(); g_stub.bus_powered = true;
    g_stub.caps.num_pdos = 3; g_stub.caps.pdos[1] = pd::decode_pdo((180u << 10) | 300); g_stub.caps.pdos[2] = pd::decode_pdo((240u << 10) | 300);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t now = 1500;
    for (; now <= 900000 && ui.charger_test_busy(); now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    const auto run_id = ui.charger_test_results().run_id();
    const auto n = ui.charger_test_results().steps().size();
    CHECK_EQ(n > 0, true);
    CHECK_EQ(ui.charger_test_stage(), 6);                   // Stage::Results
    ui.goto_page(static_cast<uint8_t>(Page::Home), now + 100);
    CHECK_EQ(int(ui.live_pages()), 1);
    for (uint32_t end = now + 2000; now < end; now += 100) ui.tick(now);
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(ui.charger_test_results().run_id() == run_id, true);
    CHECK_EQ(ui.charger_test_results().steps().size(), n);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now + 100);   // a page built afresh over the same session
    CHECK_EQ(ui.charger_test_results().run_id() == run_id, true);
    CHECK_EQ(ui.charger_test_results().steps().size(), n);
}
// Results: on every row an arrow is lit exactly when its press moves the cursor; Up is dim on the first row, Dn on the last.
static void test_results_arrows_dim_at_ends() {
    fixture();
    Ui ui; open(ui); run_to_end(ui);
    CHECK_EQ(ui.charger_test_stage(), 6);
    const auto dim = [&](Button b) { return ui.labels().b[static_cast<int>(b)].dim; };
    const uint32_t t = 600100;
    top(ui, t);
    CHECK_EQ(dim(Button::Minus), true); CHECK_EQ(dim(Button::Plus), false);
    for (const Button b : {Button::Plus, Button::Minus}) {
        int moves = 0;
        for (bool moved = true; moved && moves < 200; moves += moved) {
            const int at = ui.charger_test_cursor();
            const bool was_dim = dim(b);
            press(ui, b, t);
            moved = ui.charger_test_cursor() != at;
            CHECK_EQ(was_dim, !moved);
        }
        CHECK_EQ(moves > 2 && moves < 200, true);
    }
    CHECK_EQ(ui.charger_test_cursor(), 0);
}
// A resume holding the Rd goes on while another page is shown: the arena has no ChargerTest page then, the session polls on.
static void test_resume_goes_on_while_another_page_shows() {
    interrupted_run(true);
    Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);
    ui.goto_page(static_cast<uint8_t>(Page::Detail), 1050);
    CHECK_EQ(int(ui.live_pages()), 1);
    CHECK_EQ(ui.charger_test_stage(), kResumeStage);        // leaving the page did not end the resume
    uint32_t now = 1100;
    for (; now <= 2400 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);       // no page is showing it, and it still resumed
    CHECK_EQ(ui.charger_test_busy(), true);
    CHECK_EQ(g_stub.journal_resumes, 1);
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), now + 100);   // the page that opens finds the run in progress
    CHECK_EQ(ui.charger_test_busy(), true);
}
// wake-vs-test (bench 2026-11-10): the charger test owns the idle wake's line for the whole run - the Rd-off gaps of the unit
// cycle included - and gives it back the moment the run ends, is left or is cancelled. The session sets the driver's run owner.
static void test_the_run_owns_the_idle_wake_line_for_its_whole_run() {
    { // a live charger: nothing owned in the review or the confirm window, owned on every tick of the run, released at its end
        fixture(); g_stub.pm.vbus_mv = 5000;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
        CHECK_EQ(g_stub.run_owner, false);
        start_press(ui, 1300);
        CHECK_EQ(g_stub.run_owner, false);                   // the confirm window touches nothing
        confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(g_stub.run_owner, true);                    // from the START itself, before the first tick
        unsigned busy_ticks = 0, not_owned = 0;
        uint32_t now = 1500;
        for (; now <= 60000 && ui.charger_test_busy(); now += 100) {
            ui.tick(now);
            if (ui.charger_test_busy()) { busy_ticks++; if (!g_stub.run_owner) not_owned++; }
        }
        CHECK_EQ(busy_ticks > 20, true);
        CHECK_EQ(not_owned, 0u);                             // every busy phase, the unit detach and attach gaps included
        ui.tick(now + 100);
        CHECK_EQ(ui.charger_test_busy(), false);
        CHECK_EQ(g_stub.run_owner, false);                   // the run is over: the sleeping-port wake is back
    }
    { // leaving the page mid-run cancels it: released
        fixture(); g_stub.pm.vbus_mv = 5000;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_units(kPdOnly), true); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400);
        ui.tick(1500);
        CHECK_EQ(g_stub.run_owner, true);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1600);
        CHECK_EQ(g_stub.run_owner, false);
    }
    { // the START wait (Rd presented, VBUS not up yet, its Rd-off retries) is the run's too
        fixture(); g_stub.pm.vbus_mv = 0; g_stub.vbus_on_rd = true;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage);
        ui.tick(1500);
        CHECK_EQ(g_stub.run_owner, true);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1600);
        CHECK_EQ(g_stub.run_owner, false);
    }
    { // an interrupted run waiting to resume owns the line too (the boot's resume gate), and so does the resumed run
        interrupted_run(true);
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        CHECK_EQ(ui.charger_test_stage(), kResumeStage);
        CHECK_EQ(g_stub.run_owner, true);
        uint32_t now = 1100;
        for (; now <= 2400 && ui.charger_test_stage() == kResumeStage; now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        CHECK_EQ(g_stub.run_owner, true);
    }
}

// ---- Waiting: the + key wakes a new charger (hardware: it is wired to the CC pins), the firmware only watches ----
// START with a charger that is not up: Rd presented, the Waiting stage, ticks to `t_end`.
static void enter_waiting(Ui& ui, uint32_t t_end) {
    review(ui);
    start_press(ui, 1300); confirm_press_nowait(ui, 1350);
    for (uint32_t t = 1370; t <= t_end; t += 20) { fusb302::service(); ui.tick(t); }
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    settle(ui, t_end);
}
static size_t count_of(const std::string& hay, const char* needle) {
    size_t n = 0;
    for (size_t at = hay.find(needle); at != std::string::npos; at = hay.find(needle, at + 1)) ++n;
    return n;
}
static void test_waiting_plus_minus_do_nothing() {
    fixture(); g_stub.pm.vbus_mv = 0; set_cc(0, 0);
    Ui ui; open(ui);
    enter_waiting(ui, 1500);
    const uint8_t cursor = ui.charger_test_cursor();
    const uint8_t page = ui.page_index();
    uint32_t t = 1520;
    // Every press length of both keys: no paging (a long + was the global "next page", which cancelled the wait), no cursor.
    for (Button b : {Button::Plus, Button::Minus})
        for (ButtonEvent ev : {ButtonEvent::Short, ButtonEvent::Long, ButtonEvent::Hold}) {
            ui.on_button(b, ev, t); t += 20;
            fusb302::service(); ui.tick(t); t += 20;
            CHECK_EQ(ui.charger_test_stage(), kWaitStage);
            CHECK_EQ(ui.page_index(), page);
            CHECK_EQ(ui.charger_test_cursor(), cursor);
            CHECK_EQ(g_stub.rd_run, true);   // the Rd is still presented: nothing cancelled the wait
        }
    // BACK still cancels: Review again, Rd released.
    ui.on_button(Button::Back, ButtonEvent::Short, t);
    CHECK_EQ(ui.charger_test_stage(), 4);
    CHECK_EQ(g_stub.rd_run, false);
    // A long BACK on another stage keeps its meaning: straight to the Meter.
    ui.on_button(Button::Back, ButtonEvent::Long, t + 100);
    CHECK_EQ(ui.page_index() != page, true);
}
static void test_waiting_footer_says_how_to_wake() {
    struct Case { int cc1, cc2, vbus; const char* text; uint16_t color; };
    static const Case cases[] = {
        {0, 0, 0, "No charger. Hold + few secs", kCaution},
        {1700, 0, 0, "No VBUS. Hold + few secs", kText},
        {1700, 0, 800, "Standby. Wake the charger", kText},   // the existing higher-priority lines stay
    };
    for (const auto& c : cases) {
        fixture(); g_stub.pm.vbus_mv = c.vbus; set_cc(c.cc1, c.cc2);
        Ui ui; open(ui);
        enter_waiting(ui, 1500);
        ui.tick(1600);
        CHECK_EQ(footer_says(c.text, c.color), true);
    }
}
// The direct-plug line fallback shows on Waiting: the footer names the line the Rd is on (and, after a move, that it moved),
// the checklist's first row names it too, and "Hold + few secs" returns once the schedule is over. Nothing repaints on an
// idle tick (the footer is cached by its text, the checklist row by its signature).
static void test_waiting_names_the_line_being_tried() {
    fixture(); g_stub.pm.vbus_mv = 0; set_cc(1700, 1700);
    Ui ui; open(ui);
    enter_waiting(ui, 1500);
    ui.tick(1600); settle(ui, 1600);
    CHECK_EQ(footer_says("No VBUS. Hold + few secs", kText), true);   // no schedule yet: the older hint
    g_stub.cc = 1; g_stub.trial_line = 1; g_stub.trial_moves = 0; g_stub.trial_live = true;
    ui.tick(1700); settle(ui, 1700);
    CHECK_EQ(footer_says("CC1 picked. Waking charger", kText), true);
    check_text_at(kSmall, 146, "Rd on CC1", kText, kBg, 28);
    dump_screen("wait_line_picked");   // K2_DUMP: the screen for the design review
    g_stub.cc = 2; g_stub.trial_line = 2; g_stub.trial_moves = 1;   // one move made
    ui.tick(1800); settle(ui, 1800);
    CHECK_EQ(footer_says("Now on CC2. Waking charger", kText), true);
    check_text_at(kSmall, 146, "Rd on CC2", kText, kBg, 28);
    dump_screen("wait_line_moved");
    g_stub.trial_line = 1; g_stub.trial_moves = 3; g_stub.cc = 1;   // the fourth dwell
    ui.tick(1900); settle(ui, 1900);
    CHECK_EQ(footer_says("Now on CC1. Waking charger", kText), true);
    g_stub.trial_live = false; g_stub.trial_line = 0;   // the schedule ran out: the key hint takes the footer back
    ui.tick(2000); settle(ui, 2000);
    CHECK_EQ(footer_says("No VBUS. Hold + few secs", kText), true);
    dump_screen("wait_line_exhausted");
    // No Rp on either line: nothing to wake, whatever the schedule says.
    set_cc(0, 0); g_stub.trial_line = 1; g_stub.trial_live = true;
    ui.tick(2100); settle(ui, 2100);
    CHECK_EQ(footer_says("No charger. Hold + few secs", kCaution), true);
    dump_screen("wait_no_charger");
}
static void test_waiting_logs_the_plus_hold() {
    fixture(); g_stub.pm.vbus_mv = 0; set_cc(0, 0);
    Ui ui; open(ui);
    enter_waiting(ui, 2000);
    // Nothing pressed: not one line, however long the wait.
    CHECK_EQ(g_stub.log_text.find("[WAKE]") == std::string::npos, true);
    g_stub.log_text.clear(); g_stub.log_fmts.clear();
    uint32_t t = 2020;
    set_cc(0, 1650);   // the key pulls CC2 up while held: the log must carry that number
    ui.set_pressed(Button::Plus, true, t);
    ui.on_button(Button::Plus, ButtonEvent::Long, t + 500);
    for (; t <= 4000; t += 20) { fusb302::service(); ui.tick(t); }
    ui.set_pressed(Button::Plus, false, t);   // the detector fires nothing on the release of a long press
    const uint32_t released_at = t;
    set_cc(0, 0);
    for (; t <= released_at + 3000; t += 20) { fusb302::service(); ui.tick(t); }
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);   // the 5 s wait is not over (attached: 10 s)
    const std::string& log = g_stub.log_text;
    CHECK_EQ(count_of(log, "[WAKE] + pressed: CC1 0 mV CC2 1650 mV VBUS 0 mV\n"), 1u);
    CHECK_EQ(count_of(log, "[WAKE] + released after "), 1u);
    // ~10 Hz: 2 s down + 2 s tail = ~40 sample lines, never the 20 ms tick rate (100 lines).
    const size_t samples = count_of(log, "[WAKE] t=");
    CHECK_EQ(samples >= 34 && samples <= 42, true);
    CHECK_EQ(count_of(log, "key=1 CC1 0 mV CC2 1650 mV VBUS 0 mV") >= 17, true);   // while down
    CHECK_EQ(count_of(log, "key=0 CC1 0 mV CC2 0 mV VBUS 0 mV") >= 17, true);      // the tail after the release
    // The whole window ends 2 s after the release: the last second of the run is silent.
    const size_t last = log.rfind("[WAKE]");
    CHECK_EQ(last != std::string::npos, true);
    CHECK_EQ(log.find("\n", last) != std::string::npos, true);
    // The fixed phrases live in the format strings, the numbers are %d (the binlog cuts %s at 12 bytes).
    CHECK_EQ(g_stub.log_fmts.find("[WAKE] + pressed: CC1 %d mV CC2 %d mV VBUS %d mV\n") != std::string::npos, true);
    CHECK_EQ(g_stub.log_fmts.find("[WAKE] t=%d ms key=%d CC1 %d mV CC2 %d mV VBUS %d mV\n") != std::string::npos, true);
    CHECK_EQ(g_stub.log_fmts.find("[WAKE] + released after %d ms: CC1 %d mV CC2 %d mV VBUS %d mV\n") != std::string::npos, true);
}
static void test_plus_hold_off_waiting_is_silent() {
    fixture(); set_cc(0, 0);
    Ui ui; open(ui); review(ui);
    g_stub.log_text.clear();
    ui.set_pressed(Button::Plus, true, 1400);
    for (uint32_t t = 1420; t <= 3000; t += 20) ui.tick(t);
    ui.set_pressed(Button::Plus, false, 3000);
    CHECK_EQ(g_stub.log_text.find("[WAKE]") == std::string::npos, true);
}
static void test_waiting_cc_cells_show_raw_mv_while_plus_is_down() {
    fixture(); g_stub.pm.vbus_mv = 0; set_cc(0, 1650);
    Ui ui; open(ui);
    enter_waiting(ui, 1500);
    ui.tick(1600);
    check_text_at(kSmall, 92, "Rp 3A", kText, kBg, 148);   // the Rp word while the key is up
    ui.set_pressed(Button::Plus, true, 1700);
    ui.tick(1800);
    check_text_at(kSmall, 92, "1650mV", kText, kBg, 148);   // the raw level while it is down
    ui.set_pressed(Button::Plus, false, 1900);
    ui.tick(2000);
    check_text_at(kSmall, 92, "Rp 3A", kText, kBg, 148);
}

// Shell parity batch 1 (red): the charger-test view is what the screen shows, read without a screenshot. The footer words
// are the page's own (one implementation: footer_line), the preview is the Review summary, the timers are the ones the
// Waiting and Running screens draw.
static std::string view_text(const ChargerTestSession::View& v) { return std::string(v.message, v.message_len); }
static void test_view_says_what_the_setup_shows() {
    { // the Tests list: stage 0, the rows of the list, the footer's words
        fixture(); Ui ui; open(ui); tests(ui); ui.tick(1200);
        const auto v = ui.charger_test_view();
        CHECK_EQ(v.stage, 0); CHECK_EQ(v.cursor, 0); CHECK_EQ(v.on_screen, true); CHECK_EQ(v.rows, 5);
        CHECK_STR(view_text(v).c_str(), "Picked: All tests");
        CHECK_EQ(v.confirming, false); CHECK_EQ(v.card_no, 0); CHECK_EQ(v.delta_n, 0);
    }
    { // Review: the preview counts, the footer, then the confirmation window with its timer
        fixture(); Ui ui; open(ui); review(ui); ui.tick(1300);
        auto v = ui.charger_test_view();
        CHECK_EQ(v.stage, 4); CHECK_EQ(v.cursor, kStartRow); CHECK_EQ(v.rows, 4);   // Tests, Depth, Spoof, START
        CHECK_EQ(v.preview.runnable > 0, true); CHECK_EQ(v.preview.refusal, ct::Reason::None);
        CHECK_EQ(v.confirming, false); CHECK_EQ(v.confirm_left_ms, 0u);
        CHECK_STR(view_text(v).c_str(), "");   // a bare Review has no footer message
        start_press(ui, 1300); ui.tick(1400);
        v = ui.charger_test_view();
        CHECK_EQ(v.confirming, true); CHECK_EQ(v.confirm_left_ms > 0 && v.confirm_left_ms <= Ui::kConfirmWindowMs, true);
        CHECK_STR(view_text(v).c_str(), "Press again to start");
        CHECK_EQ(footer_says("Press again to start", kCaution), true);
    }
    { // the preview is live with no page on screen: the refusal follows VBUS, the page-only fields read 0 / empty
        fixture(); g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = 1; g_stub.sink.mv = 5000;
        Ui ui; open(ui); review(ui); ui.tick(1300);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1400);
        g_stub.pm.vbus_mv = 8470; ui.tick(1500);
        const auto v = ui.charger_test_view();
        CHECK_EQ(v.on_screen, false); CHECK_EQ(v.rows, 0); CHECK_EQ(v.message_len, 0);
        CHECK_EQ(v.stage, 4);   // the session keeps its stage while the page is away
        CHECK_EQ(v.preview.refusal, ct::Reason::WrongVoltage); CHECK_EQ(v.preview.refusal_mv, 8470);
    }
}
static void test_view_carries_the_wait_and_the_run() {
    { // Waiting: the give-up clock's total (10 s with a charger attached) and the time spent, as paint_waiting counts them
        fixture(); g_stub.pm.vbus_mv = 0;
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1350);
        for (uint32_t t = 1370; t <= 2370; t += 20) { fusb302::service(); ui.tick(t); }
        const auto v = ui.charger_test_view();
        CHECK_EQ(v.stage, kWaitStage);
        CHECK_EQ(v.wait_total_ms, pd::kStartVbusAttachedWaitMs);
        CHECK_EQ(v.wait_elapsed_ms >= 900 && v.wait_elapsed_ms <= 1100, true);
        CHECK_EQ(v.wait_retry, false); CHECK_EQ(v.wait_paused, false); CHECK_EQ(v.confirming, false);
        CHECK_EQ(v.message_len > 0, true);
        // START was taken: the Review preview's "no source" (VBUS was 0 at Review) is no refusal any more
        CHECK_EQ(v.preview.refusal, ct::Reason::None); CHECK_EQ(v.preview.refusal_mv, 0);
    }
    { // Running: the m:ss clock in whole seconds, the footer's unit line; Results: the saved card's number
        fixture(); g_stub.fc_answers = false; Ui ui; open(ui); only_vivo_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 3500 && ui.charger_test_busy(); t += 100) ui.tick(t);
        auto v = ui.charger_test_view();
        CHECK_EQ(v.stage, kRunningStage); CHECK_EQ(v.run_elapsed_s >= 1 && v.run_elapsed_s <= 3, true);
        CHECK_EQ(v.rows > 0, true); CHECK_EQ(v.message_len > 0, true);
        CHECK_EQ(v.preview.refusal, ct::Reason::None);   // no START refusal while a run is going
        for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        ui.tick(t); ui.tick(t + 200);
        v = ui.charger_test_view();
        CHECK_EQ(v.stage, 6); CHECK_EQ(v.run_elapsed_s, 0); CHECK_EQ(v.rows > 0, true);
        CHECK_EQ(v.card_no != 0, true);
    }
}

// The sweep buffer's lifetime: a PD Spec run started after a charger test borrows the test's deep-sweep record (its record pool and its
// toggle / up-down probe state, PdSpecSession::start_run). The card and its block are stored from the sweep before PD Spec's START;
// the charger test's sweep view reads empty while PD Spec holds the buffer; a card read or re-save leaves PD Spec's result alone; the
// next charger test run drops that result before it sweeps into the buffer again.
static std::vector<uint8_t> spec_blob(Ui& ui) {
    std::vector<uint8_t> b(ui.pd_spec().blob_len());
    for (std::size_t off = 0; off < b.size();) {
        const std::size_t n = ui.pd_spec().result_read(off, std::span<uint8_t>(b).subspan(off));
        if (n == 0) break;
        off += n;
    }
    return b;
}
static void scp_deep_run(Ui& ui, uint32_t& t) {
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
        const auto& r = ui.charger_test_results();
        const ctsweep::Live live = r.sweep_live();
        if (live.active && live.set_mv) g_stub.pm.vbus_mv = live.set_mv + 30;
        else if (!r.steps().empty() && r.index() < r.steps().size() && r.steps()[r.index()].mv &&
                 (r.state() == ct::State::Requesting || r.state() == ct::State::Holding))
            g_stub.pm.vbus_mv = r.steps()[r.index()].mv;
        else g_stub.pm.vbus_mv = 5000;
        ui.tick(t);
    }
    g_stub.pm.vbus_mv = 5000;
}
// A card's Deep block as the K2's readers get it: under a scratch lease (report_card::hw::ext), copied out before it ends.
static std::vector<uint8_t> card_ext(uint16_t card_no) {
    const scratch::Lease lease("test.ext");
    const auto e = report_card::hw::ext(card_no);
    return {e.begin(), e.end()};
}
static void test_spec_after_a_run_borrows_the_sweep_buffer_safely() {
    fixture(); stub_cards_reset();
    g_stub.fc_caps.scp = {.min_mv = 3400, .max_mv = 11000, .min_ma = 1000, .max_ma = 4000, .valid = true};
    constexpr uint8_t units[] = {uint8_t(ct::Unit::Scp)};
    Ui ui; ui.init(0); ui.set_rotation(0, 900); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Deep)), true);
    CHECK_EQ(ui.charger_test_set_units(units), true);
    review(ui); start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = 1500;
    scp_deep_run(ui, t);
    // the run's last tick: the card and its block are stored, built from the sweep still in the buffer; then PD Spec starts
    const uint16_t card = ui.charger_test_view().card_no;
    CHECK_EQ(card != 0, true);
    CHECK_EQ(ui.charger_test_results().sweep_view().points.empty(), false);
    CHECK_EQ(ui.pd_spec().active(), false);
    const std::vector<uint8_t> block = card_ext(card);
    CHECK_EQ(block.empty(), false);   // the SCP sweep's graph rides in it
    for (int i = 0; i < 5; i++) ui.tick(t += 100);
    CHECK_EQ(ui.pd_spec().active(), false);   // nothing starts PD Spec by itself
    CHECK_EQ(int(ui.pd_spec().start(0, t)), int(pdspec::StartResult::Ok));
    CHECK_EQ(ui.charger_test_results().sweep_view().points.empty(), true);   // lent: the charger test reads none of it
    CHECK_EQ(ui.charger_test_results().sweep_view().rows.empty(), true);
    // Running proves the store was lent: Engine::start answers Busy without the probe state (and the runner is Done, not busy)
    for (int i = 0; i < 100 && !ui.pd_spec().running(); i++) ui.tick(t += 100);
    CHECK_EQ(ui.pd_spec().running(), true);
    CHECK_EQ(ui.charger_test_busy(), false);
    for (int i = 0; i < 3000 && ui.pd_spec().active(); i++) ui.tick(t += 200);
    for (int i = 0; i < 10; i++) ui.tick(t += 100);
    CHECK_EQ(ui.pd_spec().blob_len() > 0, true);   // finished, its result still in the borrowed buffer
    CHECK_EQ(card_ext(card) == block, true);   // PD Spec's save kept the charger test's block
    const auto blob = spec_blob(ui);
    CHECK_EQ(blob.size() > 0, true);
    // the card opened and saved again (the Cards page's read, a rename's put): PD Spec's result is untouched
    report_card::Card c;
    CHECK_EQ(report_card::hw::get(card, c), true);
    CHECK_EQ(int(report_card::hw::put(c)), int(report_card::Err::Ok));
    CHECK_EQ(card_ext(card).size(), block.size());
    for (int i = 0; i < 5; i++) ui.tick(t += 100);
    CHECK_EQ(spec_blob(ui) == blob, true);
    // the next charger test run takes the buffer back: PD Spec's result is gone before the run's first tick
    while (ui.menu() == Menu::PdSpec) { press(ui, Button::Back, t); for (int k = 0; k < 5; k++) ui.tick(t += 100); }
    CHECK_EQ(ui.charger_test_start(false, t).result == ChargerTestSession::RemoteStart::Result::Accepted, true);
    for (int i = 0; i < 100 && !ui.charger_test_busy(); i++) {
        CHECK_EQ(ui.pd_spec().blob_len() > 0, true);   // kept until the run really starts
        ui.tick(t += 20);
    }
    CHECK_EQ(ui.charger_test_busy(), true);
    CHECK_EQ(ui.pd_spec().active(), false);
    CHECK_EQ(ui.pd_spec().blob_len(), 0);
    scp_deep_run(ui, t);
    CHECK_EQ(ui.charger_test_results().sweep_view().points.empty(), false);
    stub_cards_reset();
}

// ---- remote START / CANCEL (Cmd::ChargerTest [4, flags] / [5]): the device's own START after its confirmation, and its own stop ----
using RemoteStart = ChargerTestSession::RemoteStart;
using Stopped = ChargerTestSession::Stopped;
static void boot_home(Ui& ui) { ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); settle(ui, 1000); }
static void ticks(Ui& ui, uint32_t from, uint32_t to) { for (uint32_t t = from; t <= to; t += 20) ui.tick(t); }   // the main loop's UI tick
static void test_remote_start_is_the_devices_start() {
    { // from another page: the charger-test page opens on Review with the confirm window; nothing is touched until the Ra
      // guard's window is full, then the second-press path confirms it and the run starts by itself, shown on the screen
        fixture(); Ui ui; boot_home(ui);
        CHECK_EQ(ui.page() == Page::ChargerTest, false);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        const auto r = ui.charger_test_start(true, 1200);
        CHECK_EQ(r.result == RemoteStart::Result::Accepted, true);
        CHECK_EQ(ui.page() == Page::ChargerTest, true);
        CHECK_EQ(ui.charger_test_stage(), 4);
        CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);   // the "All tests" preset
        CHECK_EQ(ui.charger_test_view().confirming, true);
        nothing_armed_stub(); no_operations();
        uint32_t t = 1200;
        for (; t < 1800; t += 20) ui.tick(t);   // inside the guard's window (a sample every 100 ms, 8 of them): only the confirmation
        CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed_stub();
        for (; t <= 2100 && !ui.charger_test_busy(); t += 20) ui.tick(t);
        CHECK_EQ(ui.charger_test_busy(), true); CHECK_EQ(ui.charger_test_stage(), kRunningStage);
        // a second START while the run holds the session: Busy, the run goes on
        CHECK_EQ(ui.charger_test_start(true, 2200).result == RemoteStart::Result::Busy, true);
        CHECK_EQ(ui.charger_test_busy(), true);
        uint32_t now = 2300;
        for (; now <= 20000 && g_stub.requests < 1; now += 100) ui.tick(now);
        CHECK_EQ(g_stub.requests, 1);
        // CANCEL is BACK: the run stops (released to 5 V) and ends on Results
        CHECK_EQ(ui.charger_test_stop(now) == Stopped::Run, true);
        CHECK_EQ(g_stub.releases, 1);
        for (const uint32_t end = now + 20000; now <= end && ui.charger_test_busy(); now += 100) ui.tick(now);
        CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(g_stub.requests, 1);
        CHECK_EQ(ui.charger_test_stop(now) == Stopped::Nothing, true);
    }
    { // without the preset flag the draft selection in force is the run's
        fixture(); Ui ui; open(ui); tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok); settle(ui);
        const uint32_t draft = ui.charger_test_selection();
        CHECK_EQ(draft != ct::kDefaultAlgorithms, true);
        CHECK_EQ(ui.charger_test_start(false, 1300).result == RemoteStart::Result::Accepted, true);
        CHECK_EQ(ui.charger_test_selection(), draft);
    }
    { // refused at once by the preflight: the reason comes back, the footer says it, no window opens, nothing is armed
        fixture(); Ui ui; open(ui); g_stub.sink.held = true;
        const auto r = ui.charger_test_start(true, 1200);
        CHECK_EQ(r.result == RemoteStart::Result::Refused, true);
        CHECK_EQ(r.reason == ct::Reason::Busy, true);
        CHECK_EQ(ui.charger_test_view().confirming, false);
        ui.tick(1300); settle(ui, 1300);
        CHECK_EQ(footer_says("Holding PD. Release it", kCaution), true);
        ui.tick(2500);
        CHECK_EQ(ui.charger_test_busy(), false); nothing_armed_stub();
    }
    { // the Ra guard reads a cable on the plug: the Refuse stage, as on the device; CANCEL returns to Review, nothing armed
        rd_fixture(); set_cc(3300, 0); Ui ui; open(ui);
        ticks(ui, 1100, 3000);   // a dark charger: the link detaches and its list goes (a changed offer drops a confirmation)
        CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        CHECK_EQ(ui.charger_test_start(false, 3000).result == RemoteStart::Result::Accepted, true);
        ticks(ui, 3000, 3900);
        CHECK_EQ(ui.charger_test_stage(), kRefuseStage); nothing_armed();
        CHECK_EQ(ui.charger_test_stop(4000) == Stopped::Refusal, true);
        CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed();
    }
    { // a charger alone (no VBUS): the Rd and the wait as on the device; CANCEL in the wait gives the Rd back, nothing started
        fixture(); g_stub.pm.vbus_mv = 0; Ui ui; open(ui);
        ticks(ui, 1100, 3000);
        CHECK_EQ(ui.charger_test_start(true, 3000).result == RemoteStart::Result::Accepted, true);
        CHECK_EQ(g_stub.rd_run, false);
        ticks(ui, 3000, 3900);
        CHECK_EQ(ui.charger_test_stage(), kWaitStage); CHECK_EQ(g_stub.rd_run, true);
        CHECK_EQ(ui.charger_test_start(true, 3950).result == RemoteStart::Result::Busy, true);
        CHECK_EQ(ui.charger_test_stop(4000) == Stopped::Wait, true);
        CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(ui.charger_test_busy(), false);
    }
    { // CANCEL inside the guard's window: the confirmation closes and the START never goes on
        fixture(); Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
        CHECK_EQ(ui.charger_test_stop(1300) == Stopped::Confirmation, true);
        ticks(ui, 1300, 3000);
        CHECK_EQ(ui.charger_test_busy(), false); nothing_armed_stub(); no_operations();
    }
    { // a key pressed on the device inside the window drops the confirmation, as it drops the device's own
        fixture(); Ui ui; open(ui);
        CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
        press(ui, Button::Plus, 1300);
        ticks(ui, 1300, 3000);
        CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(ui.charger_test_stage(), 4); nothing_armed_stub();
    }
}
// A finished spoof run leaves its 5 V contract on the link (the driver's 30 s linger; hardware 2026-11-27, Baseus 140W, Done ->
// Results, then START refused "Ra refused. Contract live"). START from the device (Review, OK twice) and from the remote both take
// it over: the Ra goes on and the run starts. The stub judges the Ra with the driver's rule over the leftover contract.
static uint32_t finished_spoof_run(Ui& ui) {
    fixture(); g_stub.model_ra = true; g_stub.vbus_ceiling_mv = 36000; boot_home(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
    uint32_t t = 1200;
    for (; t <= 4000 && !ui.charger_test_busy(); t += 20) ui.tick(t);   // (a live source: the Rd-off gap first)
    CHECK_EQ(ui.charger_test_busy(), true); CHECK_EQ(g_stub.ra_ons, 1);
    for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    ui.tick(t); ui.tick(t + 200); t += 300;
    CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
    CHECK_EQ(ui.charger_test_stage(), 6);             // Results
    CHECK_EQ(g_stub.ra_on, false); CHECK_EQ(g_stub.rd_run, false);
    // A run ends detached (the Rd stays off, no contract): nothing lingers. The leftover START takes over is what the driver keeps after
    // a run that ended attached (a cancel inside a unit): Ready at PDO 1, 5 V, not held. Put it back as that run would leave it.
    CHECK_EQ(int(g_stub.sink.state), int(pd::SinkState::Idle));
    g_stub.sink.state = pd::SinkState::Ready; g_stub.sink.pos = 1; g_stub.sink.mv = 5000; g_stub.sink.held = false; g_stub.pm.vbus_mv = 5000; g_stub.unit_dark = false;
    return t;
}
// START beats the survey (hardware 2026-12-20, 36 V K2: 4 of the first 4 STARTs after a boot, ct_start exit 5): the attach's auto read
// was on the wire (the driver reads that as a tool: "[EMKRA] refused: busy"), so the START was dropped. The START now ends the survey
// first (what was read stays), and the run starts. From the device (two OK presses) and from the remote.
static void test_start_ends_a_running_survey_instead_of_a_busy_refusal() {
    for (const bool remote : {true, false}) {
        fixture(); g_stub.model_ra = true; g_stub.vbus_ceiling_mv = 36000;
        Ui ui; boot_home(ui);
        pd::SvCtx c; c.contract = true;
        g_stub.survey.start_auto(c, 1000);
        g_stub.reread_st.state = pd::RereadState::Running;   // the survey's wire read
        CHECK_EQ(g_stub.survey.running(), true);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        uint32_t t = 1200;
        if (remote) {
            CHECK_EQ(ui.charger_test_start(true, t).result == RemoteStart::Result::Accepted, true);
        } else {
            open(ui); review(ui); pick_builtin(ui);   // the identity picked on the Cable stage: Review, OK, OK
        }
        for (; t <= 5000 && !ui.charger_test_busy(); t += 20) ui.tick(t);
        CHECK_EQ(ui.charger_test_busy(), true);        // the run started
        CHECK_EQ(g_stub.survey_cancels, 1);            // the survey was ended, once
        CHECK_EQ(g_stub.survey.running(), false);
        CHECK_EQ(g_stub.ra_ons, 1);                    // and the Ra arm was not refused busy
        CHECK_EQ(int(g_stub.ra_why), int(emkra::Refuse::None));
    }
}
// The cable-gated list (OnePlus 120W, 2026-12-12): every Pd unit attach whose source read the presented cable asks Get_Source_Cap once;
// the stub source never answers (or the line stays Busy), so each ask is a note: the Results grid's "SOURCE list ask failed Nx" row.
static void test_a_unit_attach_that_read_the_cable_asks_for_the_list() {
    for (const bool busy : {false, true}) for (uint8_t rot = 0; rot < rotations(); ++rot) {
        fixture(); g_stub.model_ra = true; g_stub.vbus_ceiling_mv = 36000; g_stub.unit_asks = true;
        if (busy) g_stub.refresh_err = pd::Err::Busy;
        Ui ui; boot_home(ui); ui.set_rotation(rot, 1100);
        CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
        CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
        CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
        uint32_t t = 1200;
        for (; t <= 4000 && !ui.charger_test_busy(); t += 20) ui.tick(t);
        for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        ui.tick(t); ui.tick(t + 200); t += 300;
        CHECK_EQ(int(ui.charger_test_results().state()), int(ct::State::Done));
        // One ask per Pd unit attach (the run ends detached: no closing attach, and nothing to ask at it).
        const unsigned miss = ui.charger_test_results().evidence().caps_ask_miss;
        CHECK_EQ(miss, unsigned(g_stub.spoof_requests));
        CHECK_EQ(miss >= 1u, true);
        CHECK_EQ(busy ? g_stub.refresh_asks > int(miss) : g_stub.refresh_asks == int(miss), true);   // Busy is retried for a second
        CHECK_EQ(ui.charger_test_stage(), 6);   // Results
        top(ui, t); settle(ui, t);
        char name[64];
        std::snprintf(name, sizeof name, "capsask_%s_rot%u_results", busy ? "refused" : "unanswered", unsigned(rot));
        dump_panel(name);
    }
}
static void started_again(Ui& ui) {
    CHECK_EQ(g_stub.ra_ons, 2); CHECK_EQ(g_stub.ra_on, true);
    CHECK_EQ(int(g_stub.ra_why), int(emkra::Refuse::None));
    CHECK_EQ(ui.charger_test_stage() == kRunningStage || ui.charger_test_stage() == kWaitStage, true);
}
// The Ra mode detaches a live source: START keeps the Rd really off for the shared gap, then the Rd goes on and the source asks the
// presented cable (a source that never saw a detach does not, hardware 2026-11-29). A cold source keeps the plain Rd (rd_fixture tests).
static void test_a_live_source_gets_the_rd_off_gap_before_the_cable() {
    fixture(); g_stub.model_ra = true; g_stub.ra_detach = true; g_stub.needs_gap = true; g_stub.vbus_ceiling_mv = 36000;
    uint32_t t = 1200; g_stub.clock = &t;
    Ui ui; boot_home(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    CHECK_EQ(ui.charger_test_start(true, t).result == RemoteStart::Result::Accepted, true);
    for (; t <= 4000 && !g_stub.ra_on; t += 20) ui.tick(t);   // the Ra guard's window first, then the identity arms
    const uint32_t armed = t;
    for (; t <= armed + 400; t += 20) ui.tick(t);
    CHECK_EQ(g_stub.ra_on, true); CHECK_EQ(g_stub.spoof_on, true);
    CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.rd_pauses, 1);   // inside the gap: the Rd is off, the Ra and the spoof are armed
    CHECK_EQ(g_stub.spoof_requests, 0u);
    for (; t <= armed + k2::pd::kRdOffGapMs - 100; t += 20) ui.tick(t);
    CHECK_EQ(g_stub.rd_run, false);
    for (; t <= armed + k2::pd::kRdOffGapMs + 300; t += 20) ui.tick(t);
    CHECK_EQ(g_stub.rd_run, true);
    CHECK_EQ(g_stub.rd_on_while_gap, 0);     // never before the gap was over
    CHECK_EQ(g_stub.spoof_requests, 1u);     // the source came back and read the presented cable
}
// The K2 powered from the measured port (bus-powered, no host): a detach would take it dark, so no gap and no Rd pause.
static void test_a_bus_powered_k2_gets_no_rd_off_gap() {
    fixture(); g_stub.model_ra = true; g_stub.ra_detach = true; g_stub.needs_gap = true; g_stub.vbus_ceiling_mv = 36000;
    g_stub.bus_powered = true;
    uint32_t t = 1200; g_stub.clock = &t;
    Ui ui; boot_home(ui);
    CHECK_EQ(ui.charger_test_set_units(kPdOnly), true);
    CHECK_EQ(ui.charger_test_set_cable(kBuiltin), true);
    ui.charger_test_start(true, t);
    for (; t <= 6000; t += 20) ui.tick(t);
    CHECK_EQ(g_stub.rd_pauses, 0);
}
static void test_start_after_a_finished_run_takes_its_contract_over() {
    { // the device: Results -> BACK to the presets -> Cable -> Review, OK twice
        Ui ui; uint32_t t = finished_spoof_run(ui);
        press(ui, Button::Back, t); settle(ui, t);
        cable(ui, t); pick_row(ui, kBuiltinRow + 1, t);
        CHECK_EQ(ui.charger_test_stage(), 4);
        press(ui, Button::Ok, t + 100); press(ui, Button::Ok, t + 200);
        ui.tick(t + 300);
        started_again(ui);
    }
    { // the remote: START with the selection kept, confirmed once the guard's window is full
        Ui ui; uint32_t t = finished_spoof_run(ui);
        CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Accepted, true);
        ticks(ui, t, t + 1000);
        started_again(ui);
    }
    { // a user's own trigger after the run (pd attach, then pd release): START takes the released 5 V contract over (user, 2026-11-29)
        Ui ui; uint32_t t = finished_spoof_run(ui);
        g_stub.run_left = false;                     // the driver clears the mark on a user Request
        CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Accepted, true);
        ticks(ui, t, t + 1000);
        started_again(ui);
    }
    { // ... but a contract the user still holds is not START's: refused, nothing started
        Ui ui; uint32_t t = finished_spoof_run(ui);
        g_stub.run_left = false;
        g_stub.sink.held = true;
        ui.charger_test_start(false, t);             // refused at the remote's door or by the Ra mode: either way nothing runs
        ticks(ui, t, t + 1000);
        CHECK_EQ(g_stub.ra_on, false);
        CHECK_EQ(ui.charger_test_stage(), 4);
    }
}
// "Do not disturb the connection": a load behind the K2 (the inline latch) means nothing new transmits, whatever the level.
static void inline_now() { g_stub.pm_online = true; g_stub.pm.vbus_mv = 3000; g_stub.pm.current_ma = 500; }   // a live sink on a part-way VBUS: the ticks latch the link
static void test_inline_at_entry_touches_nothing() {
    rd_fixture();
    Ui ui; open(ui);
    inline_now();
    for (uint32_t t = 1200; t < 3000; t += 20) ui.tick(t);
    nothing_armed_stub(); no_operations();
    review(ui, 3100);                                                            // the Tests, Cable and Review steps read nothing either
    for (uint32_t t = 3200; t < 5000; t += 20) ui.tick(t);
    CHECK_EQ(ui.charger_test_stage(), 4);
    nothing_armed_stub(); no_operations();   // scans counts the VCONN e-marker read
}
// START is refused with the live-sink reason: nothing presented, asked or armed.
static void test_start_is_refused_inline() {
    rd_fixture();
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_cable(ctcable::Choice{}), true);
    review(ui);
    inline_now();
    for (uint32_t t = 1300; t < 1700; t += 20) ui.tick(t);
    CHECK_EQ(ui.link().inline_mode(), true);
    start_run(ui, 1800);
    CHECK_EQ(ui.charger_test_busy(), false); CHECK_EQ(ui.charger_test_stage(), 4);
    CHECK_EQ(footer_says("load attached", kCaution), true);
    nothing_armed_stub(); no_operations(); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.ra_on, false);
}
// A load that latches while START waits for the charger ends the wait: the Rd and the identity go back, nothing is read.
static void test_inline_latch_during_the_wait_restores_the_port() {
    rd_fixture(); g_stub.vbus_on_rd = false;                                     // VBUS never comes: the wait stays open
    Ui ui; open(ui);
    CHECK_EQ(ui.charger_test_set_cable(ctcable::Choice{}), true);
    review(ui);
    start_press(ui, 1400); confirm_press_nowait(ui, 1500);
    CHECK_EQ(ui.charger_test_stage(), kWaitStage);
    CHECK_EQ(g_stub.rd_run, true);
    const int scans = g_stub.scans;
    inline_now();
    for (uint32_t t = 1520; t < 2200; t += 20) { fusb302::service(); ui.tick(t); }
    CHECK_EQ(ui.link().inline_mode(), true);
    CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(g_stub.rd_run, false); CHECK_EQ(g_stub.spoof_on, false); CHECK_EQ(g_stub.ra_on, false);
    CHECK_EQ(g_stub.scans, scans);                                               // nothing was read on the way out
    CHECK_EQ(int(ui.charger_test_results().reason()), int(ct::Reason::Inline));
}

// OEM levels by their watts (oem_watts.hpp): a VOOC-family charger detected at 5 V (opener 0xA8). Medium: the ident alone, every
// level not tested. Deep: the ceiling stage stood at 0x06D under 11.02 V (120 W claimed): every SuperVOOC level claimed. The Results
// grid reads "VOOC" [detected, 20W] and "SVOOC" [50W 65W 100W 120W]; the renders (K2_DUMP) cover all four rotations.
static void vooc_detects(int proto) {   // the adapter clocked the ident (0xA8): a VOOC-family session ends Detected, no voltage proof
    const auto p = static_cast<k2::fc::Proto>(proto);
    const bool vooc = p == k2::fc::Proto::Vooc || p == k2::fc::Proto::SuperVooc || p == k2::fc::Proto::SuperVooc65;
    g_stub.fc_status_fail = vooc ? int(k2::fc::Fail::Detected) : 0;
    g_stub.fc_status_ident = vooc ? 0xA8 : 0;
}
static void vooc_silent(int proto) {   // no opener after either wake: the family ends NoAnswer
    const auto p = static_cast<k2::fc::Proto>(proto);
    const bool vooc = p == k2::fc::Proto::Vooc || p == k2::fc::Proto::SuperVooc || p == k2::fc::Proto::SuperVooc65;
    g_stub.fc_status_fail = vooc ? int(k2::fc::Fail::NoAnswer) : 0;
    g_stub.fc_status_ident = 0;
}
static void vooc_watts_run(Ui& ui, uint32_t& t, ct::Level level, uint8_t rot, uint16_t ceiling = 0x06D, int32_t vmax_mv = 11020, bool silent = false) {
    six_pdo_fixture();
    if (level == ct::Level::Deep) {   // the ladder went on under every ask up to `ceiling`
        g_stub.svooc_n_asks = 4;
        const uint16_t asks[4] = {0x032, 0x041, 0x064, 0x06D};
        for (unsigned i = 0; i < 4; ++i) g_stub.svooc_asks[i] = std::min(asks[i], ceiling);
        g_stub.svooc_ceiling = ceiling;
        g_stub.svooc_after = uint8_t(svooc::kAcceptPolls);
        g_stub.svooc_vmax_mv = vmax_mv;
    }
    constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Vooc), uint8_t(ct::Unit::SuperVooc), uint8_t(ct::Unit::SuperVooc65), uint8_t(ct::Unit::Pd)};
    open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
    CHECK_EQ(ui.charger_test_set_units(kUnits), true);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(level)), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.fc_start_hook = silent ? vooc_silent : vooc_detects;
    bool mid = false;
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) {
        ui.tick(t);
        const auto& st = ui.charger_test_results().steps();
        if (silent && !mid && !st.empty() && st[0].algorithm == A::Vooc && st[0].verdict == ct::Verdict::Skip) {   // the running frame of a silent unit
            mid = true; settle(ui, t);
            char nm[64]; std::snprintf(nm, sizeof nm, "vooc_silent_running_rot%u", unsigned(rot)); dump_panel(nm);
        }
    }
    g_stub.fc_start_hook = nullptr;
    g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
}
// The VOOC family asks for no voltage: its Running window line names the range alone (absolute bounds, no set), no error, and
// the bar shows the band with no tick. K2_DUMP: running_vooc_rot<r>.
static void test_vooc_running_window_is_the_range() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        if (rot && !std::getenv("K2_DUMP")) break;
        Ui ui;
        six_pdo_fixture();
        constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Vooc), uint8_t(ct::Unit::SuperVooc), uint8_t(ct::Unit::SuperVooc65), uint8_t(ct::Unit::Pd)};
        open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
        CHECK_EQ(ui.charger_test_set_units(kUnits), true);
        review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        g_stub.fc_start_hook = vooc_detects;
        unsigned checked = 0, bad = 0;
        bool dumped = false;
        for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            const auto& r = ui.charger_test_results();
            if (ui.charger_test_stage() != kRunningStage || r.steps().empty() || r.index() >= r.steps().size() || r.interlude() != ct::Interlude::None) continue;
            const ct::PassBand b = r.band_now();
            if (b.centred || b.hi < b.lo || ui.painting()) continue;
            if (!dumped && std::getenv("K2_DUMP")) { dumped = true; char nm[40]; std::snprintf(nm, sizeof nm, "running_vooc_rot%u", unsigned(rot)); dump_screen(nm); }
            if (rot) continue;
            runview::Bounds bd; runview::put_bounds(bd, int(r.steps()[r.index()].mv), b, false);
            ++checked;
            const bool lo = bound_shows(bd.lo.view(), false, kDim) || bound_shows(bd.lo.view(), false, kError);
            const bool hi = bound_shows(bd.hi.view(), true, kDim) || bound_shows(bd.hi.view(), true, kError);
            bad += !lo || !hi || !bd.set.empty() || !err_shows("", kFaint) || !bar_marks(kFocus).empty() || bar_band().first < 0;
        }
        g_stub.fc_start_hook = nullptr;
        g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
        if (!rot) {
            std::printf("[vooc] range window on %u ticks, %u wrong\n", checked, bad);
            CHECK_EQ(checked > 0, true);
            CHECK_EQ(bad, 0u);
        }
    }
}
// A charger that never clocked after either wake: the family rows are skips ("no answer"), not fails; the grid folds them into
// "No reply" and the Detail footer reads the phrase. The renders cover all four rotations.
static void test_vooc_family_silent_reads_no_answer() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui ui; uint32_t t;
        vooc_watts_run(ui, t, ct::Level::Medium, rot, 0, 0, true);
        const auto& r = ui.charger_test_results();
        unsigned fam = 0;
        for (const auto& s : r.steps()) {
            const bool f = s.algorithm == A::Vooc || s.algorithm == A::SuperVooc || s.algorithm == A::SuperVooc65;
            if (!f) continue;
            ++fam;
            CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
            CHECK_EQ(s.detail, uint8_t(k2::fc::Fail::NoAnswer));
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        CHECK_EQ(fam >= 3, true);
        char name[64];
        std::snprintf(name, sizeof name, "vooc_silent_rot%u", unsigned(rot)); dump_panel(name);
        for (int k = 0; k < 3; ++k) { press(ui, Button::Plus, t); settle(ui, t); t += 200; }   // PPS, Xiaomi, then the no-reply group
        std::snprintf(name, sizeof name, "vooc_silent_rot%u_row2", unsigned(rot)); dump_panel(name);
        press(ui, Button::Ok, t); ui.tick(t); settle(ui, t); t += 200;
        CHECK_EQ(ui.charger_test_stage(), 7);
        std::snprintf(name, sizeof name, "vooc_silent_rot%u_steps", unsigned(rot)); dump_panel(name);
        press(ui, Button::Ok, t); ui.tick(t); t += 20;
        CHECK_EQ(ui.charger_test_stage(), 7);   // the step's toast, no Detail page
        std::snprintf(name, sizeof name, "vooc_silent_rot%u_toast", unsigned(rot)); dump_panel(name);
    }
}
// A charger with no vivo protocol: the 5 V request gets no frame (NoResponse). Every VIVO row is a skip ("no reply"), not a fail; the
// grid folds it into "No reply" and the Detail footer reads the engine's words. The renders cover all four rotations.
static void vivo_silent(int proto) { g_stub.fc_status_fail = proto == int(k2::fc::Proto::Vivo) ? int(k2::fc::Fail::NoResponse) : 0; g_stub.fc_status_ident = 0; }
static void test_silent_vivo_reads_no_reply_not_a_fail() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui ui;
        six_pdo_fixture();
        constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Vivo), uint8_t(ct::Unit::Pd)};
        open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
        CHECK_EQ(ui.charger_test_set_units(kUnits), true);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium)), true);
        review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        g_stub.fc_start_hook = vivo_silent;
        uint32_t t = 1500;
        bool mid = false;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            // The running grid right after the silent unit's first step ended: dim and struck, never a red cell (the frame to set beside vooc_silent_running).
            const auto& st = ui.charger_test_results().steps();
            if (!mid && !st.empty() && st[0].algorithm == A::Vivo && st[0].verdict == ct::Verdict::Skip) {
                mid = true; settle(ui, t);
                char nm[64]; std::snprintf(nm, sizeof nm, "vivo_none_running_rot%u", unsigned(rot)); dump_panel(nm);
            }
        }
        CHECK_EQ(mid, true);
        g_stub.fc_start_hook = nullptr;
        g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
        CHECK_EQ(ui.charger_test_stage(), 6);
        ui.tick(t); t += 200; ui.tick(t); t += 200;
        settle(ui, t);
        unsigned vivo = 0;
        for (const auto& s : ui.charger_test_results().steps()) {
            if (s.algorithm != A::Vivo) continue;
            ++vivo;
            CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
            CHECK_EQ(s.detail, uint8_t(k2::fc::Fail::NoResponse));
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        CHECK_EQ(vivo >= 2, true);
        char name[64];
        std::snprintf(name, sizeof name, "vivo_none_rot%u", unsigned(rot)); dump_panel(name);
        for (int k = 0; k < 3; ++k) { press(ui, Button::Plus, t); settle(ui, t); t += 200; }
        std::snprintf(name, sizeof name, "vivo_none_rot%u_row2", unsigned(rot)); dump_panel(name);
        press(ui, Button::Ok, t); ui.tick(t); settle(ui, t); t += 200;
        CHECK_EQ(ui.charger_test_stage(), 7);
        std::snprintf(name, sizeof name, "vivo_none_rot%u_steps", unsigned(rot)); dump_panel(name);
        press(ui, Button::Ok, t); ui.tick(t); t += 20;
        CHECK_EQ(ui.charger_test_stage(), 7);   // the step's toast, no Detail page
        std::snprintf(name, sizeof name, "vivo_none_rot%u_toast", unsigned(rot)); dump_panel(name);
    }
}
// A PD-only charger: QC2 (with its Class B rows), QC3 and UFCS get no first handshake. Each unit is a skip ("no reply") at once: the
// Running grid shows its one dim cell, never a red one, and Results folds them into "No reply".
static void qc_silent(int proto) {
    const auto p = static_cast<k2::fc::Proto>(proto);
    const bool qc = p == k2::fc::Proto::Qc2 || p == k2::fc::Proto::Qc3 || p == k2::fc::Proto::Ufcs;
    g_stub.fc_status_fail = qc ? int(k2::fc::Fail::NoHandshake) : 0;
    g_stub.fc_status_ident = 0;
}
static void test_silent_qc_reads_no_reply_not_a_fail() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui ui;
        six_pdo_fixture();
        constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Qc2), uint8_t(ct::Unit::Qc3), uint8_t(ct::Unit::Ufcs), uint8_t(ct::Unit::Pd)};
        open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
        CHECK_EQ(ui.charger_test_set_units(kUnits), true);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium)), true);
        review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        g_stub.fc_start_hook = qc_silent;
        uint32_t t = 1500;
        bool mid = false, late = false;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
            ui.tick(t);
            const auto& st = ui.charger_test_results().steps();
            if (!late) for (const auto& y : st) if (y.algorithm == A::Ufcs && y.verdict == ct::Verdict::Skip) {
                late = true; settle(ui, t);   // QC2, QC3 and UFCS all settled: three dim "No reply" cells
                char nm[64]; std::snprintf(nm, sizeof nm, "qc_none_running_late_rot%u", unsigned(rot)); dump_panel(nm);
                break;
            }
            if (!mid && !st.empty() && st[0].algorithm == A::Qc2 && st[0].verdict == ct::Verdict::Skip) {
                mid = true; settle(ui, t);
                char nm[64]; std::snprintf(nm, sizeof nm, "qc_none_running_rot%u", unsigned(rot)); dump_panel(nm);
            }
        }
        CHECK_EQ(mid, true);
        CHECK_EQ(late, true);
        g_stub.fc_start_hook = nullptr;
        g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
        CHECK_EQ(ui.charger_test_stage(), 6);
        ui.tick(t); t += 200; ui.tick(t); t += 200;
        settle(ui, t);
        unsigned silent = 0;
        for (const auto& s : ui.charger_test_results().steps()) {
            if (s.algorithm != A::Qc2 && s.algorithm != A::Qc3 && s.algorithm != A::Ufcs && s.algorithm != A::Qc2ClassB && s.algorithm != A::Qc3ClassB) continue;
            ++silent;
            CHECK_EQ(s.verdict == ct::Verdict::Skip, true);
            CHECK_EQ(s.detail, uint8_t(k2::fc::Fail::NoHandshake));
            CHECK_EQ(result_layout::is_no_answer(s), true);
        }
        CHECK_EQ(silent >= 5, true);
        char name[64];
        std::snprintf(name, sizeof name, "qc_none_rot%u", unsigned(rot)); dump_panel(name);
    }
}
// pattern usb-a-dpdm-open: a source that never spoke PD, D+/D- read open by the DCP check. The first QC unit's silence is the one
// confirming attempt; every D+/D- unit then reads "lines open", one "No D+/D-" word in Results, the cause in the footer. A PD source
// with the same reading gets no cause (the check does not run there), and short lines keep the plain "No reply".
static void open_lines_run(Ui& ui, uint32_t& t, uint8_t rot, bool pd_source, int dcp) {
    fixture();
    if (pd_source) six_pdo_fixture(); else { g_stub.caps.valid = false; g_stub.caps.num_pdos = 0; g_stub.caps.active_cc = 0; }
    g_stub.dcp_lines = dcp;
    constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Qc2), uint8_t(ct::Unit::Qc3), uint8_t(ct::Unit::Ufcs)};
    open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
    CHECK_EQ(ui.charger_test_set_units(kUnits), true);
    CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium)), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.fc_start_hook = qc_silent;
    t = 1500;
    for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    g_stub.fc_start_hook = nullptr;
    g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
}
static void test_open_dpdm_lines_read_one_cause() {
    for (uint8_t rot = 0; rot < rotations(); ++rot) {
        Ui ui; uint32_t t;
        open_lines_run(ui, t, rot, false, 1);
        unsigned open_rows = 0, other = 0;
        for (const auto& s : ui.charger_test_results().steps()) {
            if (s.group == ct::Group::Pd) continue;
            if (s.reason == ct::Reason::LinesOpen) { ++open_rows; CHECK_EQ(result_layout::is_lines_open(s), true); }
            else ++other;
        }
        CHECK_EQ(open_rows >= 5, true);
        CHECK_EQ(other, 0u);
        CHECK_EQ(int(ui.charger_test_results().evidence().dpdm), int(ct::Lines::Open));
        // the Results fold says it in one word; a step's toast names both causes
        char name[64];
        std::snprintf(name, sizeof name, "dpdm_open_rot%u", unsigned(rot)); dump_panel(name);
        bool open_toast = false;   // the rows behind the word: OK on one names both causes
        for (int n = 0; n < 12 && !open_toast; ++n) {
            top(ui, t); move(ui, unsigned(n), t); press(ui, Button::Ok, t); ui.tick(t += 100); settle(ui, t);
            if (ui.charger_test_stage() != 7) continue;
            open_toast = ok_toast(ui, t) == "Open. Flip or data cable";
            if (open_toast) { std::snprintf(name, sizeof name, "dpdm_open_rows_rot%u", unsigned(rot)); dump_panel(name); }
            press(ui, Button::Back, t); ui.tick(t += 100); settle(ui, t);
        }
        CHECK_EQ(open_toast, true);
    }
    {   // a PD source: the same reading gives no cause, the units keep their plain no-reply skips
        Ui ui; uint32_t t;
        open_lines_run(ui, t, 0, true, 1);
        for (const auto& s : ui.charger_test_results().steps()) CHECK_EQ(s.reason == ct::Reason::LinesOpen, false);
    }
    {   // short lines: a genuine no reply stays a no reply
        Ui ui; uint32_t t;
        open_lines_run(ui, t, 0, false, 2);
        for (const auto& s : ui.charger_test_results().steps()) CHECK_EQ(s.reason == ct::Reason::LinesOpen, false);
    }
}
static void test_vooc_family_results_read_watts_levels() {
    struct Scene { const char* name; ct::Level level; uint16_t ceiling; int32_t vmax_mv; };
    // deep69: the ladder stood at 6.3 A under 11.0 V (69 W): 50 and 65 W claimed, 100 and 120 W not reached
    constexpr Scene kScenes[] = {{"medium", ct::Level::Medium, 0, 0}, {"deep", ct::Level::Deep, 0x06D, 11020},
                                 {"deep69", ct::Level::Deep, 0x03F, 11000}};
    for (const Scene& sc : kScenes)
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            const ct::Level level = sc.level;
            Ui ui; uint32_t t;
            vooc_watts_run(ui, t, level, rot, sc.ceiling, sc.vmax_mv);
            const auto& r = ui.charger_test_results();
            unsigned detected = 0;
            for (const auto& s : r.steps())
                detected += (s.algorithm == A::Vooc || s.algorithm == A::SuperVooc || s.algorithm == A::SuperVooc65) &&
                            s.verdict == ct::Verdict::Pass && s.detail == uint8_t(k2::fc::Fail::Detected);
            CHECK_EQ(detected >= 1, true);
            if (!detected && rot == 0)
                for (const auto& s : r.steps())
                    std::printf("[oem-watts] step alg %u mv %u verdict %u reason %u detail %u\n", unsigned(s.algorithm), unsigned(s.mv),
                                unsigned(s.verdict), unsigned(s.reason), unsigned(s.detail));
            if (level == ct::Level::Deep && rot == 0)
                std::printf("[oem-watts] deep: svooc_end %u word 0x%03X vmax %u\n", unsigned(r.evidence().svooc_end),
                            unsigned(r.evidence().svooc_word), unsigned(r.evidence().svooc_vmax_mv));
            const char* lv = sc.name;
            char name[64];
            std::snprintf(name, sizeof name, "oem_watts_%s_rot%u", lv, unsigned(rot)); dump_panel(name);
            if (sc.ceiling == 0x06D) {   // "SV cap <=11.0V 10.9A 120W": two grid lines, both on top of its Steps page (user, 2026-11-30)
                bool found = false;
                for (unsigned k = 0; k < 24 && !found; ++k) {
                    top(ui, t); move(ui, k, t); settle(ui, t);
                    if (ui.charger_test_cursor() != k) break;
                    press(ui, Button::Ok, t); settle(ui, t);
                    found = ui.charger_test_stage() == 7 && std::string(ui.charger_test_steps_label()) == "SV cap";
                    if (found) {
                        if (rot == 0) {
                            const int top_y = family_list_top();
                            if (top_y < kit::kBodyY + kit::kResultRowH + kit::kResultRowH / 2) std::fprintf(stderr, "[sv-cap] list top %d\n", top_y);
                            CHECK_EQ(top_y >= kit::kBodyY + kit::kResultRowH + kit::kResultRowH / 2, true);   // the second line too
                            int ink = 0;   // the second line repeats the label, as on the grid
                            for (int y = kit::kBodyY + kit::kResultRowH + 2; y < kit::kBodyY + 2 * kit::kResultRowH - 2; ++y)
                                for (int x = 4; x < kit::kResultLabelW - 4; ++x) ink += PANEL[y * LCD_WIDTH + x] != kBg;
                            CHECK_EQ(ink > 0, true);
                        }
                        std::snprintf(name, sizeof name, "oem_watts_%s_rot%u_svcap", lv, unsigned(rot)); dump_panel(name);
                    }
                    press(ui, Button::Back, t); settle(ui, t);
                    CHECK_EQ(ui.charger_test_stage(), 6);
                    CHECK_EQ(unsigned(ui.charger_test_cursor()), k);   // BACK lands on the same row
                }
                CHECK_EQ(found, true);
                top(ui, t); settle(ui, t);
            }
            // the SVOOC level row (PD leads the grid, then the vendor rows: VOOC, SVOOC), its footer; it opens its own units' steps
            bool svooc = false;
            for (unsigned k = 0; k < 12 && !svooc; ++k) {
                top(ui, t); move(ui, k, t); settle(ui, t); t += 200;
                if (ui.charger_test_cursor() != k) break;
                std::snprintf(name, sizeof name, "oem_watts_%s_rot%u_row2", lv, unsigned(rot)); dump_panel(name);
                press(ui, Button::Ok, t); ui.tick(t); settle(ui, t); t += 200;
                svooc = ui.charger_test_stage() == 7 && std::string(ui.charger_test_steps_label()) == "SVOOC";
                if (!svooc) { press(ui, Button::Back, t); settle(ui, t); }
            }
            CHECK_EQ(svooc, true);
            if (rot != 0 && rot != 3) continue;
            CHECK_EQ(ui.charger_test_stage(), 7);
            CHECK_EQ(ui.list_state().count, 2);   // the SVOOC and SVOOC65 detections, not VOOC's (user, 2026-11-30)
            std::snprintf(name, sizeof name, "oem_watts_%s_rot%u_steps", lv, unsigned(rot)); dump_panel(name);
            press(ui, Button::Ok, t); ui.tick(t); t += 20;
            CHECK_EQ(ui.charger_test_stage(), 7);   // the step's toast, no Detail page
            std::snprintf(name, sizeof name, "oem_watts_%s_rot%u_toast", lv, unsigned(rot)); dump_panel(name);
        }
}

// A VOOC-family run by level: the SuperVOOC trigger stage follows Medium and Deep, never Light (detection only).
// K2_DUMP: vooc_results_<level>_rot<r>_k<n> (the grid scrolled down n units).
static void test_vooc_results_by_level() {
    struct Scene { const char* name; ct::Level level; };
    constexpr Scene kScenes[] = {{"deep", ct::Level::Deep}, {"medium", ct::Level::Medium}, {"light", ct::Level::Light}};
    for (const Scene& sc : kScenes)
        for (uint8_t rot = 0; rot < rotations(); ++rot) {
            if (rot && !std::getenv("K2_DUMP")) break;
            Ui ui; uint32_t t;
            vooc_watts_run(ui, t, sc.level, rot);
            CHECK_EQ(ui.charger_test_results().evidence().svooc_end != 0, sc.level != ct::Level::Light);
            for (unsigned k = 0; k < 8 && std::getenv("K2_DUMP"); ++k) {
                char name[64];
                std::snprintf(name, sizeof name, "vooc_results_%s_rot%u_k%u", sc.name, unsigned(rot), k); dump_panel(name);
                press(ui, Button::Plus, t); settle(ui, t); t += 200;
            }
        }
}

// The Xiaomi (SVID 0x2717) unit on the three hardware cases and a source without the SVID: a PD-only run on the list the source
// re-announced after the chain (the sink's trace keeps the list from before it). K2_DUMP=dir writes dir/k2_mi_<case>_rot<r>.panel
// (the Results grid, scrolled to the Xiaomi row) and k2_mi_<case>_steps / _toast (the row's Steps and its first mode's toast).
struct MiCase { const char* name; std::array<uint32_t, 7> before, after; uint8_t n; bool svid, authed; uint8_t finish, modes; uint16_t cable_ma = 5000; };
static const MiCase kMiCases[] = {
    {"bank", {0x0201912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000640C8, 0xC0DC323C, 0xC1903228},
             {0x0001912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000640C8, 0xC0DC3264, 0xC1903228}, 7, true, true, 8, 1},
    {"fh22", {0x0A81912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9A43264, 0},
             {0x0A81912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9A43264, 0}, 6, true, true, 8, 0},
    {"cuk", {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9903264},
            {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC3278, 0xC9903278}, 7, true, true, 0x0A, 2},
    // c) on a 6 A cable (the Xiaomi 6A cable): the two 6 A modes are tested ("Mi 66W" at 11 V 6 A), not skipped for the cable
    {"cuk6a", {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0xC9903264},
              {0x0A01912C, 0x0002D12C, 0x0003C12C, 0x0004B12C, 0x000641F4, 0xC8DC3278, 0xC9903278}, 7, true, true, 0x0A, 2, 6000},
    {"nosvid", {0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0, 0},
               {0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0, 0}, 5, false, false, 0, 0},
    // the SVID heard (the vendor fact "Xiaomi"), the auth never completed: the chain is skipped
    {"noauth", {0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0, 0},
               {0x0A01912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC8DC3264, 0, 0}, 5, true, false, 0, 0},
};
static void mi_case_fixture(const MiCase& c) {
    fixture();
    g_stub.caps.num_pdos = c.n;
    for (uint8_t i = 0; i < c.n; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(c.after[i]);
    g_stub.cable_limits.max_mv = 20000; g_stub.cable_limits.max_ma = c.cable_ma; g_stub.cable_limits.observed = true;   // a read cable
    g_stub.vbus_ceiling_mv = 21000;   // every PD level the source offers comes (a clean run)
    g_stub.sink.xiaomi_svid = g_stub.mi_svid = c.svid; g_stub.sink.xiaomi_authed = g_stub.mi_authed = c.authed;
    g_stub.vdm.xiaomi = c.svid;   // the SVID heard on the wire: the page's vendor fact reads "Xiaomi"
    if (c.authed) {
        auto& x = g_stub.mi_xm;
        x.authed = true; x.reannounced = true; x.last_step = c.finish; x.finish = c.finish;
        x.n_pre = c.n;
        for (uint8_t i = 0; i < c.n; ++i) x.pre[i] = c.before[i];
    }
    g_stub.xm = g_stub.mi_xm;
}
static void run_mi_case(Ui& ui, const MiCase& c, uint32_t& t) {
    mi_case_fixture(c);
    ui.init(0); ui.set_rotation(0, 0); ui.tick(1000); ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1100);
    settle(ui, 1100);
    tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok); settle(ui);    // PD only
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100);
}
static void test_xiaomi_unit_scenes() {
    for (const MiCase& c : kMiCases) {
        Ui ui; uint32_t t = 0;
        run_mi_case(ui, c, t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        // one Xiaomi row on every case: the chain row plus each mode the diff found (bank: PPS 11V 3A->5A; fh22: none; cuk: both
        // PPS APDOs 5A->6A; nosvid: the chain row alone, skipped)
        const FamilyPick mi = pick_family(ui, "Xiaomi");
        // a chain that did not run leaves no row (a "Skipped" word); cuk's row holds the chain, its two skipped modes a "Skipped" line
        const std::string_view who = c.name;
        const bool no_row = who == "nosvid" || who == "noauth";
        CHECK_EQ(mi.line >= 0, !no_row);
        if (!no_row) CHECK_EQ(mi.count, who == "cuk" ? 1u : unsigned(c.modes) + 1);
        {   // the grid row: the unlocked modes alone; "auth" passed when nothing unlocked, skipped when the chain did not run
            result_layout::Layout l; result_layout::build(l, ui.charger_test_results().steps());
            std::string g;
            result_layout::Tone first = result_layout::Tone::Dim;
            for (size_t i = 0; i < l.row_count; ++i) {   // its row, or its "Skipped" line past the family word
                const auto& row = l.rows[i];
                const bool left = row.part == result_layout::Part::Unrun && std::string_view(l.tokens[row.first].text) == "Xiaomi";
                if (row.header || (std::string_view(row.label) != "Xiaomi" && !left)) continue;
                if (g.empty()) first = l.tokens[row.first + left].tone;
                for (unsigned k = row.first + unsigned(left); k < unsigned(row.first) + row.count; ++k) { if (!g.empty()) g += ' '; g += l.tokens[k].text; }
            }
            const std::string_view n = c.name;
            // a chain that did not run is the "Skipped" row's word "Xiaomi", no row of its own
            const bool word = n == "nosvid" || n == "noauth";
            CHECK_STR(g.c_str(), n == "bank" ? "55W" : n == "fh22" ? "auth" : word ? "" : n == "cuk" ? "auth 66W cable 120W cable" : "66W 120W");
            if (n == "fh22" || n == "cuk") CHECK_EQ(int(first), int(result_layout::Tone::Pass));
        }
        {   // one Xiaomi entry on the grid the page builds, no OEM row (identity facts are the shell's, user 2026-12-10)
            const auto steps = ui.charger_test_results().steps();
            result_layout::CompactGrid g;
            std::array<result_layout::CompactLine, result_layout::kMaxLines> ln;
            result_layout::OemNotes oem; oem.headers = false;
            result_layout::build_compact(g, result_layout::kGridMetrics, ln, steps, oem, ui.charger_test_results().sweep_view());
            unsigned mi = 0, oem_rows = 0;
            for (size_t r = 0; r < g.row_count; ++r) {
                char dec[24];
                const std::string_view lbl = strpack::unpack(result_layout::row_label(g, r), dec);
                mi += lbl == "Xiaomi" || lbl == "Mi Turbo";
                oem_rows += lbl == "OEM";
            }
            const std::string_view n = c.name;
            CHECK_EQ(mi, n == "nosvid" || n == "noauth" ? 0u : 1u);
            CHECK_EQ(oem_rows, 0u);
        }
        unsigned modes = 0, cable_skips = 0, tested = 0;
        for (const auto& s : ui.charger_test_results().steps()) {
            if (!ct::is_mi_mode(s)) continue;
            modes++;
            cable_skips += s.verdict == ct::Verdict::Skip && s.reason == ct::Reason::CableLimit;
            tested += s.verdict == ct::Verdict::Pass || s.verdict == ct::Verdict::Fail;
        }
        CHECK_EQ(modes, unsigned(c.modes));
        // a mode over the cable is skipped "cable limit" (cuk on a 5 A cable); on a 6 A cable it is tested (never above the offer)
        if (c.modes && c.cable_ma > 5000) { CHECK_EQ(cable_skips, 0u); CHECK_EQ(tested, unsigned(c.modes)); }
        if (c.modes == 2 && c.cable_ma == 5000) CHECK_EQ(cable_skips, 2u);
        const auto calm = [&] { for (int i = 0; i < 64 && ui.painting(); ++i) ui.tick(t += 100); };
        for (const uint8_t rot : {0, 1, 2, 3}) {
            ui.set_rotation(rot, t); calm();
            top(ui, t); calm();
            if (rot == 0 && std::string_view(c.name) == "bank") {   // the best line's "Mi 55W" wears the blue MI badge
                int blue = 0;
                for (int y = k2::runlay::kResBestY; y < k2::runlay::kResBestY + kSmall.height; ++y)
                    for (int x = kOx; x < kOx + 208; ++x) blue += g_panel[y * LCD_WIDTH + x] == kit::kKindFill[int(kit::OfferKind::Fc)];
                CHECK_EQ(blue > kit::kBadgeW * kit::kBadgeH / 2, true);
            }
            const int line = pick_family(ui, "Xiaomi").line;
            for (int k = 0; k < line; ++k) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }
            char name[48]; std::snprintf(name, sizeof name, "mi_%s_rot%u", c.name, unsigned(rot));
            dump_screen(name);
            if (line >= 0) {   // the Xiaomi row's label is the blue MI badge, grey when no cell ran (chain or both modes skipped)
                const std::string_view n = c.name;
                int blue = 0;
                for (int i = 0; i < LCD_WIDTH * LCD_HEIGHT; ++i) blue += g_panel[i] == kit::kKindFill[int(kit::OfferKind::Fc)];
                CHECK_EQ(blue > 0, n != "nosvid" && n != "noauth");
            }
            if (line >= 0) {   // the row's Steps and its first mode's toast, every rotation
                press(ui, Button::Ok); ui.tick(t += 100); calm();
                std::snprintf(name, sizeof name, "mi_%s_steps_rot%u", c.name, unsigned(rot)); dump_screen(name);
                if (ui.charger_test_stage() == 7) {
                    if (ui.list_state().count > 1) { press(ui, Button::Plus); ui.tick(t += 100); calm(); }
                    press(ui, Button::Ok); ui.tick(t += 100); calm();
                    std::snprintf(name, sizeof name, "mi_%s_toast_rot%u", c.name, unsigned(rot)); dump_screen(name);
                }
                press(ui, Button::Back); ui.tick(t += 100); calm();
            }
        }
        ui.set_rotation(0, t);
    }
}


// Stage footers are floating toasts, never persistent: each times out after kToastDefaultMs, and the repaint that clears it does
// not raise it again (Results, Steps, Detail, and Review, whose pill covers the START hint).
static void toast_times_out(const char* what, Ui& ui, uint32_t& t) {
    ticks_for(ui, t, 3000);
    settle(ui, t);
    if (ui.context().toast.active(t) || ui.context().toast.drawn) std::fprintf(stderr, "toast persists on %s\n", what);
    CHECK_EQ(ui.context().toast.active(t), false);
    CHECK_EQ(ui.context().toast.drawn, false);
    ticks_for(ui, t, 3000);
    CHECK_EQ(ui.context().toast.active(t), false);
}
static void test_toasts_time_out() {
    six_pdo_fixture(); Ui ui; uint32_t t;
    finished_results(ui, t);
    toast_times_out("results", ui, t);
    press(ui, Button::Ok, t); t += 200; ui.tick(t); settle(ui, t);
    toast_times_out("steps", ui, t);
    press(ui, Button::Ok, t); t += 200; ui.tick(t); settle(ui, t);
    toast_times_out("detail", ui, t);
    {   Ui r; open(r); review(r); uint32_t u = 1300; r.tick(u);
        toast_times_out("review", r, u);
        CHECK_EQ(r.charger_test_stage(), 4);   // the START hint is back, nothing left over it
    }
}

static void test_transient_current_spike_does_not_abort_run() {
    // Regression (150819-deep-b4d5): a dark charger wakes on START even with a 0->5V inrush spike, and a single raw
    // current spike mid-run (e.g. transcap 1-avg 140 us sample during PPS steps) does not latch inline / fail the run.
    fixture();
    g_stub.pm.vbus_mv = 0;
    g_stub.vbus_on_rd = true;
    g_stub.caps.valid = false;
    g_stub.caps.num_pdos = 0;
    g_stub.caps.active_cc = 0;
    Ui ui;
    open(ui);
    review(ui);
    g_hook_t0 = 1300;
    start_press(ui, 1300);
    confirm_press_nowait(ui, 1300);
    // Wake the charger with a brief 2-tick inrush spike as VBUS rises.
    g_stub.pm.vbus_mv = 5000;
    g_stub.pm.current_ma = 250;
    ui.tick(1350);
    ui.tick(1370);
    g_stub.pm.current_ma = 0;
    finish_wait(ui, 1370, caps_after_700ms);
    CHECK_EQ(ui.charger_test_stage(), kRunningStage);
    CHECK_EQ(ui.link().inline_mode(), false);
    // Mid-run single-tick and 2-tick current spikes (even across a 470 ms gap) must not latch inline.
    uint32_t t = g_wait_end + 100;
    for (int i = 0; i < 12 && ui.charger_test_busy(); ++i) {
        g_stub.pm.current_ma = (i == 2 || i == 8 || i == 9) ? 140 : 0;
        t += (i == 9) ? 470 : 20;
        ui.tick(t);
    }
    CHECK_EQ(ui.link().inline_mode(), false);
}
// ---- Settings > Huawei/Samsung tests off (the default of a fresh K2): FCP, SCP and AFC leave the presets, the Custom list and the plan ----
namespace hidden_legacy {
constexpr uint32_t kLegacy = ct::bit(A::Fcp) | ct::bit(A::Scp) | ct::bit(A::Afc);
struct Hide {
    Hide() { uiprefs::legacy_units_shown = false; }
    ~Hide() { uiprefs::legacy_units_shown = true; }
};
static unsigned plan_hits(const Ui& ui, uint32_t mask) {
    unsigned n = 0;
    for (const auto& s : ui.charger_test_results().steps()) n += (ct::bit(s.algorithm) & mask) != 0;
    return n;
}
static void run_until_busy(Ui& ui, uint32_t& t) { for (; t <= 3000 && !ui.charger_test_busy(); t += 20) ui.tick(t); CHECK_EQ(ui.charger_test_busy(), true); }
static void stop_run(Ui& ui, uint32_t& t) {
    CHECK_EQ(ui.charger_test_stop(t) == Stopped::Run, true);
    for (const uint32_t end = t + 20000; t <= end && ui.charger_test_busy(); t += 100) ui.tick(t);
    CHECK_EQ(ui.charger_test_busy(), false);
}
}  // namespace hidden_legacy
static void test_hidden_legacy_units_leave_the_tests_step() {
    using namespace hidden_legacy;
    constexpr uint32_t masks[4] = {ct::kDefaultAlgorithms & ~kLegacy, kPdMask, ct::kDefaultAlgorithms & ~kPdMask & ~kLegacy,
                                   ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65) | ct::bit(A::Vivo)};
    Hide hide;
    fixture(); Ui ui; open(ui);
    CHECK_EQ(algos(ui), masks[0]);   // the draft starts without them
    tests(ui);
    ct::Input in; in.cap_mv = ui.context().cap_mv;
    top(ui); ui.tick(1210); settle(ui, 1210);
    for (int r = 0; r < rotations(); ++r) {   // the counters are the plans of the stripped presets
        ct::Options p = ct::with_level({}, ct::Level::Medium); p.selected = masks[r];
        char t[8]; std::snprintf(t, sizeof t, "%u", ct::planned_tests(g_stub.caps, p, in));
        check_text_at(kSmall, wizard_text_y(kAllRow + r, kAllRow), t, kDim, kBg, kit::kTailX - text_width(kSmall, t));
    }
    // The Vendor modes note names only what the preset runs; it follows the switch at once.
    top(ui); move(ui, kAllRow + 3); ui.tick(1212); settle(ui, 1212);
    check_row_note(kAllRow + 3, "OPPO, OnePlus, vivo");
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed(); ui.tick(1700); settle(ui, 1700);
    check_row_note(kAllRow + 3, "Huawei, Samsung, OPPO, vivo");
    uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed(); ui.tick(2200); settle(ui, 2200);
    check_row_note(kAllRow + 3, "OPPO, OnePlus, vivo");
    for (int r = 0; r < rotations(); ++r) {   // a pick selects the stripped set
        top(ui); move(ui, kAllRow + r); press(ui, Button::Ok); settle(ui);
        CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(algos(ui), masks[r]);
        tests(ui); CHECK_EQ(ui.charger_test_cursor(), kAllRow + r);   // the pick still reads as its preset row
    }
    // Custom: OPPO/vivo, Xiaomi, PD, QC, Done
    review(ui);   // All tests again
    custom(ui);
    top(ui); move(ui, 9); CHECK_EQ(ui.charger_test_cursor(), 4);   // Done is the fifth row
    top(ui); press(ui, Button::Ok); settle(ui);   // the first row is OPPO / vivo
    CHECK_EQ(algos(ui) & (ct::bit(A::Vooc) | ct::bit(A::Vivo)), 0u);
    CHECK_EQ(algos(ui) & kLegacy, 0u);
    press(ui, Button::Ok); settle(ui);
    CHECK_EQ(algos(ui), masks[0]);
    open_group(ui, 0);   // long OK on the first row: the OPPO entries
    press(ui, Button::Back); settle(ui);
    CHECK_EQ(ui.charger_test_stage(), kCustomStage); CHECK_EQ(ui.charger_test_cursor(), 0);
    top(ui); move(ui, 4); press(ui, Button::Ok); settle(ui);   // Done
    CHECK_EQ(ui.charger_test_stage(), kReviewStage);
}
static void test_legacy_switch_flips_the_draft_without_losing_picks() {
    using namespace hidden_legacy;
    fixture(); Ui ui; open(ui);
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);   // shown: today's default
    uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed();
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms & ~kLegacy);
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed();
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms);   // the untouched default comes back whole
    tests(ui); top(ui); move(ui, kPdRow); press(ui, Button::Ok); settle(ui);   // a pick other than the default stays as it is
    CHECK_EQ(algos(ui), kPdMask);
    uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed();
    CHECK_EQ(algos(ui), kPdMask);
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed();
    CHECK_EQ(algos(ui), kPdMask);
}
// The "All tests" counter follows the switch while the page stays up (the counters are cached by what they plan from).
static void test_legacy_switch_refreshes_the_counters() {
    using namespace hidden_legacy;
    fixture(); Ui ui; open(ui);
    ct::Input in; in.cap_mv = ui.context().cap_mv;
    unsigned n[2];
    for (int h = 0; h < 2; ++h) {
        ct::Options p = ct::with_level({}, ct::Level::Medium); p.selected = h ? ct::kDefaultAlgorithms & ~kLegacy : ct::kDefaultAlgorithms;
        n[h] = ct::planned_tests(g_stub.caps, p, in);
    }
    CHECK_EQ(n[0] > n[1], true);   // the fixture has legacy tests to lose
    tests(ui);
    top(ui); ui.tick(1210); settle(ui, 1210);
    char t[8]; std::snprintf(t, sizeof t, "%u", n[0]);
    check_text_at(kSmall, wizard_text_y(kAllRow, kAllRow), t, kDim, kBg, kit::kTailX - text_width(kSmall, t));
    uiprefs::legacy_units_shown = false; ui.charger_test_legacy_changed();
    top(ui); ui.tick(1500); settle(ui, 1500);
    std::snprintf(t, sizeof t, "%u", n[1]);
    check_text_at(kSmall, wizard_text_y(kAllRow, kAllRow), t, kDim, kBg, kit::kTailX - text_width(kSmall, t));
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed();
}
// Review's Depth row opens the Scan setup page over the page; Huawei/Samsung off and Test level Deep there, then Back: Review (the
// count, the level) paints exactly as a freshly entered page in the same state.
static void test_depth_row_round_trip_repaints_review() {
    using namespace hidden_legacy;
    fixture(); Ui ui; open(ui);
    open_row(ui, kDepthRow);
    CHECK_EQ(ui.menu() == Menu::CtSettings, true);
    press(ui, Button::Plus); press(ui, Button::Plus); press(ui, Button::Ok);   // Huawei/Samsung: shown -> hidden
    CHECK_EQ(uiprefs::legacy_units_shown, false);
    press(ui, Button::Minus); press(ui, Button::Minus);
    press(ui, Button::Ok); press(ui, Button::Plus); press(ui, Button::Ok);    // Test level: Deep
    press(ui, Button::Back); settle(ui);
    CHECK_EQ(ui.menu() == Menu::Count, true);
    CHECK_EQ(ui.charger_test_stage(), kReviewStage); CHECK_EQ(ui.charger_test_cursor(), kDepthRow);
    CHECK_EQ(algos(ui) & kLegacy, 0u);
    CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, 2u);   // Deep in the draft
    const std::vector<uint16_t> back(g_panel, g_panel + 240 * 240);
    ui.goto_page(static_cast<uint8_t>(Page::Lines), 1600); settle(ui, 1600);   // a freshly entered Review, same row
    ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1700); settle(ui, 1700);
    top(ui); move(ui, kDepthRow); settle(ui);
    int diff = 0;
    for (size_t i = 0; i < back.size(); ++i) diff += back[i] != g_panel[i];
    CHECK_EQ(diff, 0);
    uiprefs::legacy_units_shown = true; ui.charger_test_legacy_changed();
    ui.charger_test_set_level(0);
}
static void test_explicit_legacy_units_still_run_when_hidden_and_do_not_leak() {
    using namespace hidden_legacy;
    constexpr uint8_t units[] = {uint8_t(ct::Unit::Fcp), uint8_t(ct::Unit::Scp), uint8_t(ct::Unit::Afc)};
    Hide hide;
    fixture(); Ui ui; boot_home(ui);
    CHECK_EQ(ui.charger_test_set_units(units), true);
    CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
    uint32_t t = 1200;
    run_until_busy(ui, t);
    CHECK_EQ(plan_hits(ui, ct::bit(A::Fcp)) > 0, true);   // each named unit is planned, and nothing else
    CHECK_EQ(plan_hits(ui, ct::bit(A::Scp)) > 0, true);
    CHECK_EQ(plan_hits(ui, ct::bit(A::Afc)) > 0, true);
    CHECK_EQ(plan_hits(ui, kLegacy), ui.charger_test_results().steps().size());
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms & ~kLegacy);   // the draft stays stripped
    stop_run(ui, t);
    // the next START is an ordinary one: the draft, with no legacy rows
    CHECK_EQ(ui.charger_test_start(true, t).result == RemoteStart::Result::Accepted, true);
    run_until_busy(ui, t);
    CHECK_EQ(ui.charger_test_results().steps().size() > 0, true);
    CHECK_EQ(plan_hits(ui, kLegacy), 0u);
    CHECK_EQ(algos(ui), ct::kDefaultAlgorithms & ~kLegacy);
}
static void test_hidden_legacy_default_run_has_no_legacy_rows() {
    using namespace hidden_legacy;
    Hide hide;
    fixture(); Ui ui; boot_home(ui);
    CHECK_EQ(ui.charger_test_start(true, 1200).result == RemoteStart::Result::Accepted, true);
    uint32_t t = 1200;
    run_until_busy(ui, t);
    CHECK_EQ(ui.charger_test_results().steps().size() > 0, true);
    CHECK_EQ(plan_hits(ui, kLegacy), 0u);
    stop_run(ui, t);
}
// ---- the START warning: the charger lists other PDOs than its card's last run (one card, results tagged by list) ----
constexpr int kListWarnStage = 15;   // Stage::ListWarn
static void set_pdos(unsigned ma20) {   // 5 V 3 A, then 20 V at ma20
    g_stub.caps.num_pdos = 2;
    g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
    g_stub.caps.pdos[1] = pd::decode_pdo((400u << 10) | (ma20 / 10));
}
static void known_charger() { g_stub.ext.caps_ext.valid = true; g_stub.ext.caps_ext.vid = 0x2D95;   // vivo: the VIVO rows run (ct::bbk_vid)
    g_stub.ext.caps_ext.pid = 0x4321; }
static uint32_t run_to_end(Ui& ui, uint32_t t) { for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t); ui.tick(t); ui.tick(t + 200); return t + 300; }
// The remote START (the selection kept), confirmed once the guard's window is full.
static uint32_t remote_go(Ui& ui, uint32_t t) {
    CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Accepted, true);
    ticks(ui, t, t + 3000);
    return t + 3000;
}
// User 2026-11-29: a run with VIVO rows on a PD charger whose VID is not decoded reads it first (one re-read), then starts; a known
// VID asks nothing, and BACK ... a release during the read starts nothing.
static void test_start_reads_the_vid_before_vivo_rows() {
    for (int c = 0; c < 3; ++c) {
        fixture(); stub_cards_reset(); set_pdos(3000);
        if (c == 1) known_charger();
        g_stub.reread_st.state = pd::RereadState::Running;   // the read takes its time
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
        const int before = g_stub.reread_starts;
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t < 2500; t += 100) ui.tick(t);
        if (c == 1) { CHECK_EQ(g_stub.reread_starts, before); CHECK_EQ(ui.charger_test_busy(), true); g_stub.reread_st = {}; continue; }
        CHECK_EQ(g_stub.reread_starts, before + 1);
        CHECK_EQ(ui.charger_test_busy(), false);              // the run waits for the answer
        if (c == 2) {                                         // BACK during the read: nothing starts, even once the read is over
            press(ui, Button::Back, 2500);
            g_stub.reread_st.state = pd::RereadState::Done;
            for (uint32_t t = 2600; t < 4000; t += 100) ui.tick(t);
            CHECK_EQ(ui.charger_test_busy(), false);
            g_stub.reread_st = {};
            continue;
        }
        known_charger();                                      // the answer: a vivo VID
        g_stub.reread_st.state = pd::RereadState::Done;
        ui.tick(2600); ui.tick(2700);
        CHECK_EQ(ui.charger_test_busy(), true);
        g_stub.reread_st = {};
    }
}
// User 2026-12-08: the run asks the charger who it is (the source probe's Discover Identity) and the card keeps every outcome, never an
// empty field: ACK with its VDOs, NAK, Not_Supported, no reply, a reset during the query, a refused probe; a run with no Pd unit says
// "not asked".
static void pd_only_review(Ui& ui, uint32_t now = 1200) {
    tests(ui, now); top(ui, now); move(ui, kPdRow, now); press(ui, Button::Ok, now); settle(ui, now);
    CHECK_EQ(ui.charger_test_stage(), 4);
}
// The charger test's vendor turn through the Ui's own gate (the question's sender is survey.cpp, the worlds test it): it opens with
// Cable Off, never with the run's identity (its Ra) on the line, and every other block still shuts it.
static void test_the_vendor_turn_opens_for_the_test_alone() {
    for (const bool off : {true, false}) {
        fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
        g_stub.probe = {}; g_stub.probe.state = pd::ProbeState::Done; g_stub.probe_ok = true;
        Ui ui; open(ui); if (off) CHECK_EQ(ui.charger_test_set_cable(kOff), true);
        pd_only_review(ui);
        if (!off) { open_row(ui, kSpoofRow); pick_row(ui, kBuiltinRow); }
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        bool opened = false, checked = false;
        for (uint32_t t = 1500; t <= 900000 && ui.charger_test_busy(); t += 20) {
            fusb302::service();
            ui.tick(t);
            if (!ui.charger_test_vendor_window()) continue;
            opened = true;
            if (checked) continue;
            checked = true;
            g_stub.vendor_busy = true;   // hold the turn open while the blocks are tried
            const auto shut = [&](auto set, auto clear) {
                set();
                CHECK_EQ(ui.charger_test_vendor_window(), false);
                clear();
                CHECK_EQ(ui.charger_test_vendor_window(), true);
            };
            shut([] { g_stub.ra_on = true; }, [] { g_stub.ra_on = false; });
            shut([] { g_stub.inl = true; }, [] { g_stub.inl = false; });
            shut([] { g_stub.listen_on = true; }, [] { g_stub.listen_on = false; });
            shut([] { g_stub.sink.epr_mode = true; }, [] { g_stub.sink.epr_mode = false; });
            shut([] { g_stub.legacy_active = true; }, [] { g_stub.legacy_active = false; });
            g_stub.vendor_busy = false;
        }
        CHECK_EQ(opened, off);
        g_stub.probe = {};
    }
}
static void test_card_keeps_the_charger_identity() {
    using pd::IdOut;
    struct Case { IdOut out; bool refused; bool pd; };
    const Case cases[] = {{IdOut::Ack, false, true}, {IdOut::Nak, false, true}, {IdOut::NotSupported, false, true}, {IdOut::NoReply, false, true},
                          {IdOut::Reset, false, true}, {IdOut::NotAsked, true, true}, {IdOut::NotAsked, false, false}};
    for (const Case& c : cases) {
        fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
        g_stub.probe = {};
        g_stub.probe.state = pd::ProbeState::Done;   // answered at once: the runner reads it on its next poll
        if (!c.refused && c.out != IdOut::NotAsked) g_stub.probe.id = c.out;
        if (c.out == IdOut::Ack) { g_stub.probe.id_n = 3; g_stub.probe.id_vdo = {0x18002B01u, 0x00000123u, 0x00200100u}; }
        g_stub.probe_ok = !c.refused;
        const int asked = g_stub.probes;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true);
        const bool light = c.out == IdOut::Nak;
        CHECK_EQ(ui.charger_test_set_level(uint8_t(light ? ct::Level::Light : ct::Level::Medium)), true);
        if (c.pd) pd_only_review(ui); else only_vivo_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        run_to_end(ui, 1500);
        CHECK_EQ(ui.charger_test_stage(), 6);
        CHECK_EQ(g_stub.probes > asked, c.pd);
        if (c.pd) CHECK_EQ(g_stub.probe_asks, light ? unsigned(pd::kAskAttach) : unsigned(pd::kAskCount));   // battery and country: not in Light
        std::array<uint16_t, 8> nums{};
        std::array<uint8_t, report_card::kSideIdent> rec{};
        CHECK_EQ(report_card::hw::numbers(nums), 1u);
        CHECK_EQ(report_card::hw::ident_of(nums[0], rec), true);
        CHECK_EQ(rec[0], report_card::kIdentVersion);
        CHECK_EQ(int(rec[1]), int(c.out));
        CHECK_EQ(int(rec[2]), c.out == IdOut::Ack ? 3 : 0);
        if (c.out == IdOut::Ack) { CHECK_EQ(rec[4], 0x01); CHECK_EQ(rec[5], 0x2B); CHECK_EQ(rec[8], 0x23); CHECK_EQ(rec[14], 0x20); }
        g_stub.probe = {}; g_stub.probe_ok = true;
    }
}
// A run that hears the EPR list in SPR mode (EPR_Get_Source_Cap answered, never entered) stores it whole, marked listed only; one
// whose SPR part is another list keeps the start list. Baseus 140W words (2026-12-08).
// A source accepts EPR entry only over a cable it read as 50 V / 5 A: a passing EPR step says so on the card when nothing
// read the cable itself. Without one the card keeps what the K2 assumed.
static void test_a_passing_epr_step_proves_the_cards_cable() {
    for (const bool enters : {true, false}) {
        family_offer(); stub_cards_reset();
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); pd_only_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        unsigned reqs = g_stub.requests;
        uint32_t t = 1500;
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) {
            if (enters) g_stub.sink.epr_mode = true;
            ui.tick(t);
            if (g_stub.requests != reqs) { reqs = g_stub.requests; g_stub.sink.accept_at = t; g_stub.sink.ps_rdy_at = t + 5; }
        }
        ui.tick(t); ui.tick(t + 200);
        CHECK_EQ(ui.charger_test_stage(), 6);
        unsigned passed = 0;
        for (const auto& s : ui.charger_test_results().steps()) passed += ct::is_epr(s.algorithm) && s.verdict == ct::Verdict::Pass;
        CHECK_EQ(passed != 0, enters);
        std::array<uint16_t, 8> nums{};
        report_card::Card c;
        CHECK_EQ(report_card::hw::numbers(nums), 1u);
        CHECK_EQ(report_card::hw::get(nums[0], c), true);
        CHECK_EQ(c.cable.max_mv, enters ? 50000 : 20000);
        CHECK_EQ(c.cable.max_ma, enters ? 5000 : 3000);
        CHECK_EQ((c.cable.flags & report_card::kCableObserved) != 0, false);   // proven, not read
    }
}
static void test_card_keeps_a_listed_epr_list() {
    static constexpr uint32_t spr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u};
    static constexpr uint32_t epr[] = {176263468u, 184620u, 307500u, 410100u, 3369874020u, 3382981220u, 0u, 0x0008C1F4u, 0xD230968Cu};
    for (const bool same : {true, false}) {
        fixture(); stub_cards_reset(); known_charger();
        g_stub.caps.num_pdos = 6;
        for (unsigned i = 0; i < 6; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(spr[i]);
        g_stub.epr_info_caps.valid = true; g_stub.epr_info_caps.epr = true; g_stub.epr_info_caps.num_pdos = 9; g_stub.epr_info_caps.spec_rev = 2;
        for (unsigned i = 0; i < 9; ++i) g_stub.epr_info_caps.pdos[i] = pd::decode_pdo(epr[i]);
        if (!same) g_stub.epr_info_caps.pdos[3] = pd::decode_pdo((400u << 10) | 225);
        g_stub.sink.epr_info = pd::EprInfo::Got;
        Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); pd_only_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        run_to_end(ui, 1500);
        CHECK_EQ(ui.charger_test_stage(), 6);
        std::array<uint16_t, 8> nums{};
        CHECK_EQ(report_card::hw::numbers(nums), 1u);
        report_card::ListTag lt; uint32_t sid = 0;
        CHECK_EQ(report_card::hw::list_of(nums[0], sid, lt), true);
        CHECK_EQ(lt.n, same ? 9 : 6); CHECK_EQ(lt.listed, same); CHECK_EQ(lt.w, same ? 140 : 105);
        if (same) CHECK_EQ(lt.pdo[8], 0xD230968Cu);
    }
}
static void test_start_warns_when_the_list_changed() {
    fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);   // nothing known of this charger yet: no warning
    uint32_t t = run_to_end(ui, 1500);
    CHECK_EQ(ui.charger_test_stage(), 6);
    std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
    report_card::ListTag lt; uint32_t sid = 0;
    CHECK_EQ(report_card::hw::list_of(nums[0], sid, lt), true);   // the card carries its list
    CHECK_EQ(sid != 0, true); CHECK_EQ(lt.n, 2); CHECK_EQ(lt.w, 60);
    // the same list again goes straight on
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_busy(), true);
    t = run_to_end(ui, t);
    // 20 V 3 A became 2.25 A (a second device took power): START stops at the warning, nothing runs
    set_pdos(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    CHECK_EQ(ui.charger_test_busy(), false);
    CHECK_EQ(ui.list_state().count, 2);
    CHECK_EQ(ui.charger_test_cursor(), 0);
    ui.tick(t + 100); settle(ui, t + 100);
    check_row_text(0, "Start anyway", kCaution, kFocusFill, -1, 150, k2::runlay::kListWarnRowsY, kit::text_x(false));   // under the hint line
    check_row_text(1, "Cancel", kText, kBg, -1, 150, k2::runlay::kListWarnRowsY, kit::text_x(false));
    dump_screen("list_warn");
    for (int rot = 1; rot < rotations(); rot++) {   // the other three rotations (K2_DUMP renders)
        ui.set_rotation(uint8_t(rot), t + 110); settle(ui, t + 110);
        char nm[16]; std::snprintf(nm, sizeof nm, "list_warn_rot%d", rot);
        dump_screen(nm);
    }
    ui.set_rotation(0, t + 120); settle(ui, t + 120);
    // BACK cancels: Review, the Rd given back, nothing run
    press(ui, Button::Back, t + 200);
    CHECK_EQ(ui.charger_test_stage(), 4);
    CHECK_EQ(g_stub.rd_run, false);
    CHECK_EQ(ui.charger_test_busy(), false);
    // the Cancel row does the same
    t = remote_go(ui, t + 300);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    move(ui, 1, t); press(ui, Button::Ok, t + 100);
    CHECK_EQ(ui.charger_test_stage(), 4); CHECK_EQ(g_stub.rd_run, false);
    // Start anyway: the run goes on, its result joins the card as a second list
    t = remote_go(ui, t + 300);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    press(ui, Button::Ok, t + 100);
    CHECK_EQ(ui.charger_test_busy(), true);
    t = run_to_end(ui, t + 200);
    CHECK_EQ(report_card::hw::numbers(nums), 1u);        // one card in the list
    CHECK_EQ(report_card::hw::all_numbers(nums), 2u);    // two lists under it
    // the last list is now 2.25 A: the same list goes on without a warning, the 3 A list warns again
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_busy(), true);
    t = run_to_end(ui, t);
    set_pdos(3000);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    // a page change while the warning is up gives the Rd back
    ui.goto_page(0, t + 100);
    CHECK_EQ(g_stub.rd_run, false);
    // a second remote START (the confirmed one) goes past the warning, no flag: the run starts
    t = remote_go(ui, t + 300);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Accepted, true);
    CHECK_EQ(ui.charger_test_busy(), true);
    t = run_to_end(ui, t + 100);
    set_pdos(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);   // the card's last list is the 3 A one's successor: 2.25 A listed again warns after 3 A
}
// No identity at all, no stable id: nothing to compare against, so a changed list does not warn (the card is told apart by its list alone).
static void test_start_does_not_warn_without_a_known_charger() {
    fixture(); stub_cards_reset(); set_pdos(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    set_pdos(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_busy(), true);
}
// HW 2026-11-30: a card with a stable id is stored, and START sees a list of the same voltage shape with no id (another charger offering the
// PD default voltages, no Discover Identity answer): the list says nothing about the charger, so no warning and the run starts.
static void test_start_does_not_warn_by_list_shape_without_an_id() {
    fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    g_stub.ext.caps_ext.valid = false;                          // no identity at START, none read either
    set_pdos(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage() != kListWarnStage, true);
    CHECK_EQ(ui.charger_test_busy(), true);
}
// Only QC armed (no VOOC / VIVO rows): from the Tests list, clear the other toggleable families, then Done, the cable and Review.
static void only_qc_review(Ui& ui, uint32_t now = 1200) {
    custom(ui, now);
    for (int fam : {kFamHuawei, kFamSamsung, kFamOppo, kFamPd}) { top(ui, now); move(ui, fam, now); press(ui, Button::Ok, now); }
    CHECK_EQ(algos(ui) != 0u, true);
    CHECK_EQ(algos(ui) & (ct::bit(A::Vivo) | ct::bit(A::Vooc) | ct::bit(A::SuperVooc) | ct::bit(A::SuperVooc65)), 0u);
    custom_done_review(ui, now);
}
// User 2026-11-30: every START with no decoded VID reads the charger's ID first (not only a run with VOOC / VIVO rows), and the list check
// waits for it: the id read in names the charger, and its changed list warns.
static void test_start_reads_the_id_before_the_list_check() {
    fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_qc_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
    g_stub.ext.caps_ext.valid = false;                          // the id is not decoded at START
    set_pdos(2250);
    g_stub.reread_st.state = pd::RereadState::Running;          // the read takes its time
    const int before = g_stub.reread_starts;
    CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Accepted, true);
    ticks(ui, t, t + 3000); t += 3000;
    CHECK_EQ(g_stub.reread_starts, before + 1);
    CHECK_EQ(ui.charger_test_busy(), false);                    // waiting for the answer
    CHECK_EQ(ui.charger_test_start(false, t).result == RemoteStart::Result::Busy, true);   // a repeated START waits for the read
    press(ui, Button::Ok, t + 50);                              // so does OK (ct_start.py presses it while the stage reads "review")
    ui.tick(t + 60);
    CHECK_EQ(g_stub.reread_starts, before + 1);
    CHECK_EQ(ui.charger_test_busy(), false);
    known_charger();                                            // the answer: the same charger
    g_stub.reread_st.state = pd::RereadState::Done;
    ui.tick(t + 100); ui.tick(t + 200);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    CHECK_EQ(ui.charger_test_busy(), false);
    g_stub.reread_st = {};
}

// The warning's longest line (an APDO shrinking: the pair does not fit, the new one stands alone, "+N" after it) in all four rotations.
static void test_start_warning_worst_text() {
    fixture(); stub_cards_reset(); known_charger();
    const auto apdo = [](unsigned ma) { g_stub.caps.num_pdos = 3; g_stub.caps.pdos[0] = pd::decode_pdo((100u << 10) | 300);
        g_stub.caps.pdos[1] = pd::decode_pdo(0xC0000000u | (210u << 17) | (33u << 8) | (ma / 50));
        g_stub.caps.pdos[2] = pd::decode_pdo(0xC0000000u | (110u << 17) | (33u << 8) | (ma / 50)); };
    apdo(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    apdo(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    ui.tick(t + 100); settle(ui, t + 100);
    dump_screen("list_warn_apdo");
    for (int rot = 1; rot < rotations(); rot++) {
        ui.set_rotation(uint8_t(rot), t + 110); settle(ui, t + 110);
        char nm[24]; std::snprintf(nm, sizeof nm, "list_warn_apdo_rot%d", rot);
        dump_screen(nm);
    }
    ui.set_rotation(0, t + 120); settle(ui, t + 120);
}

// The user's case with the cable swapped: a 5 A cable run, the list shrinks (a second device took power), START on the plain cable still warns.
static void test_start_warns_across_plain_and_five_amp_cables() {
    fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
    g_stub.em.valid = true; g_stub.em.max_current_a = 5;   // the e-marked 5 A cable
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    report_card::ListTag lt; uint32_t sid = 0; std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::all_numbers(nums), 1u);
    CHECK_EQ(report_card::hw::list_of(nums[0], sid, lt), true); CHECK_EQ(lt.cls, report_card::kClsFiveA);
    g_stub.em.valid = false;                                // the plain cable now, the other device on the other port
    set_pdos(2250);
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    press(ui, Button::Back, t + 200);
    g_stub.em.valid = true; set_pdos(3000);                 // the same list behind the plain cable run: no warning either way
    t = remote_go(ui, t + 300);
    CHECK_EQ(ui.charger_test_stage() != kListWarnStage, true);
}

// An OEM spoof is its own entry: an empty OEM lane compares against the plain list (answer 7), a filled one against its own last list.
static void test_start_compares_within_one_cable_class() {
    fixture(); stub_cards_reset(); known_charger(); set_pdos(3000);
    Ui ui; open(ui); CHECK_EQ(ui.charger_test_set_cable(kOff), true); only_vivo_review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    uint32_t t = run_to_end(ui, 1500);
    CHECK_EQ(ui.charger_test_set_cable(Choice{Kind::Builtin, 2}), true);   // the Xiaomi identity: its own cable class (the plain and the 5 A cable share a lane)
    set_pdos(2250);                                                         // the OEM lane is empty: the plain list (3 A) is the one to compare with
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
    press(ui, Button::Back, t + 200);
    set_pdos(3000);                                                         // the same list as the plain one: no warning
    t = remote_go(ui, t + 300);
    CHECK_EQ(ui.charger_test_stage() != kListWarnStage, true);
    CHECK_EQ(ui.charger_test_busy(), true);
    t = run_to_end(ui, t);
    std::array<uint16_t, 8> nums{};
    CHECK_EQ(report_card::hw::numbers(nums), 1u);
    CHECK_EQ(report_card::hw::all_numbers(nums), 2u);      // the spoofed run is a second entry of the card
    // the plain cable again with the changed list: its own last list (3 A) differs, the warning fires
    CHECK_EQ(ui.charger_test_set_cable(kOff), true);
    set_pdos(2250);   // the spoofed run's re-attach cleared the caps; the charger lists them again
    t = remote_go(ui, t + 100);
    CHECK_EQ(ui.charger_test_stage(), kListWarnStage);
}

// ---- per-row Steps (user, 2026-11-30): OK on any Results row lists that row's own steps, never its whole protocol family ----
// The steps a non-PD Results row owns, read from its label alone (not through row_has, the code under test): a protocol row its own
// algorithm, the VOOC family's level rows their own units (VOOC the lead it draws, SVOOC the SVOOC units), Xiaomi the hunt steps.
// -1: a PD line, a folded row or a fact (checked apart).
static int owns_by_label(const std::string& label, const ct::Step& s, bool levels = true) {
    if (label == "Xiaomi") return s.hunt;
    if (levels && label == "SVOOC") return !s.hunt && (s.algorithm == A::SuperVooc || s.algorithm == A::SuperVooc65);
    for (unsigned a = 0; a < unsigned(A::Count); ++a) {
        if (ct::group(A(a)) == ct::Group::Pd) continue;
        char dec[24];
        if (label == strpack::unpack(result_layout::display_name(A(a)), dec)) return !s.hunt && s.algorithm == A(a);
    }
    return -1;
}
static void per_row_run(Ui& ui, uint32_t& t, uint8_t rot, std::span<const uint8_t> units = {}, uint16_t vid = 0) {
    const uint32_t offer[] = {0x0001912C, 0x0002D12C, 0x0004B12C, 0x000641F4, 0xC0DC213C, 0xC1A42164, 0xE004B000, 0x0008C1F4, 0xD230968C};
    fixture(); stub_cards_reset(); known_charger();
    g_stub.sink.oppo_svid = false;
    g_stub.caps.spec_rev = 2; g_stub.caps.epr = true;
    g_stub.vbus_ceiling_mv = 36000; g_stub.cable_limits = {.max_mv = 50000, .max_ma = 5000, .observed = true};
    g_stub.caps.num_pdos = 9;
    for (unsigned i = 0; i < 9; ++i) g_stub.caps.pdos[i] = pd::decode_pdo(offer[i]);
    constexpr uint8_t kUnits[] = {uint8_t(ct::Unit::Pd), uint8_t(ct::Unit::Qc2), uint8_t(ct::Unit::Qc3), uint8_t(ct::Unit::Qc3Plus),
                                  uint8_t(ct::Unit::Afc), uint8_t(ct::Unit::Fcp), uint8_t(ct::Unit::Scp), uint8_t(ct::Unit::Vooc),
                                  uint8_t(ct::Unit::SuperVooc), uint8_t(ct::Unit::SuperVooc65), uint8_t(ct::Unit::Ufcs), uint8_t(ct::Unit::Vivo)};
    if (vid) g_stub.ext.caps_ext.vid = vid;
    open(ui); ui.set_rotation(rot, 1050); settle(ui, 1050);
    CHECK_EQ(ui.charger_test_set_units(units.empty() ? std::span<const uint8_t>(kUnits) : units), true);
    review(ui);
    start_press(ui, 1300); press(ui, Button::Ok, 1400);
    g_stub.fc_start_hook = vooc_detects;
    for (t = 1500; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
    g_stub.fc_start_hook = nullptr;
    g_stub.fc_status_fail = g_stub.fc_status_ident = 0;
    CHECK_EQ(ui.charger_test_stage(), 6);
    ui.tick(t); t += 200; ui.tick(t); t += 200;
    settle(ui, t);
}
// A fact (note) row's protocol by its label (user, 2026-11-30): 0 every PD step (SOURCE), 3 the VOOC family (SV cap); -1 not a fact.
static int fact_protocol(const std::string& label) {
    return label == "SOURCE" ? 0 : label == "SV cap" ? 3 : -1;
}
static bool fact_owns(int p, const ct::Step& s) {
    if (s.hunt) return false;
    if (p == 3) return s.algorithm == A::Vooc || s.algorithm == A::SuperVooc || s.algorithm == A::SuperVooc65;
    return ct::group(s.algorithm) == ct::Group::Pd;
}
// Checks an open fact row's Steps list: exactly its protocol's steps (none: an empty page), under the fact's own grid lines (at most
// two, user 2026-11-30): the label strip's text sits in the first grid line. Returns the protocol.
static int check_fact_steps(Ui& ui, uint32_t& t, const std::string& label, std::span<const ct::Step> steps, const std::vector<size_t>& listed) {
    const int p = fact_protocol(label);
    std::vector<bool> on(steps.size(), false);
    for (size_t i : listed) on[i] = true;
    auto exact = [&](int q) { for (size_t i = 0; i < steps.size(); ++i) if (bool(on[i]) != fact_owns(q, steps[i])) return false; return true; };
    const bool ok = exact(p);
    if (!ok) std::fprintf(stderr, "[fact-row] %s lists %zu steps, not its protocol's\n", label.c_str(), listed.size());
    CHECK_EQ(ok, true);
    if (listed.empty()) {   // an empty Steps page: no cursor, so the strip leaves Up/Dn and OK blank; the keys are safe, nothing to raise
        for (Button b : {Button::Ok, Button::Minus, Button::Plus}) {
            char txt[24];
            const unsigned n = label_text(txt, ui.labels().b[static_cast<int>(b)], 20);
            if (n) std::fprintf(stderr, "[fact-row] %s: empty Steps strip reads %s\n", label.c_str(), txt);
            CHECK_EQ(n, 0u);
        }
        press(ui, Button::Ok, t); settle(ui, t); press(ui, Button::Plus, t); settle(ui, t); press(ui, Button::Minus, t); settle(ui, t);
        CHECK_EQ(ui.charger_test_stage(), 7);
        CHECK_EQ(ui.list_state().count, 0);
    } else if (ui.rotation() == 0) {
        const int top_y = family_list_top();
        if (top_y < kit::kBodyY + kit::kResultRowH) std::fprintf(stderr, "[fact-row] %s list top %d: no header\n", label.c_str(), top_y);
        CHECK_EQ(top_y >= kit::kBodyY + kit::kResultRowH, true);   // the fact's grid line heads the list
        CHECK_EQ(top_y <= kit::kBodyY + 2 * kit::kResultRowH + 2, true);   // at most two lines
    }
    if (ui.rotation() == 0) {   // the header's label strip carries the label's text (an empty page too)
        int ink = 0;
        for (int y = kit::kBodyY; y < kit::kBodyY + kit::kResultRowH; ++y)
            for (int x = 4; x < kit::kResultLabelW; ++x) ink += PANEL[y * LCD_WIDTH + x] != kBg;
        if (!ink) std::fprintf(stderr, "[fact-row] %s: no header label\n", label.c_str());
        CHECK_EQ(ink > 0, true);
    }
    return p;
}
// Opens every Results line, checks its Steps page against what the row owns, and returns the labels it opened. tag: the dump names.
static std::vector<std::string> per_row_walk(Ui& ui, uint32_t& t, const char* tag) {
    const auto steps = ui.charger_test_results().steps();
    std::vector<int> owners(steps.size(), 0);
    std::vector<std::string> opened, seen_rows;
    int prev = -1;
    for (unsigned p = 0; p < 40; ++p) {   // p presses down: the cursor steps by row, so a two-line row takes one press
        top(ui, t); move(ui, p, t); settle(ui, t);
        const unsigned k = unsigned(ui.charger_test_cursor());
        if (int(k) == prev) break;   // the last row
        prev = int(k);
        if (k == 0) { char nm[64]; std::snprintf(nm, sizeof nm, "%s_results", tag); dump_panel(nm); }
        press(ui, Button::Ok, t); settle(ui, t);
        if (ui.charger_test_stage() != 7) continue;
        const std::string label = ui.charger_test_steps_label();
        std::vector<size_t> listed;
        for (int r = 0; r < int(ct::kMaxSteps); ++r) {
            const int i = ui.charger_test_step_index(r);
            if (i < 0) break;
            listed.push_back(size_t(i));
        }
        CHECK_EQ(unsigned(ui.list_state().count), unsigned(listed.size()));   // the strip and rail count the row's list
        const int probe = steps.empty() ? -1 : owns_by_label(label, steps[0]);
        const bool row_kind = probe >= 0;
        if (row_kind) {
            opened.push_back(label);
            CHECK_EQ(listed.empty(), false);
            std::vector<bool> on(steps.size(), false);
            for (size_t i : listed) { on[i] = true; if (owns_by_label(label, steps[i]) != 1) std::fprintf(stderr, "[per-row] %s lists step %zu (%s)\n", label.c_str(), i, result_layout::display_name(steps[i].algorithm)); CHECK_EQ(owns_by_label(label, steps[i]), 1); }
            // and all of them but the levels nothing was measured on: those are its "Skipped" line's
            for (size_t i = 0; i < steps.size(); ++i) if (owns_by_label(label, steps[i]) == 1) CHECK_EQ(bool(on[i]), !result_layout::in_skipped(steps, i));
            const bool first = std::find(seen_rows.begin(), seen_rows.end(), label) == seen_rows.end();
            if (first) { seen_rows.push_back(label); for (size_t i : listed) ++owners[i]; }
            if (ui.rotation() == 0) {   // the row's own grid line heads the list (PANEL reads rotation 0)
                const int top_y = family_list_top();
                if (top_y < kit::kBodyY + kit::kResultRowH) std::fprintf(stderr, "[per-row] %s list top %d\n", label.c_str(), top_y);
                CHECK_EQ(top_y >= kit::kBodyY + kit::kResultRowH, true);
            }
        } else if (label == "PD" || label == "PPS" || label == "AVS" || label == "EPR AVS") {
            opened.push_back(label);
            for (size_t i : listed) CHECK_EQ(steps[i].group == ct::Group::Pd && !steps[i].hunt, true);
            int pps = -1; bool mixed = false;
            for (size_t i : listed) {
                const A a = steps[i].algorithm;
                if ((a == A::Pps || a == A::SprAvs || a == A::EprAvs) && steps[i].pdo) { if (pps < 0) pps = a == A::Pps; mixed |= (a == A::Pps) != bool(pps); }
            }
            CHECK_EQ(mixed, false);   // a range line: the APDOs of one kind word
        } else if (fact_protocol(label) >= 0) {
            check_fact_steps(ui, t, label, steps, listed);
            opened.push_back("fact:" + label);
        } else if (label == "Skipped") {   // one line per unit, then the units with nothing measured: each line once (the cursor's)
            opened.push_back(label);
            for (size_t i : listed) if ((ct::group(steps[i].algorithm) != ct::Group::Pd || steps[i].hunt) && result_layout::in_skipped(steps, i)) ++owners[i];
        } else if (label == "No reply" || label == "No D+/D-" || label == "None") {
            if (std::find(seen_rows.begin(), seen_rows.end(), label) == seen_rows.end()) {
                seen_rows.push_back(label);
                for (size_t i : listed) if (ct::group(steps[i].algorithm) != ct::Group::Pd || steps[i].hunt) ++owners[i];
            }
        }
        const char* shot = label == "QC2" ? "qc2" : label == "QC3" ? "qc3" : label == "UFCS" ? "ufcs" : label == "PPS" ? "pps" :
                           label == "SV cap" ? "fact_svcap" : label == "OEM" ? "fact_oem" :
                           label == "Mi Turbo" ? "fact_mi" : label == "Moto" ? "fact_moto" : label == "SCP cap" ? "fact_scp" :
                           label == "SOURCE" ? "fact_source" : label == "Samsung" ? "fact_samsung" :
                           label == "QC4+" || label == "QC5" ? "fact_qc" : nullptr;
        if (shot) { char nm[64]; std::snprintf(nm, sizeof nm, "%s_%s_k%u", tag, shot, k); dump_panel(nm); }
        press(ui, Button::Back, t); settle(ui, t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        CHECK_EQ(unsigned(ui.charger_test_cursor()), k);   // BACK returns to the same Results row
    }
    for (size_t i = 0; i < steps.size(); ++i)   // every non-PD step sits on exactly one row
        if (ct::group(steps[i].algorithm) != ct::Group::Pd || steps[i].hunt) {
            if (owners[i] != 1) std::fprintf(stderr, "[per-row] step %zu (%s) owned %d times\n", i, result_layout::display_name(steps[i].algorithm), owners[i]);
            CHECK_EQ(owners[i], 1);
        }
    return opened;
}
static void test_every_results_row_opens_only_its_own_steps() {
    for (uint8_t rot = 0; rot < (wide_run() ? 4 : 2); ++rot) {   // upright, scaled
        Ui ui; uint32_t t = 0;
        per_row_run(ui, t, rot);
        char tag[32]; std::snprintf(tag, sizeof tag, "perrow_rot%u", unsigned(rot));
        const auto opened = per_row_walk(ui, t, tag);
        for (const char* want : {"fact:SV cap"}) CHECK_EQ(std::find(opened.begin(), opened.end(), want) != opened.end(), true);
        // (AFC folds into "No reply" on this stub: it never answers; when it has a row the walk above checks it like any other)
        for (const char* want : {"QC2", "QC2B", "QC3", "QC3B", "QC3+", "UFCS", "FCP", "SCP", "VOOC", "SVOOC", "VIVO", "PPS", "PD"}) {
            const bool found = std::find(opened.begin(), opened.end(), want) != opened.end();
            if (!found) std::fprintf(stderr, "[per-row] rot%u: no %s row opened\n", unsigned(rot), want);
            CHECK_EQ(found, true);
        }
        if (rot) continue;
        // "Last results": the same page reopened from the Tests list keeps the filter
        press(ui, Button::Back, t); settle(ui, t);
        top(ui, t); move(ui, 5, t); press(ui, Button::Ok, t); settle(ui, t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        if (ui.charger_test_stage() == 6) CHECK_EQ(per_row_walk(ui, t, "perrow_last").size(), opened.size());
        // The saved card's steps (Tools > Charger results keeps them; its rows raise a toast, no Steps page): built as the card page
        // builds its grid, every stored step sits on exactly one row by the same row_has / line_has.
        std::array<uint16_t, 8> nums{};
        CHECK_EQ(report_card::hw::all_numbers(nums) >= 1u, true);
        static std::array<ct::Step, ct::kMaxSteps> st;
        const size_t sn = report_card::hw::steps(nums[0], st);
        CHECK_EQ(sn > 0, true);
        const std::span<const ct::Step> ss(st.data(), sn);
        result_layout::CompactGrid g; std::array<result_layout::CompactLine, result_layout::kMaxLines> ln;
        result_layout::OemNotes oem;
        oem.headers = false;
        oem.rebalanced = 1;   // a "SOURCE rebalanced" fact row: a note read from PD data, every stored PD step
        const size_t lines = result_layout::build_compact(g, result_layout::kGridMetrics, ln, ss, oem);
        bool fact_seen = false;
        std::vector<int> own(sn, 0);
        for (size_t k = 0; k < lines; ++k) {
            if (!ln[k].head()) continue;
            const auto& cr = g.rows[ln[k].row()];
            if (cr.kind == result_layout::CompactKind::Pd || cr.kind == result_layout::CompactKind::Header) continue;
            char dec[24];
            const std::string label(strpack::unpack(result_layout::row_label(g, ln[k].row()), dec));
            if (cr.kind == result_layout::CompactKind::Fact) {
                fact_seen |= label == "SOURCE";
                for (size_t i = 0; i < sn; ++i) CHECK_EQ(result_layout::row_has(cr, ss[i]), fact_owns(fact_protocol(label), ss[i]));
                continue;
            }
            const auto p = cr.kind == result_layout::CompactKind::Collapsed ? result_layout::collapsed_pick(g, ln[k].row(), ss) : result_layout::LinePick{};
            for (size_t i = 0; i < sn; ++i) {
                const bool has = cr.kind == result_layout::CompactKind::Collapsed ? result_layout::line_has(p, ss, i) : result_layout::row_lists(cr, ss, i);
                const bool unrun = cr.part == result_layout::Part::Unrun;
                if (cr.kind != result_layout::CompactKind::Collapsed) {   // the card's grid: one row per VOOC unit, its "Skipped" line by the unit
                    char d2[24];
                    const std::string unit = unrun ? std::string(strpack::unpack(result_layout::display_name(A(cr.algo)), d2)) : label;
                    CHECK_EQ(has, owns_by_label(unit, ss[i], false) == 1 && result_layout::in_skipped(ss, i) == unrun);
                }
                if (has && (ct::group(ss[i].algorithm) != ct::Group::Pd || ss[i].hunt)) ++own[i];
            }
        }
        for (size_t i = 0; i < sn; ++i) if (ct::group(ss[i].algorithm) != ct::Group::Pd || ss[i].hunt) CHECK_EQ(own[i], 1);
        CHECK_EQ(fact_seen, true);
    }
    stub_cards_reset();   // the saved card would raise the START list warning in the tests after this one
}

// A remote charger-level override (Cmd::ChargerLevel) serves one run and restores Settings > Test level afterward, so the next
// on-device run is Deep again; leaving CtSettingsPage without starting also resyncs the draft.
static void test_remote_level_serves_one_run_and_settings_leave_resyncs() {
    {
        fixture(); g_stub.fc_answers = false;
        g_stub.prefs.ct_level = uint8_t(ct::Level::Deep);
        Ui ui; open(ui); only_vivo_review(ui);
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Light), true), true);
        CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, unsigned(ct::Level::Light));
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        uint32_t t = 1500;
        for (; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        for (int i = 0; i < 5; i++, t += 100) ui.tick(t);
        // The run executed as Light, while the draft immediately restored to Deep + the SCP sweep.
        CHECK_EQ(int(ui.charger_test_results().level()), int(ct::Level::Light));
        CHECK_EQ(ui.charger_test_selection() >> 28, 0x2u);
        CHECK_EQ(ui.charger_test_selection() & (1u << 27), 1u << 27);
        // Next on-device run uses the restored Deep draft.
        press(ui, Button::Back, t += 100); settle(ui, t);
        CHECK_EQ(ui.charger_test_stage(), kReviewStage);
        custom(ui, t += 100);
        custom_done_review(ui, t += 100);
        start_press(ui, t += 100); press(ui, Button::Ok, t += 100);
        for (; t <= 900000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        for (int i = 0; i < 5; i++, t += 100) ui.tick(t);
        CHECK_EQ(int(ui.charger_test_results().level()), int(ct::Level::Deep));
        CHECK_EQ(ui.pd_spec().active(), false);   // nothing starts PD Spec after it
    }
    {
        fixture();
        g_stub.prefs.ct_level = uint8_t(ct::Level::Deep);
        Ui ui; ui.init(0); ui.set_rotation(0, 0); ui.tick(1000);
        ui.charger_test_set_level(g_stub.prefs.ct_level);
        CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, unsigned(ct::Level::Deep));
        CHECK_EQ(ui.charger_test_set_level(uint8_t(ct::Level::Medium), true), true);
        CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, unsigned(ct::Level::Medium));
        CHECK_EQ(ui.push_menu(Menu::CtSettings, 1100), true);
        settle(ui, 1100);
        press(ui, Button::Back, 1200);
        settle(ui, 1200);
        CHECK_EQ((ui.charger_test_selection() >> 28) & 3u, unsigned(ct::Level::Deep));
    }
}

// The Rd and the hold of a `pd attach` or a Link read are not the page's: passing it in the ring took them off and the 5 V contract went
// 30 s later (hardware 2026-12-23). A run's own Rd still goes with the page (test_start_presents_rd).
static void test_leaving_without_a_run_keeps_a_foreign_rd() {
    const auto attached = [] { g_stub.rd_run = true; g_stub.rd_run_changes = 0; };
    const auto kept = [] { CHECK_EQ(g_stub.rd_run, true); CHECK_EQ(g_stub.rd_run_changes, 0); };
    for (int how = 0; how < 4; ++how) {
        fixture(); attached();
        Ui ui; open(ui);
        if (how) review(ui);
        if (how == 2) { start_press(ui, 1300); CHECK_EQ(ui.charger_test_stage(), 4); }   // the confirm window is open, nothing taken yet
        if (how == 3) { g_stub.pm.vbus_mv = 9000; ui.tick(1250); start_press(ui, 1300); kept(); }   // the first press refused: a 9 V contract
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1500);
        kept();
        ui.goto_page(static_cast<uint8_t>(Page::ChargerTest), 1600);
        ui.goto_page(static_cast<uint8_t>(Page::Home), 1700);
        kept();
    }
    {   // a run stopped here, then somebody attached: the finished run owns nothing any more
        fixture();
        Ui ui; open(ui); review(ui);
        start_press(ui, 1300); confirm_press_nowait(ui, 1400); finish_wait(ui, 1400);
        CHECK_EQ(ui.charger_test_busy(), true);
        CHECK_EQ(ui.charger_test_stop(1500) == ChargerTestSession::Stopped::Run, true);
        uint32_t t = 1500;
        for (; t < 30000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_busy(), false);
        ui.tick(t += 100);
        attached();
        ui.goto_page(static_cast<uint8_t>(Page::Home), t += 100);
        kept();
    }
}

int main() {
    test_leaving_without_a_run_keeps_a_foreign_rd();
    test_the_run_keeps_starts_own_attach();
    test_light_run_unrun_levels();
    test_full_runs_list_what_the_head_counts();
    test_a_unit_attach_that_read_the_cable_asks_for_the_list();
    overlap_enable();
    test_hidden_legacy_units_leave_the_tests_step();
    test_legacy_switch_flips_the_draft_without_losing_picks();
    test_legacy_switch_refreshes_the_counters();
    test_depth_row_round_trip_repaints_review();
    test_explicit_legacy_units_still_run_when_hidden_and_do_not_leak();
    test_hidden_legacy_default_run_has_no_legacy_rows();
    test_view_says_what_the_setup_shows();
    test_view_carries_the_wait_and_the_run();
    test_deep_checks_reach_the_journal_meta(); test_deep_checks_reach_the_journal_meta(1);
    test_spec_after_a_run_borrows_the_sweep_buffer_safely();
    test_waiting_plus_minus_do_nothing();
    test_waiting_footer_says_how_to_wake();
    test_waiting_names_the_line_being_tried();
    test_waiting_logs_the_plus_hold();
    test_plus_hold_off_waiting_is_silent();
    test_waiting_cc_cells_show_raw_mv_while_plus_is_down();
    test_the_run_owns_the_idle_wake_line_for_its_whole_run();
    test_results_and_cursor_outlive_the_page();
    test_every_results_row_opens_only_its_own_steps();
    test_resume_goes_on_while_another_page_shows();
    test_ra_guard_refuses_a_cable();
    test_refuse_stage_wording_and_skip_spoof_keeps_the_pick();
    test_ra_guard_speaks_on_the_second_ok();
    test_ra_guard_lets_a_direct_charger_through();
    test_self_supplied_start();
    test_planned_reattach();
    test_resume_unattended_goes_on_by_itself();
    test_self_powered_vbus_loss_keeps_the_journal_open();
    test_resume_stage_renders(); test_resume_rearms_the_cable_identity();
    test_a_handover_reboot_takes_the_best_line();
    test_resume_boot_arm_refused_is_retried_by_the_resume();
    test_boot_arms_the_selected_identity_when_self_powered();
    test_boot_does_not_arm_without_an_identity_or_when_not_self_powered_or_unsafe();
    test_back_ends_an_unsafe_run();
    test_wizard_pick_survives_a_reboot_and_arms_on_a_self_powered_boot();
    test_spoof_tool_pick_survives_a_reboot();
    test_hid_powered_boot_restores_the_selection_without_arming();
    test_saved_clone_selection_and_a_clone_that_is_gone();
    test_a_clone_deleted_while_running_clears_the_record();
    test_blank_volume_defaults_to_the_epr_spoof();
    test_an_explicit_off_pick_stays_off();
    test_start_on_a_blank_volume_arms_the_epr_spoof();
    test_the_retired_builtin_id_reads_as_oneplus_100w();
    test_the_record_is_written_only_when_the_selection_changes();
    test_a_failed_write_is_retried();
    test_off_is_remembered();
    test_bus_powered_run_behaves_like_self_powered();
    test_resume_after_reboot_never_waits_for_ok();
    test_resume_waits_for_vbus_without_giving_up();
    test_resume_cancelled_by_back_at_boot();
    test_resume_host_powered_presents_rd();
    test_resume_host_powered_back_drops_the_rd();
    test_a_final_stop_closes_the_journal_before_it_skips();
    test_a_row_in_flight_writes_no_journal_record(); test_a_row_in_flight_paints_inside_the_budget();
    test_the_plan_is_written_in_pieces_before_the_first_request(); test_a_busy_link_defers_the_plan_but_not_for_ever();
    test_the_arm_is_pumped_between_the_ticks(); test_a_slow_pump_goes_back_to_one_a_tick(); test_a_pass_keeps_the_write_gate_and_leaves_the_drain_to_the_ticks();
    test_passes_alone_move_a_running_test_on();
    test_a_cancel_during_the_plan_leaves_no_run();
    test_start_saves_the_last_run_first(); test_a_failed_save_of_the_last_run_is_said(); test_a_stop_during_the_save_leaves_no_run(); test_a_replan_is_polled_and_done_before_the_first_phase_marker();
    test_a_row_in_an_engine_window_paints_nothing(); test_the_unit_row_shows_the_step_under_test(); test_a_light_run_bar_starts_empty_and_only_fills();
    test_the_gap_line_names_the_blocked_window(); test_a_started_row_that_ends_as_a_skip_still_logs_its_gap();
    test_the_vooc_chip_names_the_unit();
    test_a_handshake_window_says_why_the_screen_is_still(); test_the_running_screen_keeps_updating_through_a_qc_handshake();
    test_the_graph_label_and_the_dot_follow_the_step();
    test_the_bar_rescales_only_at_a_row_change();
    test_the_window_line_on_real_rows();
    test_vooc_running_window_is_the_range(); test_the_running_dot_follows_the_qc2_level();
    test_interludes_name_their_own_activity();
    if (std::getenv("K2_DUMP")) for (uint8_t rot = 1; rot < rotations(); ++rot) interludes_in_rotation(rot);
    test_plus_and_minus_leave_running_as_it_is(); test_the_hero_repaints_at_most_twice_a_second();
    test_running_states_in_four_rotations();
    test_running_states_checks();

    test_resume_self_and_bus_powered_present_no_rd();
    test_resume_host_powered_refusals();
    test_resume_host_powered_identity_follows_the_guard();
    test_resume_replay_is_transient_scratch();
    test_no_journal_releases_an_inherited_rd();
    test_cable_list_rows_and_default();
    test_cable_dialog_off_is_todays_start();
    test_cable_dialog_builtin_run_owns_ra_and_spoof(); test_cable_identity_is_dropped_for_a_legacy_unit_and_back_for_the_pd_unit();
    test_a_run_holds_the_list_its_own_identity_heard(); test_the_cable_checks_last_attach_serves_a_run_with_the_same_identity();
    test_a_one_wire_cable_drops_the_identity_for_the_run(); test_a_one_wire_cable_on_a_pinned_k2_only_warns();
    test_run_identity_is_released_when_the_run_ends(); test_run_identity_survives_no_run_in_a_session();
    test_abandoned_resume_releases_the_runs_identity();
    test_busy_refusal_names_the_cause_and_the_way_out(); test_tools_spoof_survives_a_runs_end(); test_review_after_a_run_with_an_identity();
    test_the_vooc_units_wear_no_cable_identity();
    test_cable_step_next_curr_and_start_takes_over();
    test_cable_dialog_saved_clone();
    test_cable_dialog_every_builtin_row();
    test_cable_dialog_scrolls_with_many_clones();
    test_the_lenovo_row_fits_every_rotation();
    test_the_lenovo_cable_asks_6750_on_the_c135_list();
    test_cable_dialog_refusals();
    test_cable_dialog_back_during_confirm_goes_passive();
    test_confirm_window_back_and_expiry_touch_nothing();
    test_cable_choice_remote_default();
    test_results_selection_moves_and_view_follows_it();
    test_results_incremental_repaint_matches_forced();
    test_results_update_matches_forced();
    test_transition_capture_hooks();
    test_run_events_follow_the_run();
    test_start_wait_is_not_blocking();
    test_start_presents_rd();
    test_start_on_a_pulsing_port_presents_rd();
    test_spoof_on_a_pulsing_port_warns();
    test_selection_and_focus_rendering();
    test_long_ok_toggles_a_group();
    test_long_identity_rendering();
    test_results_strip_is_runnings();
    test_results_grid_rows_rail_and_footer();
    test_results_cells_are_flat_fills();
    test_a_capped_range_reads_amber_and_says_how_far_it_got();
    test_a_pass_or_a_skip_reads_as_placeholders();
    test_step_toast_window_agrees_with_the_word();
    test_epr_fail_reasons_fit_the_step_toast();
    test_every_step_note_is_shown_whole();
    test_toasts_time_out();
    test_steps_rows_show_whole_labels();
    test_setup_lists_dim_at_ends();
    test_results_arrows_dim_at_ends();
    test_step_label_gallery();
    test_pd_block_scenes();
    test_a_pd_line_opens_its_own_steps();
    test_grid_one_line_per_kind_renders();
    test_every_step_is_on_some_results_line();
    test_readme_frames();
    test_ufcs_results_and_detail_show_the_mode_current();
    test_results_best_line_names_the_best_modes();
    test_pd_version_answer_against_the_offer();
    test_results_grid_is_frozen_at_run_end();
    test_vsafe5_review();
    test_preflight_refusal_is_logged();
    test_preflight_wrong_voltage_under_pdo1_contract_is_logged();
    test_the_running_counter_counts_executed_rows_like_the_bar();
    test_not_offered_steps_are_not_counted_as_skips();
    test_light_listing_is_not_counted_as_skips();
    test_family_steps_scenes();
    test_what_did_not_run_names_epr_avs();
    test_a_long_family_list_scrolls_under_its_header();
    test_a_step_walk_miss_reads_as_a_caution();
    test_a_transition_flag_reads_as_a_caution();
    test_state_change_log_keeps_the_full_state_name_in_the_format();
    test_pd_sweep_selection_bits_are_retired();
    test_scp_sweep_is_a_selection_bit();
    test_scp_sweep_row_in_the_huawei_entries();
    test_scp_sweep_results_scene();

    test_the_default_run_is_medium();
    test_level_shows_on_review();
    test_preset_counts_follow_the_depth();
    test_preset_counts_follow_the_unit_list();
    test_an_old_journal_resumes_without_the_default_sweep();
    test_self_powered_review_note(); test_review_carries_the_other_port_warning(); test_review_names_the_sweep_step(); test_phantom_evidence_does_not_refuse_a_run_but_a_load_does(); test_self_powered_run_is_on_the_card(); test_card_save_retried_when_scratch_held(); test_a_cable_read_once_stays_with_the_run(); test_review_last_result_names_its_source(); test_review_last_result_without_its_card(); test_review_status_never_covers_the_focused_row(); test_review_status_moves_off_the_focused_row(); test_review_counts_only_rows_that_run();
    test_pps_wire_headroom_note();
    test_review_pill_covers_its_row();
    test_review_pill_close_renders_its_rows();
    test_first_menu_and_pd_bundles();
    test_tests_list_presets();
    test_back_chain();
    test_review_is_the_first_page();
    test_review_shows_the_armed_identity();
    test_armed_marker_is_shared_with_tools_spoof();
    test_full_help_text();
    test_confirmation_and_capture(); test_fake_offers_refused();
    test_group_selection_and_empty_refusal(); test_cable_pick_only_selects_and_start_arms();
    test_start_with_off_disarms_a_tools_spoof();
    test_cable_page_never_writes_flash(); test_spoof_refusals_and_shared_busy(); test_confirmation_bound_to_exact_proposal();
    test_skip_results_and_deselection(); test_navigation_and_stop_controls();
    test_start_waits_for_the_caps();
    test_decisions_use_the_unaveraged_vbus();
    test_remote_start_is_the_devices_start(); test_start_ends_a_running_survey_instead_of_a_busy_refusal(); test_start_after_a_finished_run_takes_its_contract_over(); test_a_live_source_gets_the_rd_off_gap_before_the_cable(); test_a_bus_powered_k2_gets_no_rd_off_gap(); test_inline_at_entry_touches_nothing(); test_start_is_refused_inline(); test_inline_latch_during_the_wait_restores_the_port();
    test_vooc_family_results_read_watts_levels();
    test_vooc_results_by_level();
    test_vooc_family_silent_reads_no_answer();
    test_silent_vivo_reads_no_reply_not_a_fail();
    test_silent_qc_reads_no_reply_not_a_fail();
    test_qc3_sweep_window_is_150mv();
    test_open_dpdm_lines_read_one_cause();
    test_xiaomi_unit_scenes();
    test_transient_current_spike_does_not_abort_run();
    {
        // capture_identity() must keep already-decoded ext.mfr / ext.caps_ext VID/PID and caps_ext.pdp_w
        // even when VDM identity is placeholder FFFF:FFFF and no new probe ran.
        fixture(); stub_cards_reset();
        g_stub.probe_ok = false;
        g_stub.vdm.identity.valid = true;
        g_stub.vdm.identity.vid = 0xFFFF;
        g_stub.vdm.identity.pid = 0xFFFF;
        g_stub.ext.caps_ext.valid = true;
        g_stub.ext.caps_ext.vid = 0x2717;   // not a BBK VID: the VIVO rows are skipped "VID not OPPO/OnePlus/vivo", and the card is still saved
        g_stub.ext.caps_ext.pid = 0x4321;
        g_stub.ext.caps_ext.pdp_w = 67;
        Ui ui; open(ui); only_vivo_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        CHECK_EQ(ui.charger_test_stage(), 6);
        std::array<uint16_t, 8> nums{};
        const size_t n = report_card::hw::numbers(nums);
        report_card::Card c;
        CHECK_EQ(n && report_card::hw::get(nums[0], c), true);
        CHECK_EQ(c.id.vid, 0x2717);
        CHECK_EQ(c.id.pid, 0x4321);
        CHECK_EQ(c.id.pdp_w, 67);
    }
    {
        // An EPR charger (Baseus 140W: Source_Cap_Ext PDP=100W EPR=140W) is saved under its EPR power, not "100W".
        fixture(); stub_cards_reset();
        g_stub.probe_ok = false;
        g_stub.ext.caps_ext.valid = true;
        g_stub.ext.caps_ext.vid = 0x2717; g_stub.ext.caps_ext.pid = 0x4321;
        g_stub.ext.caps_ext.pdp_w = 100; g_stub.ext.caps_ext.epr_pdp_w = 140;
        Ui ui; open(ui); only_vivo_review(ui);
        start_press(ui, 1300); press(ui, Button::Ok, 1400);
        for (uint32_t t = 1500; t <= 600000 && ui.charger_test_busy(); t += 100) ui.tick(t);
        std::array<uint16_t, 8> nums{};
        const size_t n = report_card::hw::numbers(nums);
        report_card::Card c;
        CHECK_EQ(n && report_card::hw::get(nums[0], c), true);
        CHECK_EQ(c.id.pdp_w, 140);
        CHECK_STR(c.name, "XIAOMI 140W");
    }
    test_start_reads_the_vid_before_vivo_rows(); test_start_warns_when_the_list_changed(); test_a_passing_epr_step_proves_the_cards_cable(); test_card_keeps_a_listed_epr_list(); test_start_does_not_warn_without_a_known_charger();
    test_the_vendor_turn_opens_for_the_test_alone();
    test_card_keeps_the_charger_identity();
    test_start_does_not_warn_by_list_shape_without_an_id(); test_start_reads_the_id_before_the_list_check();
    test_start_compares_within_one_cable_class(); test_start_warns_across_plain_and_five_amp_cables(); test_start_warning_worst_text();
    test_remote_level_serves_one_run_and_settings_leave_resyncs();
    return test_report("test_ui_charger_test");
}
