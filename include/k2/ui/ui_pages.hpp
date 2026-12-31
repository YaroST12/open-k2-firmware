// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The screens behind one small interface. Each page draws its static layout, refreshes its
// changing fields, takes the events the global handler left over and says what the four
// buttons do right now. Pages are plain static objects owned by Ui.
#pragma once
#include "k2/ui/ui_fc_release.hpp"
#include "k2/core/build_config.h"
#include <array>
#include <cstdint>
#include <optional>
#include <span>
#include "k2/core/memstat.hpp"
#include "k2/ui/gfx.hpp"
#include "k2/ui/home_cards.hpp"
#include "k2/ui/home_cell.hpp"
#include "k2/ui/home_model.hpp"
#include "k2/ui/kit.hpp"
#include "k2/ui/rail_title.hpp"
#include "k2/chargertest/list_tag.hpp"
#include "k2/chargertest/report_card_delta.hpp"
#include "k2/chargertest/result_layout.hpp"
#include "k2/ui/result_grid_row.hpp"
#include "k2/ui/list_view.hpp"
#include "k2/ui/ui_cable_list.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_connection.hpp"
#include "k2/ui/ui_match.hpp"
#include "k2/ui/ui_tools.hpp"
#include "k2/ui/ui_emmenu.hpp"
#include "k2/pd/vbus_pulse.hpp"
#include "k2/ui/ui_qrtest.hpp"
#include "k2/ui/ui_events.hpp"
#include "k2/ui/ui_labels.hpp"
#include "k2/ui/ui_types.hpp"
#include "k2/ui/ui_widgets.hpp"

#include "k2/drivers/adc.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/chargertest/charger_journal.hpp"
#include "k2/pd/pd_limiter.hpp"
#include "k2/pd/transcap.hpp"
#include "k2/fastcharge/ai_recog.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/ra_guard.hpp"
#include "k2/pd/cable_kelvin.hpp"
#include "k2/pd/cable_presence.hpp"
#include "k2/chargertest/resume_text.hpp"
#include "k2/pd/emlib.hpp"
#include "k2/core/bss_zero.hpp"
#include "k2/pdstress/plan.hpp"
#include "k2/pd/emrec.hpp"
#include "k2/fastcharge/fastcharge.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/ui/trend.hpp"
#include "k2/pd/pd_tabs.hpp"
#include "k2/pd/pd.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/fastcharge/fctrig.hpp"
#include "k2/ui/ui_trigger.hpp"
#include "k2/pd/pd_identify.hpp"
#include "k2/ui/ui_pdtrig.hpp"
#include "k2/ui/ui_wizard.hpp"
#include "k2/ui/wait_plus.hpp"
#include "k2/chargertest/charger_test.hpp"

namespace k2 {

class Ui;

// State every page reads; owned by Ui, filled in its tick().
struct UiContext {
    UiContext() {}   // the K2_BSS_OBJ members delete the implicit default constructor
    struct Frozen {
        power::Metrics pm K2_BSS_ZERO;
        std::optional<adc::Reading> analog;
        uint32_t elapsed_s K2_BSS_INIT(0);
        home::ProtoInfo proto K2_BSS_ZERO;                       // the protocol row of that reading
    };
    // What a page remembers after it is left. Pages are built when entered and destroyed when left (page_arena.hpp), so
    // anything that must survive a page switch lives here, not in the page; the page holds a reference under its old name.
    struct Remembered {
        trend::Window home_window K2_BSS_INIT(trend::Window::S10);   // Home: the trend window OK short cycles (S10 = 0)
        home::Qty home_hero K2_BSS_INIT(home::Qty::W);               // Home: the hero quantity Long Back cycles (uiprefs, restored at boot; W = 0)
        std::array<home::BoxKind, home::kBoxCount> home_boxes K2_BSS_INIT(home::kDefaultBoxes);   // Settings > Home boxes (uiprefs, restored at boot)
        home::BoxCycler boxes;                            // Home: the 3 configurable 74x66 boxes + attention dot
        home::Attention attention;                        // Home: what is changing now, drives box highlight/pull
        home::DiagDwell diag_dwell;                       // Home: when row 1 first showed each event finding
        uint8_t long_back K2_BSS_INIT(0);                // Settings: the ring position long Back jumps to (ring::Pos; Home = 0; uiprefs)
        int settings_sel K2_BSS_INIT(0);                  // Settings: the highlighted row
        int tools_sel K2_BSS_INIT(0);                     // Tools: the highlighted row
        trig::Model trigger;                              // FC trigger: the draft (protocol, target) survives cancel()
#if K2_PDSTRESS
        struct PdStress {                                 // Tools > PD Stress: the setup the next START uses
            std::uint16_t mask = pdstress::kDefaultSeqMask;   // picked sequences (bit = pdstress::Seq)
            std::uint16_t closed_run K2_BSS_INIT(0);      // PdStressSession::run_no() of the result last saved or discarded
            std::uint8_t cycles = 2;                      // index into PdStressPage::kCyclesPct (25 / 50 / 100 / 200 %)
            std::uint8_t pace K2_BSS_INIT(0);             // pdstress::Options::pace
            std::uint8_t sel K2_BSS_INIT(0);              // the Setup list's cursor
        } pdstress;
#endif
        struct PdSpec {                                   // Tools > PD Spec: which result the page has closed
            std::uint16_t closed_run K2_BSS_INIT(0);      // PdSpecSession::run_no() of the result last closed (the page opens Results for a newer run)
            bool unlocks K2_BSS_INIT(false);              // Review's Unlocks row: the next START judges the plain, EPR and Xiaomi cables in turn
            std::uint16_t open_card K2_BSS_INIT(0);       // "Last result": the card whose PD SPEC section the Cards page opens on (its enter() takes and clears it)
        } pdspec;
        std::array<uint8_t, bench::kPlaces> place_sel K2_BSS_ZERO;  // each place's last action (the Link places: conn::Act + 1): repeating a job is OK, OK, OK
        uint8_t link_tab K2_BSS_INIT(0);                  // Link: the card (conn::Tab) last left, which the ring rebuilds on
#if K2_PDLIMIT
        bool lim_keep_cut K2_BSS_INIT(false);             // PD Limit: Cut choice (drop vs keep) preserved across off/on cycles
#endif
        struct Ripple {                                              // Meter > Ripple: persisted scope settings across face flips
            uint8_t timebase K2_BSS_INIT(0);                         // 0 = Auto, 1..7 = fixed kTimebases[timebase - 1]
            uint8_t scale K2_BSS_INIT(0);                            // 0 = Auto
            uint8_t trigger K2_BSS_INIT(0);                          // 0 = Auto, 1 = Free
            bool hold K2_BSS_INIT(false);
            bool envelope K2_BSS_INIT(false);                        // keep every column the trace covered, dark, behind it
        } ripple;
    };
    // The pending QR scan-test request (remote Cmd::QrTest op 1, k2/ui/ui_qrtest.hpp): the (version, px, quiet) of
    // the next show, consumed by QrTestPage::enter(). The page itself lives in the page arena.
    struct QrTestReq { std::uint8_t version K2_BSS_INIT(0), px K2_BSS_INIT(0), quiet K2_BSS_INIT(0); };

    // --- Hot 1-byte flags/enums in offset 0..31 (16-bit Thumb ldrb/strb) ---
    bool pm_online K2_BSS_INIT(false);
    // True while the Ui paints a whole page onto a screen it knows is kBg everywhere (after the full clear or the erase pass:
    // Ui::paint_incoming, render_for_capture). A page's first paint may then skip a body wipe, since the pixels are already
    // kBg. Never true in the erase replay, a resync or a refresh: those paint over live ink.
    // False while an OPAQUE page paints (Ui::page_opaque / menu_opaque): the switch skipped the erase pass, the old page's ink
    // is still there, and the page must write every pixel of the content itself, the gaps between its cells included
    // (kit::fill_except / kv_ground lay the ground in the same pass, so no pixel is streamed twice).
    bool blank K2_BSS_INIT(false);
    bool keep_status K2_BSS_INIT(false);   // a static repaint that only restores pixels (a toast ended): status toasts are not raised again
    bool inline_mode K2_BSS_INIT(false);   // a live sink is attached: active operations are gated (refused, no confirm)
    bool plus_key K2_BSS_INIT(false);      // the physical + key is down right now (Waiting watches it: it is wired to the CC pins)
    fastcharge::Protocol fc K2_BSS_INIT(fastcharge::Protocol::Pending);         // passive D+/D- verdict
    fastcharge::Protocol fc_lines K2_BSS_INIT(fastcharge::Protocol::Pending);   // the pair alone (fastcharge::lines())
    bool trig_armed K2_BSS_INIT(false);    // trigger above 5 V: first OK given, waiting for the second
    bool id_no_device K2_BSS_INIT(false);  // Identify was refused: nothing on CC, VBUS low (clears itself once something appears)
    bool em_scanned K2_BSS_INIT(false);
    bool em_scanning K2_BSS_INIT(false);
    bool em_found K2_BSS_INIT(false);
    bool em_quiet K2_BSS_INIT(false);      // the last listen window ended without a cable reply
    uint8_t rotation K2_BSS_INIT(0);       // physical LCD rotation, supplied by Ui
    QrTestReq qrtest;

    // --- Hot 32-bit/16-bit scalars in offset 20..124 (16-bit Thumb ldr/str) ---
    Ui *ui K2_BSS_INIT(nullptr);
    PaintBudget *budget K2_BSS_INIT(nullptr);   // active per-pass slice budget; nullptr during atomic screenshots/boot
    bool slice = false;   // update() goes on with a paint, milliseconds after the call before: what a tick refreshes can wait for the next one
    uint32_t now K2_BSS_INIT(0);                // time of the event being dispatched
    std::int32_t vbus_fast_mv K2_BSS_INIT(0);   // VBUS without the 2.5 s average: every judgement of a VBUS transition reads this, pm is display
    uint32_t cap_mv = 5000;                     // highest voltage a request may ask for (power monitor limits)
    // The contract's power ceiling in whole watts while live (graphs::limit_mw: under PPS the requested level), refreshed every
    // 100 ms with the sag level; the trend records it per column for the Graphs page's dotted limit. 0 = none known.
    uint32_t limit_w K2_BSS_INIT(0);
    uint32_t sag_level_mv K2_BSS_INIT(0);
    uint32_t em_listen_until K2_BSS_INIT(0);    // passive listen window after a sniff that heard nothing (0 = none)
    Surface content K2_BSS_ZERO;
    Surface screen K2_BSS_ZERO;                 // the same content area in panel pixels (224 x 240 or 240 x 224 by rotation): what a page draws on unscaled
    LiveTracker live;                           // Stale lifecycle (design 6.6): when VBUS was last present

    // --- Frequently accessed structs (all well under 1024 B from UiContext*) ---
    K2_BSS_OBJ(power::Metrics, pm);              // what the screen shows: One Euro smoothed (Settings > Smoothing)
    K2_BSS_OBJ(power::Metrics, pm_avg);          // the 128-sample average: the charger test's current, link detection
    // Shared transient floating toast pill (Option B: 16 px bottom-center overlay, ~2.5 s auto-expiry).
    Toast toast;
    Remembered keep;
    std::optional<adc::Reading> analog;         // averaged ADC sweep, once available
    // Home's PEAK and SAG cards: peaks and the worst dip since attach (or the last long OK on Home), fed from the raw sample
    // in Ui::tick against `sag_level_mv`, the level in force (home::sag_level_mv, refreshed every 100 ms while live).
    home::Extremes extremes;
    EnergyMeter meter;
    vooc::Live vooc K2_BSS_ZERO;                // inline VOOC monitor: a proven session now + the last raw 0x82 reply (fastcharge::vooc_live)
    K2_BSS_OBJ(pd::VbusPulse, vbus_pulse);       // VBUS pulsing with no sink (usb-a-sink-probe-pulse), fed every tick from vbus_fast_mv
    Frozen last;                                // the last steady live snapshot (Ui::note_last: a falling VBUS or a released contract never lands here)

    // --- Large buffers last (keep all hot fields above well under 4096 B) ---
    // The one cable-identity list: its selection (what the next charger-test START presents), its saved-clone cache and its
    // armed marker. The wizard's Cable step and Tools -> Spoof both read and change this, so they always agree.
    CableIdentityList cables;
    // The one list view of the simple menu pages (Tools, Settings, Autorotate, USB link): only one is visible at a time, so
    // they share it instead of each owning a 10-row ListView. A page binds it in draw_static().
    kit::RowList rows;
    trend::CompactTrend trend;                  // Home v3 strips & Graphs: V / A / W at 100 ms, 1 s and 10 s resolution

    // The pure precheck over the live readings (unknown = -1): is there a device to ask at all?
    bool no_device() const {
        return pd::identify_no_device(analog ? analog->cc1_mv : -1, analog ? analog->cc2_mv : -1,
                                      pm_online ? pm.vbus_mv : -1);
    }
    bool stale() const { return live.seen() && pm_online && pm.vbus_mv < 1000; }
};

// Pure row text of the pages that show the analog front end (host-tested).
inline constexpr int kLinesAnalogRows = 9;               // rows of lines_row_text
inline constexpr int kLinesRows = kLinesAnalogRows + 2;  // plus the two AI recognition rows (ai::recognise)
void lines_row_text(int index, const std::optional<adc::Reading> &r, fastcharge::Protocol p, StrBuf<24> &out);
// "Contract PDO4 20V 3A" for the sink's Request seen on the line (or "PDO4 20V 3A" when the long
// prefix would overflow the row); empty when no Request was decoded.
void contract_text(const pd::Contract &c, StrBuf<24> &out);
// Saved-cable table values (host-tested): row 0 the name, then VID:PID, Vendor, PD, Rating, Type, Speed.
inline constexpr int kEmDetailRows = 7;
void em_detail_value(int index, const emlib::Entry &ent, StrBuf<24> &out);
void temp_short_text(const std::optional<adc::Reading> &r, StrBuf<8> &out);   // MCU die temp: "MCU37C" / "MCU --"
// The live setup the tool readiness reads (the link and the power monitor; ui_tools.hpp).
SetupState setup_state(const UiContext &c);
// What an action of a place does when OK opens it: a tool's menu or a page.
void open_bench_act(Ui &ui, const bench::Act &a, uint32_t now_ms);

// FC protocol pill on the Home totals card: the verdict's short name cut to 4 characters
// ("QC3", "AFC", "VOOC"); empty when there is no verdict worth a pill.
void fc_pill_text(fastcharge::Protocol p, StrBuf<6> &out);

// Shared out-of-line page helpers (implemented in src/ui/ui_pages.cpp) to avoid per-TU duplication.
namespace pg {
// The armed cell of a two-press confirm: "closes in Ns" under `word`, the bar draining over Ui::kConfirmWindowMs until `until`.
void draw_countdown(kit::ActionCell &cell, std::string_view word, uint32_t until, uint32_t now, PaintBudget *bg = nullptr);
[[gnu::noinline]] bool put_field_buf(FieldBase &f, char *cur, PaintBudget *bg, std::string_view s,
                                     uint16_t fg = kText, uint16_t bg_col = kBg);
inline bool put_field(FieldBase &f, PaintBudget *bg, std::string_view s, uint16_t fg = kText, uint16_t bg_col = kBg) {
    return put_field_buf(f, f.cur_data(), bg, s, fg, bg_col);
}
[[gnu::noinline]] void invalidate_fields(Field *f, int n);
[[gnu::noinline]] void clear_body(const Surface &c, int16_t y0 = 0);
[[gnu::noinline]] std::string_view stash_str(char *dst, std::size_t cap, std::string_view s);
inline uint32_t mix_str(uint32_t h, std::string_view s) { return k2::mix(h, s); }
inline uint32_t mix_str(std::string_view s) { return k2::mix(s); }
[[gnu::noinline]] uint32_t mix_cstr(uint32_t h, const char *s, std::size_t max_len = ~std::size_t(0));
[[gnu::noinline]] uint32_t mix_u32s(uint32_t h, const uint32_t *w, std::size_t n);
[[gnu::noinline]] uint32_t mix_u16s(uint32_t h, const uint16_t *w, std::size_t n);
[[gnu::noinline]] uint32_t mix_bytes(uint32_t h, const void *p, std::size_t n);
[[gnu::noinline]] uint32_t mix_bytes(const void *p, std::size_t n);
[[gnu::noinline]] void put_exact_unit(StrBufBase &out, uint32_t milli, char unit = 0);
[[gnu::noinline]] void put_unit_or_dash(StrBufBase &out, bool ok, int32_t val, int dec, char unit, bool abs_val = false);
[[gnu::noinline]] std::string_view trim_left(std::string_view s);
inline void put_dv(StrBufBase &out, unsigned dv) { put_exact_unit(out, dv * 100u, 'V'); }
inline void put_volts_trim(StrBufBase &out, int32_t mv) { out.put_exact(mv < 0 ? 0u : static_cast<uint32_t>(mv)); }
}  // namespace pg

// "20V 3A" for the negotiated PD contract (home_contract_text without the "PD " tag), "QC3 9V" for legacy.
void home_contract_short(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus_mv, StrBuf<13> &out);
// "PD 9V 3A" for the negotiated contract (the Request on the line), "QC3 9V" for a detected legacy
// protocol at the measured VBUS; empty when neither (or without VBUS).
void home_contract_text(const pd::Contract &c, fastcharge::Protocol p, int32_t vbus_mv, StrBuf<13> &out);
// "5A 100W" from the cable e-marker, "no e-marker" without one.
void home_cable_text(const pd::Emarker &em, StrBuf<12> &out);
// Detail page rows: "5A 100W 20V EPR", "100W max, 3 PDO" (empty without source caps).
void detail_cable_text(const pd::Emarker &em, StrBuf<28> &out);
void detail_offer_text(const pd::SourceCaps &caps, StrBuf<28> &out);
// "CC1 1.62V"; "CC1 -.--V" while the ADC has no reading (mv < 0).
void home_cc_text(int cc, int32_t mv, StrBuf<10> &out);
void model_row_text(StrBuf<24> &out);                                           // "HW Q6.03"
// K2 page RX row: "12 on CC1"; "12, CC off" while the PD chip watches no line (active_cc 0).
void rx_row_text(uint32_t rx_count, uint8_t cc, StrBuf<24> &out);

// What the Home info row says in place of the protocol tag and value while there is no source:
// "No source" (mode 1), empty (mode 0), nullptr when live or stale. Mode: 0 no meter, 1 idle, 2 live, 3 stale.
const char *home_idle_note(uint8_t mode);

class PageIf {
public:
    virtual void draw_static() = 0;                 // clear-screen layout: title, headers, fields
    virtual void update(uint32_t now_ms) = 0;       // refresh what changed (also the list rows)
    virtual bool on_event(Event e) = 0;             // true = consumed
    virtual Strip labels() const = 0;         // what the four buttons do now
    virtual void invalidate() = 0;                  // forget what is on screen (after a capture)
    virtual void invalidate_for_capture() { invalidate(); }
    // Copy the live counters the page shows (those that change while the UI is drawing, like the
    // USB stats) so that every draw of one frame sees one consistent set. Default: nothing live.
    virtual void sample() {}
    // The page is about to be replaced (paging, BACK, the remote's set-page). Default: nothing.
    virtual void leave() {}
    // The page was just pushed as a submenu (Ui::push_menu), before its first draw. Default: nothing.
    virtual void enter() {}
    // The page draws over the whole panel, the button strip's edge included (a full-screen QR code): the Ui then leaves the
    // strip unpainted, key-press flashes too, so nothing lands on the code. Default: the strip is shown.
    virtual bool hides_strip() const { return false; }
    // Option B Opposite Telemetry Rail descriptor (MastheadCell title/dots + telemetry mode).
    virtual kit::OppRailSpec opp_rail() const { return {}; }
protected:
    ~PageIf() = default;
};

// A page of the rotation (id < Page::Count) or a submenu (id == Page::Count). A submenu has a plain
// title bar, never consumes BACK (the Ui pops it) and labels [+]/[-] as scrolling, not paging.
class PageBase : public PageIf {
public:
    kit::OppRailSpec opp_rail() const override;
protected:
    [[gnu::noinline]] PageBase(UiContext &c, Page id, const rail::Title &title);
    bool is_menu() const { return id_ == Page::Count; }
    // Option B (Pure 2-Side-Bar): title, pager dots and telemetry live on the Opposite Telemetry Rail; the legacy TopBar
    // helpers are no-ops.
    void title_bar() {}
    void title_badge(bool) {}
    // Short [+] / [-] scroll `lv` down / up one row; declined when the list does not overflow.
    bool scroll_event(ListView &lv, Event e, uint32_t now_ms = 0);
    // Shared settings pick list on ctx_.rows: init, repaint after a view change, draw, [+]/[-] clamp step.
    void pick_list_init(kit::RowList::RowFn fn, int n, int cur);
    void pick_list_reshow(int n, int cur);
    void pick_list_draw(int cur);
    bool pick_list_step(Event e, int &cur, int n);
    Strip base_labels() const;
    bool kv_below(const kit::KvLayout &L, int rows, bool admit_last);

    UiContext &ctx_;
    Page id_;
    const rail::Title *title_;   // the rail name (one of include/k2/ui/rail_title.hpp)
};

class ChargerTestPage;
// A Steps row's note: the verdict and its reason in sentence case ("Caution: overshoot +1", "Skip: no VCONN from source"); nothing for
// a plain pass; the reason alone when both are wider than kit::kNoteMaxPx (test_ui_charger_test walks every note). `b` holds the text.
std::string_view step_note(StrBufBase& b, const charger_test::Step& s, const ctsweep::View& view);

// The charger the link holds now, as a report card identifies it (fingerprint of the caps, VID/PID and rated power from what the probes
// already read; fp 0 = no PD source caps). `mfr` (>= 13 bytes, optional) gets the Manufacturer_Info text the card's auto name uses.
// Defined in ui_charger_test.cpp: the charger test's run start and the PD Spec tool's card section share it.
report_card::Identity live_card_identity(std::span<char> mfr = {});
// The card the charger test's "Last result" asked the Cards page to open on its results (0 = none); taking it clears it.
uint16_t take_ct_open_card();
// The charger's stable id (report_card::stable_id) from the vendor ids a probe read and the Source_Cap_Extended XID of this attach: 0 = not known.
std::uint32_t live_sid(std::uint16_t vid, std::uint16_t pid);
// The list the link holds now (the sources' PDOs as a card compares them), seen through cable class `cls`.
report_card::ListTag live_list(std::uint8_t cls);
// True when the charger the link holds (a decoded identity) lists other PDOs than its card's last list of cable class `cls`; `w` then says how.
// The charger test's START and the PD Spec tool's START both warn on it.
bool live_list_changed(std::uint8_t cls, report_card::ListWarn& w);
// START's VID read on a PD source whose VID is not decoded yet (Discover Identity, Source_Capabilities_Extended), shared by the charger
// test and the PD Spec tool: Skip (no caps, the VID known, or nothing to ask), Refused (the re-read engine said no), Started.
enum class VidRead : std::uint8_t { Skip, Refused, Started };
VidRead vid_read_start();
// The read is still under way and inside its kVidReadMs bound (elapsed_ms since vid_read_start).
inline constexpr std::uint32_t kVidReadMs = 4000;
bool vid_read_busy(std::uint32_t elapsed_ms);

// The charger test, resident half: the runner, the options, the wizard stage and cursor, the journal, the Ra guard, the
// identity a run presents and the results of the last run. It lives in Ui for as long as the K2 runs, so a run keeps going
// (poll() every tick) and its results stay viewable while the page is not on screen. The painted half is ChargerTestPage,
// which only exists while the page is visible and registers with the session for its repaint hooks (on_stage and so on).
// Painting never touches the runner: the page reads it between measurements, the session never draws.
#ifdef __arm__
class ChargerTestSession final {
    friend class charger_test::Runner;
#else
class ChargerTestSession final : private charger_test::Env {
#endif
public:
    static void debug_vbus_glitch();   // debug: the run's next VBUS sample reads 0 mV once (k2_remote debug vbus-glitch)
    // Wizard step 1 is Algorithms on the wire (the Tests step: the presets, "Custom..." and "Last results"), step 2 Cable, step 3 Review.
    // OK on a preset or on a cable PICKS AND ADVANCES: there is no "Next" row. The cursor row of every list is the list's own row.
    // Custom = the per-family list behind "Custom..." (its last row, "Done", advances to Cable); Group = one family's algorithms,
    // opened by a long OK on a family. Both belong to step 1: they are no steps.
    // Cable = the one identity choice of the wizard: Off, the built-in chips, the saved clones (the list Tools -> Spoof shares,
    // ctx.cables). Picking only selects; nothing is armed until START.
    // Identity and Ask are retired (the identity list and the START dialog merged into Cable): they are never entered and
    // only keep their numbers, which the remote protocol, the web client and the tools use.
    // Refuse = the "Cable connected" WARNING (the stage keeps its wire number): the Ra guard read a cable on the plug, so a spoof
    // may not reach the charger. Rows: 0 Start anyway (the identity runs armed, the guard's reading goes to the journal),
    // 1 Start, skip spoof (this run without the identity; the stored pick stays). BACK returns to Review.
    // Waiting = START's wait for the charger after the Rd went on (VBUS, then the caps): driven by poll(), never blocks;
    // BACK or OK cancels it.
    enum class Stage : uint8_t { Algorithms, Group, Cable, Identity, Review, Running, Results, Steps, Detail, Resume, Changes, Ask, Refuse, Waiting, Custom, ListWarn };   // ListWarn: START's last stage, after the caps are in (the charger lists other PDOs than its card's last run)
    using Proposal = std::array<uint32_t, pd::kMaxPdos + 24>;
    explicit ChargerTestSession(UiContext& c) : ctx_(c), runner_(*this) {
#ifndef __arm__
        card_name_[0] = '\0';
        mfr_[0] = '\0';
        run_cable_name_[0] = '\0';
#endif
    }
    void enter();                  // the page is (re)entered: the wizard starts at Algorithms, or at Resume for a journaled run
    // The page's paint writes every content pixel (Ui::page_opaque): only the Algorithms list (rows from kBodyY, the empty
    // tail slots wiped, bar and footer whole) is proven so (tests/test_ui_capture.cpp walk). `entering` = enter() runs
    // before the paint, so the stage it paints is the one enter() picks, not the one held now.
    bool paints_opaque(bool entering) const { return entering ? !resume_pending_ : stage_ == Stage::Algorithms; }
    void leave();                  // the page is left: a run that is not a resume's Rd is stopped (= cancel())
    void poll(uint32_t);
    void pass(uint32_t now);       // between the UI ticks: the START's journal, a pump a pass, and the Runner
    // Load an interrupted run from the journal; true = open the page in Resume. `cancel` = BACK was held at power-up: the
    // run is dropped. A run that was started on a charger-powered K2 resumes by itself once VBUS is steady (poll()).
    bool boot_restore(bool cancel = false);
    void cancel();
    [[gnu::noinline]] bool busy() const { return runner_.busy(); }   // 31 callers: one copy, not 31
    bool vendor_window() const { return runner_.vendor_window(); }
    // The remote START (Cmd::ChargerTest [4, flags]): the device's own START, the second OK on Review included. It goes to
    // Review (the "All tests" preset first when asked), opens the confirm window through the first press's path (its preview
    // refusals come back at once), and poll() confirms it through the second press's path once the Ra guard's window is full
    // and the window still describes this proposal: the guard, the identity, the Rd, the wait and the final preflight are the
    // device's. Anything that drops a device confirmation (a key, a changed proposal, the window's end) drops this one too.
    struct RemoteStart {
        enum class Result : uint8_t { Accepted, Refused, Busy };
        Result result = Result::Accepted;
        charger_test::Reason reason = charger_test::Reason::None;   // Refused: why (the preflight's reason, as the footer words it)
        uint16_t refusal_mv = 0;                                    // ... and the VBUS it read
    };
    // A run, the wait, a resume or a remote START already holds the session: a START now is Busy and changes nothing.
    bool list_warning() const { return stage_ == Stage::ListWarn; }
    bool start_held() const { return runner_.busy() || stage_ == Stage::Waiting || stage_ == Stage::ListWarn || vid_read_ == 1 || resume_pending_ || remote_confirm_; }
    RemoteStart remote_start(bool all_tests);   // a START that finds the list warning up goes past it (the remote's confirmation of the warning)
    // The device's own stop (BACK on the page, the remote CANCEL), in BACK's order: what it did. The values are the remote's
    // kCtStop* bytes.
    enum class Stopped : uint8_t { Nothing, Run, Wait, Confirmation, Refusal, Resume };
    Stopped stop();
    // PD Stress borrows the deep-sweep point buffer for its record (Runner::claim_sweep_record): empty while a test runs.
    std::span<int16_t> claim_record() { return runner_.claim_sweep_record(); }
    std::span<uint8_t> claim_store() { return runner_.claim_sweep_store(); }   // PD Spec: the record and the rows (ctsweep::Store)
    const charger_test::Runner& results() const { return runner_; }
    uint32_t selection_mask() const { return options_.selected; }
    unsigned scp_sweep_points() const;   // the SCP sweep's points before the adapter's limits are read (4.5 V to the fixed rows' 11 V)
    bool scp_sweep_on() const { return options_.scp_sweep; }
    // The SCP deep sweep runs at Deep only (user 2026-12-19): on below Deep is refused (false), off always goes.
    bool set_scp_sweep(bool on) {
        if (on && options_.level != charger_test::Level::Deep) return false;
        options_.scp_sweep = on;
        return true;
    }
    charger_test::Level level() const { return options_.level; }
    // Settings > Sweep step: the deep sweeps' step. The draft keeps it (no other row changes it); the sweep rows' point counts follow it.
    ctsweep::Depth sweep_depth() const { return options_.sweep_depth; }
    void set_sweep_depth(ctsweep::Depth d) { options_.sweep_depth = d; invalidate_confirmation(); }
    void set_level(charger_test::Level l, bool remote = false);   // with_level: the level and both deep sweeps; a START armed on the old plan is disarmed
    // Settings > Huawei/Samsung tests changed (or first read): the draft drops FCP, SCP and AFC, or takes them back when it was the default.
    void sync_legacy();
    // The options a plan is made from: the draft, plus the hidden units an explicit unit list names (remote runs still reach them).
    charger_test::Options plan_options() const;
    charger_test::Options journal_options() const { auto o = options_; o.selected |= run_extra_; return o; }   // the header names what the run was planned with
    // The SVOOC ceiling stage (opt-in, Cmd::ChargerSvoocCap): Off, On (the far-sink check stays) or UsbA (waived: a legacy A port).
    svooc_ceiling::Mode svooc_cap() const { return options_.svooc_cap; }
    void set_svooc_cap(svooc_ceiling::Mode m) { options_.svooc_cap = m; }
    // The unit order of the next run (Cmd::ChargerUnits); empty = the default order. False for an unknown or repeated unit.
    bool set_units(std::span<const uint8_t> units);
    // The identity the next START presents (Cmd::ChargerCable); false for a malformed choice or a clone not in the library.
    // The Cable step's cursor follows it. Nothing is armed until a START.
    bool set_cable_choice(ctcable::Choice c);
    ctcable::Info cable_info() const;
    Stage stage() const { return stage_; }
    bool reattach_planned() const { return reattach_plan_; }
    uint8_t reattach_state() const { return reattach_; }
    bool confirm_reattach() const { return confirm_reattach_; }
    uint8_t run_guard() const { return run_guard_; }
    int cursor() const { return selection_; }
    int listed_step(int row) const { return step_index(row); }   // the test seam: the plan index a Steps row shows (-1: none)
    void invalidate_confirmation();
    void emit_end(uint32_t now);   // run event for a run that just ended (live debug stream)
    void bind_view(ChargerTestPage* v) { view_ = v; }   // the painted half registers itself while it exists
    // What the screens show, as data (Cmd::ChargerTest req [3]): the wizard stage and cursor, the START confirmation and the
    // Waiting / Running clocks, the Review preview, the resume and guard state, and the footer's words. The session half is
    // read from RAM, the preview is refreshed here (not by the page tick, so it is live with no page on screen), and the page
    // adds `rows` and `message` while it exists (on_screen). Reads only: nothing is armed, started or moved.
    struct View {
        uint8_t stage = 0, cursor = 0, rows = 0;
        bool on_screen = false, confirming = false, confirm_reattach = false, self_supplied = false, resume_pending = false,
             auto_resume = false, gate_ready = false, resume_held = false, behind_cable = false, resume_rd = false,
             wait_paused = false, wait_retry = false, armed_is_pick = false, rmdo_valid = false, cable_armed = false,
             legacy_shown = false;
        uint32_t confirm_left_ms = 0, wait_elapsed_ms = 0, wait_total_ms = 0, run_elapsed_s = 0;
        uint16_t card_no = 0, delta_runs = 0;
        uint8_t delta_n = 0;
        charger_test::Summary preview;
        unsigned pps_points = 0, avs_points = 0;
        uint8_t topology = 0, run_guard = 0, rmdo = 0;
        char message[28] = {};    // the footer's words (kFooterCells = 27 at most), NUL terminated
        uint8_t message_len = 0;
    };
    [[gnu::noinline]] View view();
    const char* steps_label() const { return result_label_; }   // the open Steps page's row label (host tests)
    // The give-up clock's whole length: the first attempt of a wait with a charger attached (Rp seen) is longer.
    static uint32_t wait_total_ms();
    // The Review preview over the live reading; the page tick and view() share it (stages up to Review, and Custom).
    void update_summary(const charger_test::Input& in);
    void update_preset_counts(const charger_test::Input& in);
private:
    friend class ChargerTestPage;
    // [[gnu::noinline]] on the big one-call-site helpers: -Os inlines each into update() / on_event() / poll(), whose
    // frames then add up to several KB of stack (tools/stack_depth.py); a call keeps them apart.
    [[gnu::noinline]] bool start_begin();   // START with no sink inline and VBUS down: present Rd and enter Waiting; false = no wait needed
    void wait_step(uint32_t now);     // one tick of Waiting: wait_tick(), then wait_done() when it is over
    pd::VbusWait::State wait_tick(uint32_t now);   // attach scan, VBUS / caps judgement, the one Rd re-present (Waiting and the resume's Rd)
    [[gnu::noinline]] bool present_rd(uint32_t now);   // e-marker scan on a dead line, Rd on, a fresh VbusWait: START's and the resume's common part
    void wait_done(uint32_t now);     // the wait is over (charger up, or given up): the preflight, then the run starts by itself
    void wait_abort();                // BACK / OK / leaving the page: Rd released, back to Review
    // One Runner tick (runner_.poll with the Input it reads). Kept out of poll(): inlined there with its Input copy, the Runner's
    // own frame pushed poll() to 1056 B in the K2_PDSTRESS=1 build (over FRAME_MAX).
    [[gnu::noinline]] void runner_tick(uint32_t now, int32_t fast_mv = -1);
    [[gnu::noinline]] void after_runner(uint32_t now, charger_test::State before);
    [[gnu::noinline]] void take_epr_list();   // the run entered EPR or heard its list: list_ becomes the whole EPR list (report_card::take_epr)
    bool request_pending() const;     // the sink engine is still settling the start's own Request
    void ok_event();               // a short OK on the current stage (split from on_event: its frame sits under share_card on the stack's worst path)
    void open_confirmation();      // the first START press: the preview and the confirm window; nothing is touched
    void confirmed_start();        // the second START press: the Ra guard for an identity, then apply_cable() and press_start()
    [[gnu::noinline]] void press_start();            // after the identity is settled: Rd and the wait as the last stage, then launch()
    void launch();                 // the preflight on the final reading, then the list check (ListWarn), then begin_run() (or start_failed)
    [[gnu::noinline]] bool list_changed();           // the offered list differs from the charger's (stable id) last list of this cable class (warn_ filled)
    uint8_t provisional_cls() const;                 // the cable class the card will most likely carry (the final one is known at the save)
    void list_abort();             // BACK / Cancel / leaving the page on ListWarn: the Rd goes back, Review, nothing started
    bool vid_wait();               // launch() reads the charger's ID (VID) before the list check and the run when none is decoded yet
    // `rd`: the START took the Rd (release_run); false on the first press, which takes nothing.
    void start_failed(const char* why, bool rd);     // passive again on Review, the reason on the footer
    void start_failed(charger_test::Reason, const char* busy, int vbus_mv, bool rd = true);   // refused START: log line + recorded reason + footer words
    bool confirm_live() const;     // the confirm window is open, unexpired and still describes this proposal
    [[gnu::noinline]] void begin_run();              // the run itself
    [[gnu::noinline]] bool apply_cable(ctcable::Choice);   // arm the identity and turn the Ra mode on; false = refused (message set)
    void release_run(bool rd = true);   // Rd (when a run or START had it), Ra mode and a dialog-armed spoof back to passive
    void guard_sample(uint32_t now);                 // one CC reading into the Ra guard's peak window
    raguard::Topology guard_topology(uint32_t now, bool log = true);  // what the lines say about the charger (cable / direct), judged now
    void fill_cable_names();            // the saved names of the rows the Cable list shows (never loaded while painting)
    void set_stage(Stage, int selection = 0);
    void message(const char*);
    int step_index(int row) const;
    charger_test::Algorithm algorithm_at(int row) const;
    Proposal proposal(const charger_test::Input&) const;
    charger_test::Input input(uint32_t) const;
    pd::CableLimits physical_cable() const;   // the driver's reading, else what this run read earlier
    pd::Err request_pd(pd::Choice) K2_CT_ENV_OVERRIDE;
    fc::Fail request_fc(fc::Proto, int, bool, int) K2_CT_ENV_OVERRIDE;
    fc::Fail join_fc(fc::Proto, int, int) K2_CT_ENV_OVERRIDE;
    bool fc_bias(bool) K2_CT_ENV_OVERRIDE;
    void fc_keep(bool) K2_CT_ENV_OVERRIDE;
    void release(bool) K2_CT_ENV_OVERRIDE;
    bool port_off() K2_CT_ENV_OVERRIDE;          // `pd detach` for the run's own failed release
    uint8_t ceiling_start() K2_CT_ENV_OVERRIDE;   // svooc_trig::start with the Probe profile; 0 = running, else svooc::Refusal
    void ceiling_stop() K2_CT_ENV_OVERRIDE;
    void hold_begin(const charger_test::Step&, uint32_t post_ms) K2_CT_ENV_OVERRIDE;   // a PD hold starts: freeze the row's capture post_ms on, for the web
    void legacy_only(bool) K2_CT_ENV_OVERRIDE;
    void pd_rescan() K2_CT_ENV_OVERRIDE;
    void detach() K2_CT_ENV_OVERRIDE;
    void attach(charger_test::Mode) K2_CT_ENV_OVERRIDE;
    void keep_attach() K2_CT_ENV_OVERRIDE;
    void identity(bool) K2_CT_ENV_OVERRIDE;      // Ra mode + spoof on for the Pd-mode units, off for the Legacy ones (only while detached)
    void drop_identity();              // Ra, forced scan line and spoof off; run_cable_ stays for the card header
    void one_wire_step(uint32_t now);  // pattern ra-on-the-cable-cc: the identity off for the run once the driver names a one-wire cable
    bool one_wire() const;             // this run found a one-wire cable (run_guard_ = report_card::kCableGuardOneWire)
    charger_test::CableSkip cable_identity(charger_test::CableId) K2_CT_ENV_OVERRIDE;   // the cable check's identity for the next attach (run_cable_ untouched)
    bool run_identity_on() K2_CT_ENV_OVERRIDE;
    void hold(charger_test::Mode) K2_CT_ENV_OVERRIDE;
    bool probe_identity(bool) K2_CT_ENV_OVERRIDE;
    pd::Err epr_info_ask() K2_CT_ENV_OVERRIDE;
    pd::Err ask_caps() K2_CT_ENV_OVERRIDE;       // the cable-gated list's Get_Source_Cap (Input::cable_read)
    bool cable_read() const;           // the source read the presented cable identity on this attach
    void record(const charger_test::Step&) K2_CT_ENV_OVERRIDE;
    void amend(const charger_test::Step&) K2_CT_ENV_OVERRIDE;   // a row's reason changed after it ended (a fold marks its APDO's fixed rows)
    void log_row_gap(size_t idx, uint32_t now);   // the row's `[CT] gap` line: loop / ui gaps, paint cost, blocked-paint window
    void replan(unsigned follow, unsigned withdrawn, unsigned back) K2_CT_ENV_OVERRIDE;   // [TEST] re-plan: a mid-run re-announce was re-planned per row
    void plan_changed() K2_CT_ENV_OVERRIDE;
    bool journal_ready() K2_CT_ENV_OVERRIDE;     // no replan's section files are still to be written (an above-5 V request waits for it)
    void journal_waited(uint32_t) K2_CT_ENV_OVERRIDE;   // [CJRN] wait-for-replan ms=
    void closing(charger_test::Reason) K2_CT_ENV_OVERRIDE;   // the run ends for good: the journal is closed before the rows are skipped
    void note_transition(const charger_test::Step&);   // transition capture: trigger + keep on a failed step
    void phase(charger_test::Phase, size_t) K2_CT_ENV_OVERRIDE;
    void sync_deep();
    void attempt(size_t, uint8_t) K2_CT_ENV_OVERRIDE;
    void resume_run(uint32_t now);
    // A resume on a K2 that is not self-supplied has no Rd on the line: a USB-C source never turns VBUS on, so the gate below
    // would never open. This presents it the way START does (identity after the Ra guard, e-marker scan, Rd) and carries the wait.
    [[gnu::noinline]] void resume_rd_step(uint32_t now);
    void resume_rd_drop();             // BACK: the Rd (and the identity it came with) goes back, nothing is presented again
    resumetext::In resume_words(uint32_t now) const;   // what the Resume stage says (k2/chargertest/resume_text.hpp)
    bool arm_cable(ctcable::Choice, bool in_run = false);   // apply_cable without the release_run() before it; in_run: the run re-arms its own identity
    [[gnu::noinline]] bool reapply_cable();   // restore the journaled Ra / spoof identity before a resumed run asks the charger anything
    bool boot_load(bool cancel);              // boot_restore's journal half (the replay into the Runner and the page)
    [[gnu::noinline]] void boot_arm_cable();  // a self-powered boot with an identity wanted: spoof + Ra on before the source's attach completes
    void abandon_run();
    void capture_identity();   // charger fingerprint, VID/PID and rated power, taken while the source caps are live
    void save_card();          // report card of a Done run; delta against the charger's earlier card
    [[gnu::noinline]] void save_card_store(std::span<const uint8_t> blk, bool first = false);   // first: capture the provenance record (a retry reuses it)   // save_card's tail: the previous card, the write (with the Deep block) and the delta, on its own frame
    void claim_step(uint32_t now);
    void decide_reattach();
    void journal_pump(uint32_t now);        // one file at most per call; there is no drain
    void pump_journal();                    // hw::pump
    void arm_step(uint32_t now);
    void arm_abort();
    const result_layout::CompactRow* picked() const;   // result_row_ while the Steps page lists a protocol or fact row, else nullptr
    const result_layout::LinePick* picked_line() const;   // result_line_ while it lists a PD line or a folded row, else nullptr
    bool shows(size_t index) const;   // the Steps page lists plan step `index`
    void reattach_begin(uint32_t now);
    void reattach_step(uint32_t now);
    void reattach_drop();
    void set_ident(pd::IdOut out, std::span<const uint32_t> vdos = {});
    static constexpr uint8_t kPrepMaxSteps = 40;
    static constexpr uint32_t kPrepNoteMs = 4000;

    // --- Hot 1-byte flags/enums in offset 4..31 (16-bit Thumb ldrb/strb after 4 B vptr) ---
    Stage stage_ K2_BSS_INIT(Stage::Algorithms);   // 0
    bool confirming_ K2_BSS_INIT(false);
    uint8_t arm_ K2_BSS_INIT(0);
    bool arm_slow_ K2_BSS_INIT(false);               // the last journal pump took over kArmSlowMs: a step per tick, not per pass
    uint8_t vid_read_ K2_BSS_INIT(0);                // the ID read before START's list check and run: 0 not asked, 1 reading, 2 done (start_begin clears it)
    raguard::Topology topology_ K2_BSS_INIT(raguard::Topology::Unknown);   // 0
    uint8_t reattach_ K2_BSS_INIT(0);
    uint8_t run_guard_ K2_BSS_INIT(0);               // the Ra guard's reading of the run in flight, journal / card encoding (RunMeta::guard)
    bool journal_active_ K2_BSS_INIT(false), resume_pending_ K2_BSS_INIT(false);
    bool journal_closed_ K2_BSS_INIT(false);         // closing() already wrote this run's Finish (poll() need not write it again)
    bool self_run_ K2_BSS_INIT(false);               // the charger under test powers this K2 (a key-mode boot): the run keeps VBUS up, its card says so
    bool auto_resume_ K2_BSS_INIT(false);            // the journaled run was unattended (charger-powered K2): resume without the OK press
    bool resume_rd_ K2_BSS_INIT(false);              // the resume presented the Rd (host-powered K2): wait_ carries the wait for the charger
    bool resume_hold_ K2_BSS_INIT(false);            // BACK, or the identity could not be armed: no Rd is presented until OK asks again
    bool resume_refused_ K2_BSS_INIT(false);         // the Ra guard says the charger is behind a cable: the journaled identity cannot be armed
    bool dialog_spoof_ K2_BSS_INIT(false);           // the run presents the spoof (release_run lets go of it)
    bool spoof_user_ K2_BSS_INIT(false);             // ... but the user had armed that very identity in Tools first: release_run leaves it armed
    bool dialog_ra_ K2_BSS_INIT(false);              // the dialog turned the Ra mode on (release_run turns it off)
    bool cc_armed_ K2_BSS_INIT(false);               // the armed identity is a cable check read's, not the run's choice
    bool list_old_ K2_BSS_INIT(false);               // the held offers were heard with another identity than the run's next attach
    bool list_ok_ K2_BSS_INIT(false);                // "Start anyway" on the list warning (OK, or a remote START while it shows): launch() skips the check once
    bool guard_bypass_ K2_BSS_INIT(false);           // "Start anyway": the guard's reading is recorded, the spoof runs regardless
    bool skip_spoof_run_ K2_BSS_INIT(false);         // "Start, skip spoof" on the Refuse stage: this run carries no identity, the stored pick stays
    bool refuse_pulse_ K2_BSS_INIT(false);           // the Refuse stage is up for a pulsing USB-A port, not a cable the lines showed (its words)
    bool confirm_reattach_ K2_BSS_INIT(false);
    bool reattach_plan_ K2_BSS_INIT(false);
    bool remote_confirm_ K2_BSS_INIT(false);         // a remote START's confirm window: poll() confirms it once the Ra guard's window is full
    bool claim_asked_ K2_BSS_INIT(false);            // the claim wait started its probe (Get_Source_Cap_Extended and the rest of the quick probe)
    K2_BSS_OBJ(ctcable::Choice, run_cable_);          // the identity of the current / last run

    // --- Hot 32-bit pointers/scalars in offset 32..124 (16-bit Thumb ldr/str) ---
    UiContext& ctx_;
    ChargerTestPage* view_ K2_BSS_INIT(nullptr);     // the painted half while it exists
    const char* fc_words_ K2_BSS_INIT(nullptr);      // the footer words of the handshake the last start() opened (null: that protocol has none)
    ctcable::Facts run_facts_ K2_BSS_ZERO;           // its VID / PID / limits, for the report card
    // --- Remaining compact scalars & flags ---
    uint16_t card_no_ K2_BSS_INIT(0), delta_runs_ K2_BSS_INIT(0);   // saved card number (0 = none), runs before this one
    uint32_t att_req0_ K2_BSS_INIT(0);               // emk_spoof::requests() at the last unit attach (0 at START: since the arm)
    int selection_ K2_BSS_INIT(0), family_ K2_BSS_INIT(0), result_family_ = -1;
    uint32_t run_t0_ K2_BSS_INIT(0);                 // when the run entered Running (the m:ss on screen)
    uint32_t wait_t0_ K2_BSS_INIT(0);                // when the press began the wait (the elapsed time on screen and in the log)
    uint32_t confirm_until_ K2_BSS_INIT(0);
    uint32_t arm_t0_ K2_BSS_INIT(0);
    uint32_t run_ms_ K2_BSS_INIT(0);                 // the last Runner poll, on a tick or between two
    uint32_t jr_wait_ms_ K2_BSS_INIT(0);             // when the pending records began to wait for a quiet link (0 = nothing waiting)
    uint32_t preset_key_ K2_BSS_INIT(0);
    size_t delta_n_ K2_BSS_INIT(0);
    uint32_t run_extra_ K2_BSS_INIT(0);              // hidden-unit algorithm bits the run in flight was planned with (not in the draft; the journal header keeps them)
    uint32_t guard_t_ K2_BSS_INIT(0);                // when the last sample went into guard_
    uint32_t reattach_t0_ K2_BSS_INIT(0);
    uint32_t vid_t0_ K2_BSS_ZERO;
    // START's own attach (Input::start_ms): when its 5 V contract stood at the end of the wait (0 = none, or VBUS left 5 V since), the session and
    // resets and the list it had then, the cable reads before it. start_new_ = the wait began with no list in hand, or behind a Rd-off gap.
    uint32_t start_t0_ K2_BSS_ZERO, start_link_ K2_BSS_ZERO, start_sig_ K2_BSS_ZERO, start_req0_ K2_BSS_ZERO; bool start_new_ K2_BSS_INIT(false);
    uint32_t safe5_t0_ K2_BSS_ZERO;                 // VBUS inside vSafe5V since then, watched over the ID read (0 = no): Input::safe5_ms
    uint32_t resume_judged_ K2_BSS_INIT(0);          // when the guard last judged (and logged) for the resume
    uint32_t prep_note_until_ K2_BSS_INIT(0);

    uint16_t card_retry_blk_ K2_BSS_INIT(0);
    mutable uint16_t seen_cable_mv_ K2_BSS_INIT(0);
    mutable uint16_t seen_cable_ma_ K2_BSS_INIT(0);
    mutable uint16_t seen_cable_fixed_ma_ K2_BSS_INIT(0);
    mutable uint16_t seen_cable_over5_ma_ K2_BSS_INIT(0);
    bool entering_ K2_BSS_INIT(false);               // enter() is switching the stage: nothing of this page is on screen yet
    bool epr_differs_ K2_BSS_INIT(false);            // this run's EPR list did not match its start list (logged once, list_ kept SPR)
    bool epr_info_done_ K2_BSS_INIT(false);          // this run's SPR-mode EPR list (EPR_Get_Source_Cap answer) was judged (once)
    bool legacy_hidden_seen_ K2_BSS_INIT(false);     // what sync_legacy() last applied to the draft (the draft starts as shown)
    bool remote_level_ K2_BSS_INIT(false);           // remote Cmd::ChargerLevel override: serves one run, then restores uiprefs::stored().ct_level
    bool ra_live_ K2_BSS_INIT(false);                // the Ra mode just detached a live source: present_rd holds the Rd off for the gap
    bool card_off_ K2_BSS_INIT(false);               // the run's card was not saved: card storage is off (k2::fs::rings_ready)
    bool card_retry_ K2_BSS_INIT(false);             // save found scratch held: poll() retries with card_ and share buffer
    bool prep_ K2_BSS_INIT(false);
    uint8_t prep_steps_ K2_BSS_INIT(0);
    mutable bool seen_cable_ K2_BSS_INIT(false);
    bool one_wire_warned_ K2_BSS_INIT(false);        // one_wire_step's self-powered warning is logged (once per run)
    bool capture_kept_ K2_BSS_INIT(false);           // the frozen transition capture already belongs to a failed row
    bool reattach_ask_ K2_BSS_INIT(false);           // the run's static conditions hold: the source's claim decides the blink (arm_ 4)
    std::array<uint8_t, 4> preset_n_ K2_BSS_ZERO;

    // --- Medium session structs & buffers (all < 2400 B) ---
    charger_test::Options options_;
    charger_test::Summary summary_;
    uint32_t summary_ms_ = 0;   // when the page refreshed it
    StrBuf<32> message_;
    K2_BSS_OBJ(report_card::ListWarn, warn_);         // ListWarn: the last list's and the offered one's difference (12 B; the texts are built when painted)
    pd::StartWait wait_;                             // Waiting: the VBUS / caps judgement, the attach scan pace and the one retry
    waitplus::PlusWatch plus_watch_;                 // paces the [WAKE] lines while + is held in Waiting (and 2 s after)
    pd::RdGap wait_gap_;                             // the Rd-off between the two attempts (and the warm START's detach gap)
    charger_journal::ResumeGate gate_;
    K2_BSS_OBJ(charger_journal::RunMeta, arm_meta_);
    K2_BSS_OBJ(ctcable::Choice, resume_cable_);       // the journaled identity of that run, re-armed by reapply_cable()
    K2_BSS_OBJ(result_layout::CompactRow, result_row_);
    K2_BSS_OBJ(result_layout::LinePick, result_line_);
    char result_label_[10] K2_BSS_ZERO;
    char card_name_[24];                             // saved card name of this run, the Results heading
    char mfr_[13];                                   // Manufacturer_Info name from the source probe, only used to name the card
    char run_cable_name_[ctcable::kNameLen];
    std::array<uint8_t, report_card::kSideIdent> ident_;
    K2_BSS_OBJ(report_card::Identity, card_id_);
#ifdef __arm__
    union { report_card::ListTag list_; };           // all-zero default state (.bss already zeroed)
    union { raguard::PeakWindow guard_; };           // all-zero default state (.bss already zeroed)
#else
    report_card::ListTag list_ K2_BSS_ZERO;          // the list this run saw (card_id_.list points at it for the save); cls filled from the cable at the save
    raguard::PeakWindow guard_;                      // CC peaks over the last ~0.8 s while Cable / Review is open (a PLUS press sags CC2)
#endif
    using Deltas = std::array<report_card::DeltaLine, 8>;
    K2_BSS_OBJ(Deltas, delta_);
    Proposal confirm_proposal_;
#ifdef __arm__
    union { report_card::Card card_; };              // overwritten by card_ = Card{} in save_card() before any read
#else
    report_card::Card card_ K2_BSS_ZERO;             // the run's card while save_card builds and stores it; a member, not a stack copy (the save path is stack-gated, tools/stack_depth.py)
#endif

    // --- Largest member last so every session scalar/buffer above stays within Thumb-2 #imm12 (<4096 B) ---
    charger_test::Runner runner_;
};

struct PaintSlice;   // ui_charger_test.cpp: one update's share of the page budget
// What Running's window line and ladder judge against (ui_charger_test.cpp window_of), latched on the hero's beat with the runner
// state it was judged in. judge: the reading may be judged against it.
struct RunWindow {
    int target = 0;
    charger_test::PassBand b{};
    bool offsets = false, judge = false, moving = false;
    uint8_t state = 0;
};
// The charger test, painted half: built when the page comes on screen, destroyed when it leaves. Everything here is a repaint
// cache or the layout of the stored run; the state lives in the ChargerTestSession it reads through the references below.
// (The shared UI kit, docs/ui/UI_DESIGN.md "Charger test": one painter per stage, each in its own small frame.)
// RowList stages (Tests, Custom, Group, Cable, Steps, Warning, Resume, Changes) are described by row_fn(); the dense stages
// (Review, Waiting, Running, Results, Detail) lay their static part out once (laid_) and then repaint only what changed.
class ChargerTestPage final : public PageBase {
public:
    using Stage = ChargerTestSession::Stage;
    using Proposal = ChargerTestSession::Proposal;
    ChargerTestPage(UiContext& c, ChargerTestSession& s);
    ~ChargerTestPage() { s_.bind_view(nullptr); }
    unsigned bar_rescales() const { return bar_.rescales(); }   // host tests
    const kit::BarModel &bar_model() const { return bar_.model(); }
    void enter() override { s_.enter(); }
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void invalidate_for_capture() override;
    kit::OppRailSpec opp_rail() const override;
    void leave() override { s_.leave(); }
    // Repaint hooks the session calls while this page is alive.
    void on_stage(bool entering);          // the stage changed: wipe the body (not while entering), drop the caches
    void on_message() { foot_.invalidate(); foot_sig_ = 0; }
    void announce(const char* words);      // a handshake window is about to open: the Step row names it, painted now (Running only)
    void on_confirmation_dropped();        // the confirm window ended: the footer and START cell show it again
    void on_cable_changed();               // the Cable choice moved from outside: repaint it
    ListState list_state() const;
    void describe(ChargerTestSession::View& v);   // the page's half of the view: the list's row count and the footer's words
    // The paint budget of a Running update (every 100 ms) while a step is in flight (Runner::quiet()). Pixels are the measure:
    // the panel streams ~2.13 us per pixel plus ~15 us per window, and lcd.cpp services USB, FUSB302 and the UFCS handshake
    // once 1 ms has passed since the last round (lcd::kServiceUs, elapsed time) inside a stream. The items (strip, clock, Step row,
    // phase line, hero, window line, window bar) share kFlightPx (~20 ms). The cells row paints alone on a tick where nothing else did, up to kFlightRowPx (the verdict grid's tallest row, a
    // 208 x 42 px Results row, plus the strike-throughs of its Skip cells, kit::kStrikeRowMaxPx, plus a Running cell's outline,
    // kit::kMarkRowMaxPx, ~21 ms: Running's 208 x 26 px rows stay well inside it). Between steps there is no cap.
    static constexpr int kFlightPx = 9200;
    static constexpr int kFlightRowPx = 208 * 42 + kit::kStrikeRowMaxPx + kit::kMarkRowMaxPx;
    // The one tick that may paint more: the start of a row whose engine times its own handshake. The session (not the update)
    // paints the Step row naming the window (run_layout.hpp kValueW x 16), kAnnouncePx, before the engine starts; the screen is
    // still for the next >= 1 s anyway (Runner::paint_blocked). Counted against nothing else.
    static constexpr int kAnnouncePx = 136 * 16;
    static constexpr int kHeroPx = 5000;         // the 4-digit 48 px readout (4 x 24 x 48) plus its unit
    static constexpr int kHeroTailPx = 3 * 12 * 24;   // Running's mV tail: up to 3 font-24 cells (kit::HeroTail: "43V")
    static constexpr uint32_t kHeroMs = 500;     // the hero and the window line repaint at most this often in flight (2 Hz)
private:
    ChargerTestSession& s_;
    // Session operations a press or a painter asks for.
    charger_test::Input input(uint32_t now) const { return s_.input(now); }
    Proposal proposal(const charger_test::Input& in) const { return s_.proposal(in); }
    void set_stage(Stage s, int selection = 0) { s_.set_stage(s, selection); }
    void cancel() { s_.cancel(); }
    void wait_abort() { s_.wait_abort(); }
    void open_confirmation() { s_.open_confirmation(); }
    void confirmed_start() { s_.confirmed_start(); }
    bool confirm_live() const { return s_.confirm_live(); }
    void fill_cable_names() { s_.fill_cable_names(); }
    void invalidate_confirmation() { s_.invalidate_confirmation(); }
    void resume_run(uint32_t now) { s_.resume_run(now); }
    resumetext::In resume_words(uint32_t now) const { return s_.resume_words(now); }
    void abandon_run() { s_.abandon_run(); }
    charger_test::Algorithm algorithm_at(int row) const { return s_.algorithm_at(row); }
    int step_index(int row) const { return s_.step_index(row); }
    void share_card();
    void ok_event();
    void sync_proposal(uint32_t now);              // drop a stale confirm window, refresh the Review summary
    static void row_fn(void*, int, bool, kit::RowSpec&);        // the RowList stages
    static void result_row_fn(void*, int, kit::ResultRowSpec&); // the Running / Results grid
    void bar();                                     // top bar: the wizard progress or the plain title
    bool foot(FooterTone, std::string_view);        // the footer through the page's one cache
    [[gnu::noinline]] FooterTone footer_line(StrBuf<32> &);   // the stage's footer text; returns its tone
    [[gnu::noinline]] void paint_list();            // RowList stages: bind once, then selection and rows
    [[gnu::noinline]] void paint_review();
    [[gnu::noinline]] bool review_kv(int i, const char *key, std::string_view v, uint16_t color);
    [[gnu::noinline]] void paint_warning();
    [[gnu::noinline]] void paint_waiting(uint32_t now);
    [[gnu::noinline]] void paint_running(uint32_t now);
    [[gnu::noinline]] void paint_results();
    [[gnu::noinline]] void paint_resume();
    // Running (run_layout.hpp): the keys, the rules, the window bar and the cells grid, every item dirty.
    [[gnu::noinline]] void lay_running();
    // Running's window bar: what it shows for the row in flight (a new scale only when the row changes), and
    // the needle; painted under the budget (kit::WindowBar).
    [[gnu::noinline]] void bar_update(int32_t vbus, bool judged_out);
    // Running's Window and Error rows and the Step row, each on its own caches.
    // false: the budget left a part for the next tick; out: the reading is judged and outside the window
    [[gnu::noinline]] bool paint_window(int32_t vbus, PaintSlice &bg, bool &out);
    [[gnu::noinline]] void paint_step(PaintSlice &bg);
    uint8_t step_text(StrBufBase &out);    // the step under test as the unit row named it, or the stage (handshake, interlude); its kit::OfferKind
    void unit_row(int index, kit::ResultRowSpec &);   // Running's cells: the unit's lines
    void list_row(int, bool, kit::RowSpec&);   // row_fn's body (fills the page's shared text buffers, consumed at once)
    void grid_row(int, kit::ResultRowSpec&);
    [[gnu::noinline]] GridRowArgs grid_args(bool header, bool show_focus, int token, int selection, bool kind_in_cell) const;   // this page's lines and run
    // Build the grid's layout and lines into layout_ / lines_. Results: once per entry of the stage, from the stored run and
    // the frozen facts. Running: the light layout of the plan, only when the runner's revision or step changed (grid_key_).
    [[gnu::noinline]] void build_grid(bool running_grid, bool note_cuts = false);
    int last_row() const;          // the last row the cursor may rest on
    int results_step(int dir) const;   // Results: the row one press of [+] (1) or [-] (-1) moves the cursor to
    int row_count() const;
    [[gnu::noinline]] result_layout::LinePick pick_line(int line) const;   // what a Results PD line opens (all zero: not a PD line)
    int delta_row() const { return static_cast<int>(line_n_); }   // the Changes pseudo-row, when there is one
    void build_results();      // chips layout of the stored run (k2/chargertest/result_layout.hpp), wrapped into display lines
    // The summary line of Results: the best passing mode per protocol family of the stored run ("PD 20V 3A  QC3 12V").
    void compose_best();
    // Member order is flash: the small state first, where a load or store takes 2 bytes, the grid's arrays last.
    // Running's display model (step_key_, hero_*, level_ms_, window_*): what the hero, the window line and the bar show, taken on the
    // hero's beat. invalidate() keeps it (a whole render, a screenshot, repaints the same reading and judges nothing anew);
    // entering Running drops it.
    // Scalars grouped by access width (u8/bool < 32 B, u16 < 64 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; arrays last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    bool laid_ K2_BSS_INIT(false);         // the stage's static part is on screen
    bool hero_stale_ = true;               // Running: that reading predates the step, phase or level on screen
    uint8_t hdr_first_ K2_BSS_INIT(0), hdr_n_ K2_BSS_INIT(0);   // Steps: the picked row's lines shown as the header (its first line, at most two)
    int16_t clear_y_ = kFooterY;           // progressive stage-transition wipe cursor (< kFooterY = clearing)
    uint16_t hero_color_ K2_BSS_INIT(0);   // the hero's colour on screen, 0 = not drawn
    uint8_t unit_first_ K2_BSS_INIT(0), unit_n_ K2_BSS_INIT(0);  // Running: the unit's lines in the cells grid
    uint16_t sweep_set_ K2_BSS_INIT(0);    // Running: the sweep point the window line last latched on (a new point latches at once)
    size_t line_n_ K2_BSS_INIT(0);
    int results_row_ K2_BSS_INIT(0);       // selected line to restore when BACK leaves the step list
    int unit_line_ K2_BSS_INIT(0);         // Running: the grid line of the unit under test
    int32_t hero_mv_ = -1;                 // Running: the reading the hero shows (the error, the bounds and the needle read it too)
    uint32_t hero_ms_ K2_BSS_INIT(0);      // when the hero last took a reading (Running while quiet: 2 Hz)
    uint32_t hero_sig_ K2_BSS_INIT(0);     // Running: the hero's text signature; 0 = not drawn
    uint32_t foot_sig_ K2_BSS_INIT(0);     // the footer (tone + text) last shown as a toast; 0 = not drawn
    uint32_t grid_key_ K2_BSS_INIT(0);     // Running: the runner revision / step the grid was built for
    uint32_t step_key_ K2_BSS_INIT(0);     // Running: the runner revision / step the model was last reset for
    uint32_t level_ms_ K2_BSS_INIT(0);     // Running: when that step, phase or level came on screen
    uint32_t window_ms_ K2_BSS_INIT(0);    // when the window line last repainted in flight
    uint32_t lad_key_ K2_BSS_INIT(0);
    const char *hs_ K2_BSS_INIT(nullptr);  // Running: the handshake the unit row names (announce), until the window is over
    bool best_none_ K2_BSS_INIT(false);    // no mode passed: best_ is the PD version and "No passing mode", drawn dim
    bool best_warn_ K2_BSS_INIT(false);    // best_ is a handover warning (charger_test::handover_warning), drawn kError
    bool hero_fine_ K2_BSS_INIT(false);    // Running: ... and is shown to the mV (a sweep row)
    uint8_t bar_key_ K2_BSS_INIT(0);       // the top bar drawn for this stage + 1 (0 = not drawn)
    uint8_t run_state_ = 0xFF;             // the runner state the window line was last due for
    bool window_due_ = true;               // latch it again on the next tick whatever the clock (a new step, a new phase)
    bool window_paint_ = true;             // paint the latched line (a relaid stage, a refused paint)
    uint32_t cell_sig_[12] K2_BSS_ZERO;    // dense stages: per-line caches (Waiting lines, Running texts); 0 = not drawn
    StrBuf<32> best_;
    kit::ActionCell action_;               // Review: START / CONFIRM
    // Review's "Last result" row (user 2026-12-15, as PD Spec's); its state is file-scope in ui_charger_test.cpp, outside the
    // page arena (this page is the arena's largest).
    void sync_last();
    bool open_last();
    static void last_row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    kit::ProgressBar prog_;                // Running: steps done of all
    kit::ResultGrid grid_;                 // Running and Results: the verdict grid
    K2_BSS_OBJ(Field, hero_);              // Waiting and Running: the live VBUS digits
    K2_BSS_OBJ(kit::HeroTail, hero_tail_); // Running: the hero's mV tail on screen (sweep rows)
    K2_BSS_OBJ(Elem, foot_);               // footer cache (draw_footer_cached)
    K2_BSS_OBJ(Elem, body_);               // the static part of a dense stage (laid_)
    CableIdentityList::Row row_;           // the Cable list's row being painted (RowSpec points into it)
    StrBuf<40> row_text_;                  // shared row-text buffers: row specs are consumed at once (docs/ui/UI_DESIGN.md)
    StrBuf<16> row_tail_;
    StrBuf<48> row_note_;
    // Running's window bar (kit::WindowBar) and what chose its scale: the row it zooms on.
    kit::WindowBar bar_;
    RunWindow win_{};                      // the latched window
    // The verdict grid's compact descriptors and display lines live in the page, never in scratch: painting streams to the LCD,
    // whose idle hook runs other work, and a scratch lease must not span that. Step-backed rows regenerate tokens on demand.
    K2_BSS_OBJ(result_layout::CompactGrid, layout_);
    using CompactLines = std::array<result_layout::CompactLine, result_layout::kMaxLines>;
    K2_BSS_OBJ(CompactLines, lines_);
    K2_BSS_OBJ(GridRowBuf, grid_buf_);          // the verdict grid's cells: volts, current, and unit label
};

// The Home protocol row's source: the one derive_proto call site. Home paints from it on every live frame, and the
// remote session block reads it through Ui::proto_now(), so the label and the limit are never derived twice.
namespace home {
ProtoInfo live_proto(const UiContext &ctx, const power::Metrics &pm);
}

// Home 2c (user decision 2026-11-12): the walk-by page, the whole 224 x 240 content (no title bar, no footer band). The
// hero cell y0..73 (W, V or A at 64 px over a faint patient-monitor sweep, status edge, badge / alarm line, contract
// bar), the ledger rows x0..139 y76..134 / y136..193 (the two other quantities at 48 px, each with its sweep), the two
// right-column cards x141..223 the cycler picks (Wh/Ah, PEAK, DROP + SAG, CABLE, LINES), the info block y196..239 (PD
// diagnosis, protocol row). The pure parts are home_model / home_cards / home_cell / home_proto; this class owns the
// state and decides what to repaint (src/ui/ui_home.cpp). OK short = trend window, OK long = reset (energy, peaks, sag,
// cycler), Back long = the next hero.
class HomePage final : public PageBase {
public:
    explicit HomePage(UiContext &c) : PageBase(c, Page::Home, rail::kHome) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void forget_cells();
    struct ZoneRect { int16_t x0, y0, x1, y1; };
private:
    struct Frame;   // everything one update decides before it draws (ui_home.cpp)
    void sample_values(Frame &f, uint32_t now_ms);
    void update_sweep(const Frame &f, uint32_t now_ms);
    void paint_statics();                 // after an invalidate / mode / hero change: the digit fields, every cell dirty
    void paint_qty(int slot, home::Qty q, const Frame &f);   // slot 0 hero, 1 / 2 ledger rows
    struct QtyHead;   // the head line's texts (ui_home.cpp); the items view them while the cell paints
    // The head line of a quantity cell: the label or the alarm line, the span, the pill or the max badge, appended to
    // `it` at `n`; returns the head's signature. Kept out of paint_qty so its text helpers' locals are not on the
    // stack while the cell paints.
    [[gnu::noinline]] uint32_t qty_head(int slot, home::Qty q, const Frame &f, QtyHead &h, home::Item *it, int &n);
    [[gnu::noinline]] void paint_box(int cell, const Frame &f);    // 0 left, 1 middle, 2 right (3 x 74 px boxes)
    struct BoxPen;   // a box's items and row texts (ui_home.cpp)
    [[gnu::noinline]] void box_row1(home::BoxKind box, BoxPen &pen, const Frame &f);
    [[gnu::noinline]] void box_row2(home::BoxKind box, BoxPen &pen, const Frame &f);
    [[gnu::noinline]] void paint_info(const Frame &f);      // the info block: one compositor cell, three repaint zones
    [[gnu::noinline]] bool paint_cell_sliced(int slot_id, uint32_t base_sig, const home::Cell &cell,
                                             int16_t x0, int16_t y0, int16_t x1, int16_t y1);
    [[gnu::noinline]] bool commit_zoned_cell(int slot_id, uint32_t base, uint32_t zone_seed,
                                             const home::Cell &cell, const int *zone_start,
                                             const ZoneRect *zones, int nz,
                                             bool &valid, uint32_t *old_sig, uint32_t *slice_zones, uint32_t *seen, int stride,
                                             int16_t cx0, int16_t cy0, int16_t cx1, int16_t cy1,
                                             uint32_t *saved_base = nullptr);
    struct QtyCommit;
    [[gnu::noinline]] void commit_qty_cell(int si, const QtyCommit &q, const home::Cell &cell);
    // Display filter: V, A, W digits and the box values change at most 4 times a second (one throttle, one set).
    // Scalars grouped by access width (u8/bool < 32 B, u16 < 64 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; arrays last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    uint8_t mode_ = 0xFF;                             // home::Mode last seen (not reset by invalidate); 0xFF = none yet
    home::Qty shown_hero_ K2_BSS_INIT(home::Qty::W);  // the hero the cells were laid out for
    power::Flow flow_ K2_BSS_INIT(power::Flow::Idle);
    bool statics_ok_ K2_BSS_INIT(false);              // paint_statics() ran since the last invalidate / mode / hero change
    bool info_ok_ K2_BSS_INIT(false);                 // the info cell holds what info_sig_ says
    bool sweep_ok_ K2_BSS_INIT(false);
    uint8_t bar_ok_ K2_BSS_INIT(0);                   // per slot bit: bar_fw_ holds what the panel shows
    uint8_t slice_dirty_ K2_BSS_INIT(0);
    uint8_t rr_slot_ K2_BSS_INIT(0);                  // round-robin cursor across 7 home surfaces (prevents starvation)
    bool cell_valid_[3] K2_BSS_ZERO;
    bool box_valid_[3] K2_BSS_ZERO;
    uint8_t bar_fw_[3] K2_BSS_ZERO;                   // per slot: the contract bar's fill width as painted
    uint8_t slice_fw_[3] K2_BSS_ZERO;                 // bar_fw_ when qty slice started
    int8_t painted_cursor_[3] = {-1, -1, -1};
    uint16_t sweep_epoch_ K2_BSS_INIT(0);             // bumped on a reload: the cells repaint whole
    uint16_t painted_steps_[3] K2_BSS_ZERO;           // per slot: sw_[].steps the panel's sweep shows (catch_up_steps)
    int32_t v_mv_ K2_BSS_INIT(0), a_ma_ K2_BSS_INIT(0), w_mw_ K2_BSS_INIT(0); // |values| as shown
    uint32_t sweep_t_ K2_BSS_INIT(0);
    struct CardData {                                 // the box & peak values as shown (snapshot with the digits)
        uint32_t peak_mw K2_BSS_INIT(0), peak_mv K2_BSS_INIT(0), peak_ma K2_BSS_INIT(0), sag_bp K2_BSS_INIT(0), sag_level_mv K2_BSS_INIT(0);
        bool has_sag K2_BSS_INIT(false);
        home::Drop drop K2_BSS_ZERO;
        int32_t lines[4] = {-1, -1, -1, -1};          // CC1, CC2, D+, D- in mV (-1 = no reading)
    } card_;
    uint32_t sweep_seen_ K2_BSS_INIT(0);              // the `now` of the last update: a replay of one frame never steps
    uint32_t sweep_scale_ K2_BSS_INIT(0);
    Throttle thr_{250};
    trend::Window &window_ = ctx_.keep.home_window;   // remembered across page switches
    uint32_t info_sig_[3] K2_BSS_ZERO;                // per zone: info row 1, elapsed, info row 2
    uint32_t box_base_[3] K2_BSS_ZERO;                // per box cell: kind, mode, glow, rotation
    uint32_t slice_sig_[7] K2_BSS_ZERO;
    uint32_t slice_info_[3] K2_BSS_ZERO;              // zone signatures when info slice started
    uint32_t box_sig_[3][3] K2_BSS_ZERO;              // per box cell: zone signatures (label, row1, row2)
    uint32_t slice_box_[3][3] K2_BSS_ZERO;            // zone signatures when box slice started
    uint32_t slice_parts_[3][3] K2_BSS_ZERO;          // head, arrow, bar signatures when qty slice started
    uint32_t cell_sig_[3][4] K2_BSS_ZERO;             // per slot: base, head, arrow, bar colours signatures
    // What each zone's panel columns hold (home::paint): the head lines, the info zones, the boxes' rows
    uint32_t head_seen_[3][home::zone_tiles(home::kW)] K2_BSS_ZERO;
    uint32_t info_seen_[3][home::zone_tiles(home::kW)] K2_BSS_ZERO;
    uint32_t box_seen_[3][3][home::zone_tiles(home::kBoxW + 1)] K2_BSS_ZERO;
    K2_BSS_OBJ(home::DigitField, hd_[3]);                       // per slot
    home::Sweep sw_[3];                               // per slot: hero (110 columns), sub-heroes (52 each)
    int16_t slice_y_[7] = {-1, -1, -1, -1, -1, -1, -1};
};

// Detail page (the Numbers stop's Readings view): the measured values as small text (contract, cable, protocol, R,
// temperature, energy, timer, flow); the line volts are the Lines view's. Pure rows are home_*/detail_* above.
class DetailPage final : public PageBase {
public:
    explicit DetailPage(UiContext &c) : PageBase(c, Page::Detail, rail::kNum) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event) override { return false; }   // entered: BACK leaves to the ring, + the Lines view (Ui::view_switch)
    Strip labels() const override { return {{sl::Back, sl::None, sl::None, sl::ViewLines}}; }
    kit::OppRailSpec opp_rail() const override { return {rail::kNum, 0, 0, kit::OppTelemetry::PeakSag}; }
    void invalidate() override;
private:
    struct CellState { uint16_t fg = kText; bool valid = false; char cur[16] = {}; };   // the widest cell: Alt
    void reset_cells();
    [[gnu::noinline]] bool put(int slot, std::string_view sv, uint16_t color);
    void paint_flow(bool live, power::Flow flow);
    static constexpr int kFields = 15;   // V, A, W, then the 12 receipt cells (Flow paints itself)
    CellState f_[kFields];
    uint8_t flow_sig_ = 0xFF;
    uint8_t static_step_ K2_BSS_INIT(0);
};

// The live verdict the PD page and the remote PD_MATCH command both show (passive reads only).
MatchResult match_live(const pd::Link &link);

// Counts match_live() calls; host tests (tests/test_ui_perf.cpp) read it to prove the PD page's
// cheap pre-check skips the expensive path when nothing changed. Static storage, never read on device.
extern uint32_t g_match_live_calls;

// Counts ConnectionPage::paint_body() passes; host tests (tests/test_ui_conn_flicker.cpp) read it to prove
// a steady link produces 0 body passes over 10 s (the "[CONN] body full=%d rows=%d" log on device).
// Static storage, never read on device.
extern uint32_t g_conn_body_passes;

// What the passive readers say right now: the one implementation behind conn::Facts. The Connection page paints
// from it (its own peak window); the remote session block calls it through Ui::passive_facts() with a one-shot
// window. The topology, the waiting classifier (pd::Link::wait_kind), the crossed-CC verdict and the standby
// evidence (open_cc_mv) are never computed in two places. It reads only; nothing here drives CC.
namespace conn {
void sense_passive(Facts &f, const UiContext &ctx, const pd::Link &link, const raguard::PeakWindow &guard);
}

// Connection (Tools): the three parties on the two ports as tabs, Source / Cable / Sink, with a status bar
// at the bottom and a small action pop-up on OK (ui_connection.hpp holds the pure model). Short +/- switch
// tabs (or move in the pop-up), OK opens the pop-up, long OK shares, BACK closes the pop-up or leaves.
// Passive: it only reads what the engine already knows; its actions go through Ui::run_action and the
// existing inline confirm. The empty states read the port topology from the CC levels the ADC already
// averages (raguard::classify) and never start an active CC operation.
class ConnectionPage final : public PageBase {
public:
    explicit ConnectionPage(UiContext &c) : PageBase(c, Page::Count, rail::kCharger) {}
    void enter() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void leave() override;
    ListState list_state() const { return actions_mode() ? ctx_.rows.state() : ListState{}; }
    conn::Tab tab() const { return tab_; }
    // Overview: the three slices (Charger / Cable / Sink), direct slice focus when entered.
    // Place: one slice's page. Its identity, its actions (kit::RowList), its facts under them in one list. Dn past the last
    // action gives the actions' rows to the facts and scrolls them; Up at their top, or OK, brings the actions back.
    enum class View : uint8_t { Overview, Place };
    void set_overview(conn::Tab focus = conn::Tab::Source);
    void lock(conn::Tab t);
    int act_count() const { return n_items_; }
    View view() const { return view_; }
    bool overview_mode() const { return view_ == View::Overview; }
    // The Overview section i's top as last painted (0..3: Charger, Cable, Sink, contract; 4: the end of the last).
    int16_t section_y(int i) const { return sec_y_[static_cast<std::size_t>(i)]; }
    bool place_mode() const { return view_ == View::Place; }
    bool actions_mode() const { return view_ == View::Place && act_sel_ >= 0; }   // the cursor is on an action
    bool facts_mode() const { return view_ == View::Place && act_sel_ < 0; }       // the facts have the whole page
    // The page is what the ring view shows of it as it stands: 3-slice Overview, nothing of its own in flight.
    bool ring_rest() const {
        return view_ == View::Overview && !reboot_ask_ && !em_read_pending_ && !id_asked_ && !iq_asked_ && !ts_busy() &&
               !(reset_armed_until_ && int32_t(reset_armed_until_ - ctx_.now) > 0) &&
               !(op_until_ && int32_t(op_until_ - ctx_.now) > 0);
    }
    int action_row() const { return act_sel_; }   // the focused action, -1 on the Overview and while the facts scroll
    static constexpr int kPlaceRows = 9;   // 21 px fact rows under the identity block without the actions (y 48..236)
    static constexpr int kFactPitch = 21;
    int16_t facts_y() const {   // the facts' top: the actions over them keep the room of a note, so a cursor step moves nothing
        return static_cast<int16_t>(kit::kPlaceListY + (act_sel_ < 0 ? 0 : n_items_ * kit::kRowH + kit::kFocusExtra));
    }
    int fact_slots() const { return (kFooterY - facts_y()) / kFactPitch; }
    kit::OppRailSpec opp_rail() const override {
        if (view_ == View::Overview) return {rail::kLink, 0, 0, kit::OppTelemetry::Vaw};
        return {*title_, 0, 0, kit::OppTelemetry::Vaw};
    }
    int window_first() const { return first_; }   // the first list row on screen
    int result_rows() const { return res_n_; }    // the fact rows of the last paint
    conn::Facts facts() const { return facts_; }
    int item_count() const { return n_items_; }
    const conn::Item &item(int i) const { return items_[static_cast<std::size_t>(i)]; }
    std::string_view status_line() const { return status_txt_.view(); }   // what the bottom bar says
    // The one "PD present" verdict of this attach (ROADMAP 2026-11-10, Row C): cached in sense(), read by
    // build_items/paint_body and by the host tests.
    pd::PdVerdict pd_verdict() const { return verdict_; }
    pd::PdNoneWhy pd_none_why() const { return none_why_; }
    // A short note on the status line (what an action did, or what a reboot carried over).
    void say(const char *text, uint32_t now_ms, uint32_t ms = 4000) { set_op(text, now_ms, ms); }
private:
    void sense(uint32_t now_ms);           // topology window + facts, once per update
    void auto_wake(uint32_t now_ms);       // Reset & re-read's wake + read, by itself, for a source asleep on the Charger overview
    void cable_presence(uint32_t now_ms);  // the bare-cable unplug check (k2/pd/cable_presence.hpp)
    void presence_seen(cablepres::Seen s, bool look);   // one check's outcome: LAST after the misses
    void build_items();
    void enter_overview(conn::Tab t);
    void enter_place();
    void disarm();                         // every 2-press confirm, the pending listen and the alert
    void focus_kept();                     // the cursor on the place's last action
    void focus_act(int i);
    bool facts_overflow() const { return res_n_ > fact_slots(); }
    void activate(const conn::Item &it, uint32_t now_ms);
    void set_op(const char *text, uint32_t now_ms, uint32_t ms = kToastDefaultMs);
    void set_op(strpack::detail::Ref text, uint32_t now_ms, uint32_t ms = kToastDefaultMs) { set_op(text.get(), now_ms, ms); }
    void share_caps(uint32_t now_ms);
    void share_cable(uint32_t now_ms);
    void read_cable(uint32_t now_ms);      // the cable read of Read e-marker; its rows fill the facts under the action
    void read_cable_done(bool ran, uint32_t done_ms);   // its result, at once or when the stepped read is over
    void retry_tick(uint32_t now_ms);      // the cable-alone retry: its stop conditions, its answer
    void retry_stop();                     // ends the retry (restore) without a word
    void read_failed(uint32_t now_ms, const char *why = K2_P("Failed to read"));
public:
    // The REBOOT CHARGER alert: Read e-marker missed on VCONN on a self-powered K2 (Ui::take_emk_ask); OK cycles CC, BACK cancels.
    bool reboot_ask() const { return reboot_ask_; }
private:
    void open_reboot_ask();
    void reboot_go(uint32_t now_ms);
    void paint_reboot_ask();
    void paint_status(uint32_t now_ms);
    [[gnu::noinline]] bool paint_overview(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink);
    bool paint_actions(uint32_t now_ms);
    bool paint_body(const MatchResult &r, const pd::SourceCaps &caps, std::span<const uint32_t> sink);
    [[gnu::noinline]] bool paint_body_locked(const void *tab_data);
    // The page's readings into a TabData (ui_connection_page.cpp, opaque here); in_use = the link's inline mode.
    [[gnu::noinline]] void fill_tab_data(void *tab_data, const MatchResult &r, const pd::SourceCaps &caps,
                                         std::span<const uint32_t> sink) const;
    [[gnu::noinline]] bool paint_no_pd_body(const MatchResult &r);
    [[gnu::noinline]] bool paint_no_pd_locked(const char *line, uint32_t rp_ma);
    // The no-PD gate (ROADMAP 2026-11-10, Row C): the Sink tab on any no-PD verdict with a device on the line, the Source tab
    // only when the source never offered PD. The Cable tab never.
    bool no_pd_body() const {
        return verdict_ == pd::PdVerdict::None &&
               (tab_ == conn::Tab::Sink ? (facts_.inline_sink || facts_.sink_seen)
                                        : tab_ == conn::Tab::Source && none_why_ == pd::PdNoneWhy::SourceNeverOffered);
    }
    bool paint_empty();
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    conn::Tab tab_ K2_BSS_INIT(conn::Tab::Source);
    pd::PdVerdict verdict_ K2_BSS_INIT(pd::PdVerdict::Pending);
    pd::PdNoneWhy none_why_ K2_BSS_INIT(pd::PdNoneWhy::None);
    View view_ K2_BSS_INIT(View::Overview);
    bool reboot_ask_ K2_BSS_INIT(false);   // the REBOOT CHARGER alert covers the body (view_ stays what it was under it)
    bool em_retry_ K2_BSS_INIT(false);              // a cable-alone miss keeps asking the cable (fusb302::cable_retry_*) until it reads or stops
    bool iq_asked_ K2_BSS_INIT(false);     // inline interrogation started from the Device place
    bool em_read_pending_ K2_BSS_INIT(false);       // Read e-marker started a passive listen window
    bool id_asked_ K2_BSS_INIT(false);     // Identify started from this page: its progress shows in the status bar
    bool em_retry_attached_ K2_BSS_INIT(false);     // true when the active retry loop started while attached to a source
    conn::AutoWake wake_;                  // the once-per-episode wake of a sleeping source on the Charger overview
    int act_sel_ = -1;                     // the focused action, -1: none (the Overview, or the facts scroll)
    conn::Act act_ K2_BSS_INIT(conn::Act::ResetLink);   // the focused action itself: the cursor follows it when the list changes
    conn::Facts facts_;
    int first_ K2_BSS_INIT(0);             // the first fact row on screen (0 while the actions are)
    uint32_t anchor_ K2_BSS_INIT(0);       // which row that is: rows that come and go over it do not move it (0 = take it anew)
    uint8_t res_n_ K2_BSS_INIT(0);         // the fact rows of the last paint
    uint32_t id_sig_ K2_BSS_INIT(0);       // identity block's hash (0 = repaint)
    uint32_t thumb_sig_ K2_BSS_INIT(0);    // scroll thumb's (first, total) as painted
    std::array<uint32_t, 5> slice_sig_ K2_BSS_ZERO; // Overview section hashes (Charger / Cable / Sink / contract), then the ground's end + 1
    uint32_t reset_armed_until_ K2_BSS_INIT(0);     // 2-press confirm window for inline Reset & re-read
    uint32_t iq_armed_until_ K2_BSS_INIT(0);        // 2-press confirm window for inline interrogation
    uint32_t iq_session_ K2_BSS_INIT(0);            // fusb302::session() of the last inline interrogation started here
    K2_BSS_OBJ(Elem, ask_);                // the alert's one paint (invalidate() repaints it)
    uint32_t asleep_since_ K2_BSS_INIT(0);
    kit::SecHold contract_;                         // the contract box on the panel: its reading moves several times a second
    std::array<int16_t, 5> sec_y_ K2_BSS_ZERO;      // Charger / Cable / Sink tops as last laid out, the list's end, the contract box's top (fixed)
    int16_t list_y_ K2_BSS_INIT(0);        // the facts' top as painted (0 = nothing yet)
    conn::DebouncedSense port_sense_;      // 600 ms debounced idle port-sense classifier
    conn::DebouncedSense wake_sense_;      // the same over the port alone (no held offers): the wake's replug edge
    bool trial_was_live_ K2_BSS_INIT(false);        // the direct-plug line trial held our Rd on the last tick
    cablepres::Watch presence_;            // the bare-cable unplug check's schedule and misses
    bool pulse_live_ K2_BSS_INIT(false);   // its pull-down pulse steps in the driver: the verdict lands on a later tick
    bool port_quiet_ K2_BSS_INIT(false);   // this tick's live port sense (no held offers) is empty: no charger, sink or hold of ours
    bool wake_asleep_ K2_BSS_INIT(false);  // wake_candidate held 600 ms on the facts of this tick
    bool asleep_run_ K2_BSS_INIT(false);   // the wake_candidate run is going since asleep_since_
    StrBuf<40> status_txt_;                // last status string (for tests / toast mirror)
    bool em_wait_ K2_BSS_INIT(false);      // Read e-marker started the stepped read: read_cable_done() when ctx.em_scanning drops
    bool iq_have_ K2_BSS_INIT(false);      // an inline interrogation was started during iq_session_
#if K2_TWIN
    uint32_t ts_armed_until_ K2_BSS_INIT(0);        // "Save as twin": its own 2-press confirm window (the run resets the link)
    bool ts_wait_ K2_BSS_INIT(false);               // "Save as twin" started an inline run: its result is said when it ends
    void twin_save(uint32_t now_ms);
    void twin_save_end(uint32_t now_ms);
    bool ts_busy() const { return ts_wait_; }
    void ts_disarm() { ts_armed_until_ = 0; }
#else
    bool ts_busy() const { return false; }
    void ts_disarm() {}
#endif
    static constexpr int kBodyRows = 9;
    static constexpr uint32_t kHoldMs = 1000;
    static constexpr uint32_t kVoocNoteMs = 250;
    static constexpr uint32_t kReqGraceMs = 600;
    enum class Body : uint8_t { None, Rows, Empty, NoPd };
    void open_body(Body b);
    // Scalars grouped by access width (u8/bool < 32 B, u16 < 64 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; buffers last.
    Body body_ K2_BSS_INIT(Body::None);
    conn::Tab body_tab_ K2_BSS_INIT(conn::Tab::Source);
    uint8_t body_n_ K2_BSS_INIT(0);
    bool tail_cleared_ K2_BSS_INIT(false);
    bool guard_primed_ K2_BSS_INIT(false);
    bool req_was_ready_ K2_BSS_INIT(false), req_inflight_ K2_BSS_INIT(false), req_ready_ K2_BSS_INIT(false);
    int16_t body_clear_y_ = kFooterY;
    int n_items_ K2_BSS_INIT(0);
    uint32_t guard_t_ K2_BSS_INIT(0);
    uint32_t op_until_ K2_BSS_INIT(0);
    std::int32_t draw_ma_ K2_BSS_INIT(0);  // the raw current when ibus_ last committed (the no-PD Draw row)
    uint32_t fc_ K2_BSS_INIT(0);           // the committed (debounced) values the paint reads
    std::int32_t dp_ = -1, dm_ = -1, cc1_ = -1, cc2_ = -1, vbus_ = -1, ibus_ = -1;
    uint32_t vooc_ K2_BSS_INIT(0), vooc_at_ K2_BSS_INIT(0);
    uint32_t req_ready_sess_ K2_BSS_INIT(0), req_inflight_at_ K2_BSS_INIT(0);
    struct Held {
        uint32_t value K2_BSS_INIT(0), cand K2_BSS_INIT(0), since K2_BSS_INIT(0);
        bool has K2_BSS_INIT(false);
        uint32_t commit(uint32_t v, uint32_t now) {
            if (!has) { has = true; value = cand = v; since = now; }
            else if (v != cand) { cand = v; since = now; }
            if (cand != value && uint32_t(now - since) >= kHoldMs) value = cand;
            return value;
        }
    };
    Held fc_h_, dp_h_, dm_h_, cc1_h_, cc2_h_, vbus_h_, ibus_h_, ul_h_;
    usblink::Link ul_ K2_BSS_ZERO;                      // the USB link, adopted once its key held kHoldMs (Row D)
    std::array<uint32_t, kBodyRows> row_sig_ K2_BSS_ZERO;
    StrBuf<28> op_;                      // last action message, shown in the status bar until op_until_
    K2_BSS_OBJ(Elem, status_);             // bottom status bar cache
    raguard::PeakWindow guard_;            // CC peaks for the topology (passive reads only)
    std::array<conn::Item, conn::kMaxItems> items_ K2_BSS_ZERO;
};

class EmarkerPage final : public PageBase {
public:
    // The saved-cables browser opened from Connection's Cable tab: it starts in the list view and BACK leaves it from there.
    // The list is the kit RowList (names read from flash on demand), one cable's table is a kit KvTable and the delete
    // question a kit AlertBand. The remote's e-marker state reads the driver, not this page.
    explicit EmarkerPage(UiContext &c) : PageBase(c, Page::Count, rail::kEmarker) {}
    void enter() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void leave() override;
    ListState list_state() const { return (menu_.view == EmView::List || menu_.view == EmView::Actions) && n_seqs_ > 0 ? ctx_.rows.state() : ListState{}; }
private:
    static constexpr int kNameSlots = 7;   // names cached for the visible window (7 rows at most): index % 7
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    std::string_view name_of(int index);
    void run_cmd(EmCmd cmd);
    void refresh_lib();
    void load_cur();
    void share_cur();

    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    bool have_cur_ K2_BSS_INIT(false);
    bool note_caution_ K2_BSS_INIT(false);
    uint16_t cur_seq_ K2_BSS_INIT(0);        // seq of cur_, 0 = none loaded
    int n_seqs_ K2_BSS_INIT(0);
    uint32_t note_until_ K2_BSS_INIT(0);     // 0 = none
    EmMenu menu_;
    uint32_t view_sig_ = ~0u;                // the view painted: a change wipes the body once
    std::array<uint8_t, kNameSlots> name_idx_{0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF, 0xFF};
    StrBuf<12> note_;                        // what a delete answered, shown in the footer until note_until_
    K2_BSS_OBJ(Elem, body_);
    K2_BSS_OBJ(Elem, foot_);                 // Detail / Confirm body and footer caches
    std::array<std::uint16_t, emlib::kCapacity> seqs_ K2_BSS_ZERO; // saved cable numbers, ascending
    std::array<std::array<char, emlib::kNameMax + 1>, kNameSlots> names_ K2_BSS_ZERO;
    K2_BSS_OBJ(emlib::Entry, cur_);          // the cable shown in Detail / Confirm (also the flash read buffer)
};

// Lines: one KvTable of the D+ / D- / CC1 / CC2 volts, the Rp advertisement, the D+/D- classifier, VREF with the MCU
// temperature and the decoded verdict, or the resistance of a cable in the CT003 four-wire load.
class LinesPage final : public PageBase {
public:
    explicit LinesPage(UiContext &c) : PageBase(c, Page::Lines, rail::kLine) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    ListState list_state() const { return ListState{}; }   // fixed layout: nothing scrolls
private:
    [[gnu::noinline]] bool paint_verdict(const std::optional<adc::Reading> &r, uint32_t now_ms);
    [[gnu::noinline]] void sample_cable(uint32_t now_ms);
    K2_BSS_OBJ(Field, cells_[9]); // D+, D-, CC1, CC2 volts; Rp, D+/D- classifier, VREF + MCU temp, verdict, the verdict's key
    K2_BSS_OBJ(kelvin::Meter, meter_);   // the cable in a CT003 load (k2/pd/cable_kelvin.hpp)
    uint8_t static_step_ K2_BSS_INIT(0);
};

// The tool slots of the place pages' action rows (ui_places.cpp): slot -> the menu it opens and the name its row shows.
// The Spoof slot is a shortcut: it opens Connection's Cable tab on the Spoof list, so tool_menu(2) names the Spoof menu that
// opens on top of Connection.
Menu tool_menu(int i);

// Trigger Live's State row word (ui_trigger_page.cpp): PD from the sink's state, FC from the run and a refusal.
const char *trigger_state_word(LiveState s);
const char *trigger_fc_state_word(trig::Run run, bool refused);
bool trigger_at_floor(trig::Run run, bool refused, int target_mv, int floor_mv);
const char *tool_name(int i);

// Trigger (Tools; user 2026-12-05): one list of the charger's PD offers, then Scan and the nine FC modes, and one Value,
// Confirm and Live screen for both. PD walks k2::Wizard and arms through Ui::device_trigger; FC walks trig::Model (its draft
// survives leaving) and arms in the model. FC's scan grid and release monitor stay FC-only. Menu::PdTrigger opens this page.
// Only accepted requests touch VBUS or D+/D-; every exit releases what this page asked for.
class TriggerPage final : public PageBase {
public:
    enum class Stage : uint8_t { List, Value, Confirm, Live };
    explicit TriggerPage(UiContext &c) : PageBase(c, Page::Count, rail::kFcTrig) {}
    void enter() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void sample() override;
    void leave() override;
    const trig::Model &model() const { return model_; }
    Stage stage() const;
    bool pd_side() const { return pd_; }
    trig::Pick pick() const { return pick_; }
    ListState list_state() const { return view_ == View::List ? ctx_.rows.state() : ListState{}; }
    void poll();
    void invalidate_confirmation() { model_.invalidate_confirmation(); }
private:
    enum class View : uint8_t { None, List, Value, Confirm, Live, Scan, Release };
    struct Kv { const char *key; StrBuf<24> val; uint16_t ink; };
    trig::Run run() const;
    bool scan_view() const;               // the scan results are showing (not while the release monitor runs)
    bool fc_open() const;                 // an FC stage is open or an FC request runs
    bool pd_held() const;                 // the sink holds a contract this page may release
    int pdos() const;                     // offers in the list (0: the NoPd row)
    void move(int dir);                   // List: the cursor one row, ends stop
    bool row_blocked(trig::Pick p) const;
    bool asleep() const;                  // no live offers, held ones: the NoPd row wakes the charger
    bool detached() const;                // `pd detach`: the NoPd row attaches on OK
    bool wake();                          // wake the asleep charger for its offers (Ui::wake_source)
    bool list_ok();                       // List OK: open the picked row's first stage
    bool pd_event(Event e);
    void fc_request(const trig::Model::Req &r);
    void set_view(View v);
    [[gnu::noinline]] void paint_list(uint32_t now_ms);
    [[gnu::noinline]] void paint_value();
    [[gnu::noinline]] void paint_confirm(uint32_t now_ms);
    [[gnu::noinline]] void paint_live();
    [[gnu::noinline]] void paint_release(bool fresh);       // the release monitor: an AlertBand and the measured VBUS
    [[gnu::noinline]] void paint_scan();                    // one verdict row per scan step and the summary
    [[gnu::noinline]] void paint_kv(const Kv *rows, int n);
    void hero(int32_t milli, char unit, uint16_t col, int16_t y, bool show);
    void offer_text(StrBufBase &s) const;                   // the Offer row of the open stage
    static void row_fn(void *self, int index, bool focused, kit::RowSpec &out);   // the merged list
    static void scan_row_fn(void *self, int index, bool focused, kit::RowSpec &out);   // a scan step's verdict row

    // Scalars grouped by access width (u8/bool < 32 B, u16 < 64 B, u32/int < 128 B) for 16-bit Thumb-1 offsets; buffers last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    View view_ K2_BSS_INIT(View::None);
    bool fresh_ K2_BSS_INIT(false);       // the view changed this update: lay its ground
    bool pd_ K2_BSS_INIT(false);          // the PD wizard is past OFFER (Value, Confirm or Live)
    bool pd_sent_ K2_BSS_INIT(false);     // a PD request went out from this page
    bool pd_retarget_ K2_BSS_INIT(false); // PD Live +/-: Value and Confirm again while the contract is held
    bool load_ K2_BSS_INIT(false);        // a live sink behind the K2: every row blocked
    bool waking_ K2_BSS_INIT(false);      // waking the charger for its held offers
    bool scanning_ K2_BSS_INIT(false);
    bool dirty_ K2_BSS_INIT(false);       // accepted an FC request since the last stop/leave
    bool was_running_ K2_BSS_INIT(false);
    bool show_scan_ K2_BSS_INIT(false);   // the grid shows the scan results
    pd::Err send_err_ K2_BSS_INIT(pd::Err::Ok); // why the last PD send was refused (toast on Confirm)
    fc::Fail refused_ K2_BSS_INIT(fc::Fail::None);
    Wizard wiz_;
    uint32_t armed_at_ K2_BSS_INIT(0);    // PD: when the second-OK window opened (drains the CONFIRM bar)
    uint32_t bsig_ K2_BSS_INIT(0), ysig_ K2_BSS_INIT(0); // the stage's static part; the scan summary
    uint32_t session_ K2_BSS_INIT(0);
    uint32_t wake_at_ K2_BSS_INIT(0);     // when waking_ was set
    trig::Pick pick_ K2_BSS_ZERO;
    std::size_t scan_step_ K2_BSS_INIT(0);
    std::size_t res_n_ K2_BSS_INIT(0);
    trig::Model &model_ = ctx_.keep.trigger;   // the draft survives leaving the page (cancel() keeps protocol and target)
    uint32_t rsig_[5] K2_BSS_ZERO;        // the key/value rows last painted: the key and the ink, ...
    fctrig::Status st_ K2_BSS_ZERO;
    StrBuf<24> rval_[5];                  // ... and the value (its digits move with the reading)
    K2_BSS_OBJ(SmallField<8>, hero_);
    K2_BSS_OBJ(SmallField<8>, vbus_v_);
    StrBuf<12> scan_tail_;                // the scan row being built by scan_row_fn
    PdoLine line_;                        // the row being built by row_fn (strings stay valid until the next call)
    kit::ProgressBar range_;              // Value: where the value sits in its range
    kit::ActionCell send_;                // Confirm: SEND, then CONFIRM with the draining bar
    std::array<fc::ScanResult, fc::kScanSteps> res_ K2_BSS_ZERO;
};

class SettingsPage final : public PageBase {
public:
    // The K2 page (ring position K2): the firmware's identity (version, then uptime and the USB link) over one list: the
    // settings, then the Display, Home boxes, Memory and System sections (dim heading rows the cursor skips), then Boot info.
    // Rows with more than two values are kit value-editor rows (k2/ui/value_edit.hpp); the retired sub-pages and Diag open
    // here on their section (alias_row).
    explicit SettingsPage(UiContext &c) : PageBase(c, Page::Settings, rail::kK2) {}
    void enter() override;
    void leave() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override { static_step_ = 0; ctx_.rows.invalidate(); foot_.invalidate(); id_sig_ = 0; }
    void sample() override;
    ListState list_state() const { return ctx_.rows.state(); }
    int selected() const { return sel_; }
    bool editing() const { return editing_; }
    // ui_pages.cpp static_asserts these against its K2Row enum (no Screenshot row since 2026-12-05: screenshots always allowed).
    static constexpr int kRows = 38;
    static constexpr int kCtRow = 4;           // Charger test: opens the charger test settings (CtSettingsPage)
    static constexpr int kLongBackRow = 5;
    static constexpr int kDisplayRow = 7;      // Brightness, the Display section's first row
    static constexpr int kHomeBoxesRow = 11;   // Box 1
    static constexpr int kResetBoxesRow = 14;
    static constexpr int kMemoryRow = 16;      // Stack now
    static constexpr int kScrubRow = 25;
    static constexpr int kSystemRow = 27;      // USB link (the System section's first row)
    static constexpr int kDiagRow = 32;        // FUSB302: the row Diag's id (remote "page diag") opens on
    static constexpr int kBootRow = 37;
    // The row a retired menu id opens the K2 page on (Autorotate, Display, Home boxes, Memory, Diag); -1 for any other menu.
    static int alias_row(Menu m);
    // The kit identity section (K2, the version, the uptime/USB line) y0..47 and the list under it, while the cursor is on the settings
    // above DISPLAY; further down the header scrolls away and the list has the whole body (two more rows).
    bool headed() const { return sel_ <= kLongBackRow; }
    int16_t list_y() const { return headed() ? kit::kPlaceListY : kit::kBodyY; }
private:
    // The USB and PD counters move while a screenshot is being sent (every report bumps TX), and a capture draws the page once
    // per strip: the System rows read this copy, taken once per frame, or a digit would be cut from two different values.
    struct Live {
        uint32_t resets = 0, isrs = 0, log_sent = 0, log_dropped = 0, poll_gap_max = 0, rx_count = 0;
        uint8_t cc = 0;
        bool configured = false;
    };
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);   // reads the live settings: no value cache
    void paint_identity();
    bool share_boot_info();
    bool share_log();
    void move(int dir);                   // the cursor, over the heading rows
    int value_index() const;              // the focused value row's index in its list (-1: an off-list value)
    int value_count() const;
    bool can_step(int dir) const;
    void step(int dir);                   // one -/+ step of the open value, applied at once (RAM only)
    void commit();                        // closes the editor and stores what it changed (one flash write)
    void disarm();
    // Member order is flash: 1-byte and 4-byte scalars first (Thumb-1 ldrb/ldr), structs/buffers last.
    // StackArena::push zeroes page storage under -flifetime-dse=1; only zero-default members use K2_BSS_*.
    uint8_t static_step_ K2_BSS_INIT(0);
    uint8_t epoch_ K2_BSS_INIT(0);        // settings::remote_epoch at the last paint: a remote write repaints the rows
    bool editing_ K2_BSS_INIT(false);     // the focused value row is open
    int &sel_ = ctx_.keep.settings_sel;   // remembered across page switches
    uint32_t id_sig_ K2_BSS_INIT(0);      // the identity section as painted (kit::paint_ident)
    uint32_t armed_at_ K2_BSS_INIT(0);    // Reset boxes armed (the CONFIRM pill) since then; 0 = not armed
    K2_BSS_OBJ(Elem, foot_);
    Live live_;
    memstat::Snapshot mem_ K2_BSS_ZERO;
    bool laid_headed_ = true;             // the list on screen is bound under the header
    void bind_list();                     // binds the rows at list_y()
    void sync_stored();                   // repaints the rows after a remote write (update and on_event)
    K2_BSS_OBJ(mutable usbcfg::LinkNote, usb_note_);   // the USB Link row's note, filled by row_fn and drawn at once
    mutable char tail_[24];               // the row being built: its tail text
    mutable char note_[memstat::kFooterMax + 1];   // and its note (FS free when the store is low)
};

// Charger test settings (K2 page > Charger test, and the charger test's Tests > Settings; one page, Back returns to the opener):
// Test level and Sweep step (kit value editors), Huawei/Samsung and Wake port (OK toggles), four one-line rows over the kit help
// window (kit::paint_help) that explains the focused row's shown value. CT settings lab (user 2026-12-05).
class CtSettingsPage final : public PageBase {
public:
    enum class Row : uint8_t { Level, Sweep, Units, Wake, Count };
    static constexpr int kRows = static_cast<int>(Row::Count);
    explicit CtSettingsPage(UiContext &c) : PageBase(c, Page::Count, rail::kCtSetup) {}
    void enter() override;
    void leave() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override { ctx_.rows.invalidate(); forget_help(); }
    int selected() const { return sel_; }
    bool editing() const { return editing_; }
    // The help window's head value and lines for the focused row as shown (host tests read what the page paints).
    struct Help { const char *name, *value; const char *const *lines; int n; };
    Help help() const;
    static constexpr int16_t kHelpY = kit::kBodyY + kRows * kit::kRowH;   // the help window's rule, right under the rows
private:
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    Row row() const { return static_cast<Row>(sel_); }
    int value_index() const;              // the shown value's place in the row's -/+ order
    int value_count() const;
    void step(int dir);                   // one -/+ step, applied at once (RAM only)
    void commit();                        // closes the editor; one flash write when the value changed
    void sync_stored();                   // re-reads the stored level and sweep step after a remote write
    int sel_ K2_BSS_INIT(0);
    bool editing_ K2_BSS_INIT(false);
    uint8_t level_ K2_BSS_INIT(0);        // Test level: the stored default (uiprefs::Prefs::ct_level)
    uint8_t depth_ = 0;                   // Sweep step: the stored one (uiprefs::Prefs::sweep_depth)
    uint8_t epoch_ K2_BSS_INIT(0);        // settings::remote_epoch when those were read
    uint32_t help_sig_[kit::kHelpSlots] K2_BSS_ZERO; // the help window's slots on screen (0: paint it)
    void forget_help() { for (uint32_t &s : help_sig_) s = 0; }
};

// USB link (opened from Settings): HID+WebUSB by default; HID (logs and remote), [Network] and WebUSB are switched
// here and remembered in flash (k2/drivers/usbcfg.hpp). [+] picks the row, OK flips it. A change applies at the
// next boot (the descriptor is built once), so the footer says "Reboot to apply" until they match.
class UsbLinkPage final : public PageBase {
public:
    explicit UsbLinkPage(UiContext &c) : PageBase(c, Page::Count, rail::kUsb) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override;
    void enter() override;
    int selected() const { return sel_; }
private:
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    usbcfg::Setting pending_ K2_BSS_ZERO;
    int sel_ K2_BSS_INIT(0);
    uint8_t epoch_ K2_BSS_INIT(0); // settings::remote_epoch when pending_ was read: a remote write re-reads it
    void sync_stored();            // re-reads it after a remote write (update and on_event)
    K2_BSS_OBJ(Elem, foot_);       // footer element cache (draw_footer_cached)
};

// Ring position 7 TOOLS: charger tools (Scan protocols, Trigger, PD Limit, PD Spec, PD Stress) and Other tools (Battery, ...).
class ToolsPage final : public PageBase {
public:
    // PD Limit is item 2 (right after Trigger) only in a K2_PDLIMIT=1 build; otherwise there is no such row (kLimitRow -1).
    static constexpr int kLimRows = K2_PDLIMIT ? 1 : 0;
    static constexpr int kLimitRow = K2_PDLIMIT ? 2 : -1;
    static constexpr int kPdItems = bench::kToolsPdBase + kLimRows;    // Scan protocols + Trigger [+ PD Limit] + PD Spec + PD Stress
    static constexpr int tool_index(int item) { return item > kLimitRow ? item - kLimRows : item; }   // list item -> bench::tools() index
    static constexpr int visual_row(int item) { return item < kPdItems ? item + 1 : item + 2; }
    static constexpr int row_to_item(int row) { return row == 0 || row == kPdItems + 1 ? -1 : row < kPdItems + 1 ? row - 1 : row - 2; }
    explicit ToolsPage(UiContext &c) : PageBase(c, Page::Count, rail::kTools), sel_(c.keep.tools_sel) {}
    void enter() override;
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    kit::OppRailSpec opp_rail() const override;
#if K2_PDLIMIT
    void invalidate() override { ctx_.rows.invalidate(); lim_inval(); }
#else
    void invalidate() override { ctx_.rows.invalidate(); }
#endif
    ListState list_state() const { return view_ == View::List ? ctx_.rows.state() : ListState{}; }
    int selected() const { return sel_; }
    // PD Limit (src/ui/ui_limit.cpp): one overview of badge rows (Fixed, PPS, SPR AVS, Apply[, Reset link]) edited in place
    // (OK: volts, OK: amps, OK: back; BACK cancels the edit), then Confirm (the CONFIRM / OFF tickets, the live-link second press).
    enum class View : uint8_t { List, Limit, Confirm };   // zero = List
    enum class Edit : uint8_t { None, Volts, Amps };
    View view() const { return view_; }
    Edit edit() const { return edit_; }
#if K2_PDLIMIT
    int limit_focus() const { return view_ == View::Confirm ? csel_ : lrow_; }
    const pd::LimConfig &draft() const { return draft_; }
#endif
private:
    static void row_fn(void *ctx, int index, bool focused, kit::RowSpec &out);
    int items() const;
    int rows() const;
#if K2_PDLIMIT
    void show(View v);
    void list_limit_row(bool focused, kit::RowSpec &out) const;
    // the limit editor
    bool lim_caps() const;
    int lim_rows() const { return 4 + int(!lim_caps()); }   // Fixed, PPS, SPR AVS, Apply[, Reset link]
    pd::LimTech &tech(int t) { return t == 0 ? draft_.fixed : t == 1 ? draft_.pps : draft_.avs; }
    void lim_inval();
    void lim_paint();
    int16_t lim_grid(int16_t y, bool overview);   // the badge rows from y; returns the y under them
    bool lim_event(Button b);
    Strip lim_labels() const;
    void edit_open(Edit e);
    void edit_commit();
    void reset_link();
    bool apply_limit(bool off);
    void limit_edge();
    bool confirmed_for(uint32_t key) const { return confirm_until_ != 0 && confirm_key_ == key && int32_t(confirm_until_ - ctx_.now) > 0; }
    void ask_confirm(uint32_t key);
    void drop_confirm();   // the window ends: its "OK again" toast goes with it
#endif  // K2_PDLIMIT
    int &sel_;
    View view_ K2_BSS_INIT(View::List);
    Edit edit_ K2_BSS_INIT(Edit::None);
#if K2_PDLIMIT
    uint8_t lrow_ = 0;           // overview focus: 0 Fixed, 1 PPS, 2 SPR AVS, 3 Apply, 4 Reset link
    uint8_t csel_ = 0;           // Confirm focus: 0 CONFIRM, 1 OFF
    int step_ = 0;               // the edit's step index
    uint16_t pend_mv_ = 0;       // the voltage the amps edit is for (0 = Max)
    uint16_t amp_offer_ = 0;     // the amps edit's ceiling
    pd::LimConfig saved_{};      // the draft before the edit (BACK restores it)
    pd::LimConfig draft_{};
    uint32_t confirm_until_ = 0, confirm_key_ = 0;   // 0 = Off, 1 = Apply, 0xFFFFFFFF = Reset link
    pd::LimState seen_ = pd::LimState::Off;   // for the one-shot give-up result
    static constexpr int kLimSegs = 8;        // painted grid segments (a Fixed row may take two)
    uint32_t seg_sig_[kLimSegs]{};
    uint32_t act_sig_ = 0;
    int16_t lim_end_ = -1;                    // the bottom of the last paint (-1: lay the ground)
    kit::ActionCell go_, off_;
    mutable StrBuf<12> tail_;
    mutable StrBuf<30> note_;
#endif  // K2_PDLIMIT
};

// The QR scan-test screen (remote Cmd::QrTest op 1; the model is k2/ui/ui_qrtest.hpp): ONE full-screen QR over the
// whole 240x240 panel (the button strip included: chrome and caption hidden while it is shown) at the requested
// (version, px, quiet), filled with the max-length kind-'t' link of that version, so a phone scan reads
// "QR scan test v<NN> <N>px". The code is drawn in update(), after the panel, so it covers the strip. BACK pops the
// page (the Ui does it). The encode workspace is leased from the scratch arena during paint().
class QrTestPage final : public PageBase {
public:
    explicit QrTestPage(UiContext &c) : PageBase(c, Page::Count, rail::kQr) {}
    void draw_static() override;
    void update(uint32_t now_ms) override;
    bool on_event(Event e) override;
    Strip labels() const override;
    void invalidate() override { painted_ = false; }
    void enter() override;
    bool hides_strip() const override { return true; }    // the code covers the whole panel

    int version() const { return version_; }
    int px() const { return px_; }
    int quiet() const { return quiet_; }
    int modules() const { return n_; }                    // modules per side of the code drawn, 0 = none
    unsigned encodes() const { return encodes_; }         // codes built since the page was opened
    std::size_t link_len() const { return link_len_; }    // the link length the code carries
    // Rebuilds the link text cleanly (the encode workspace is transient in scratch during paint()).
    std::size_t link_text(std::span<char> out) const { return qrtest::build_link(version_, px_, out); }

private:
    void paint();
    std::size_t link_len_ K2_BSS_INIT(0);
    int version_ K2_BSS_INIT(0), px_ K2_BSS_INIT(0), quiet_ K2_BSS_INIT(0), n_ K2_BSS_INIT(0);
    unsigned encodes_ K2_BSS_INIT(0);
    // The symbol the last paint left in the scratch arena: reused while no other lease came in between (scratch::epoch), so
    // a screenshot's 240 one-row strips encode once. code_n_ 0: none.
    std::uint32_t code_epoch_ K2_BSS_INIT(0);
    std::uint16_t code_key_ K2_BSS_INIT(0);
    std::uint8_t code_n_ = 0;
    bool painted_ = false;
};

}  // namespace k2
