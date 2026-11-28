// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Spec Check, resident half: binds the pure engine (k2/pdspec/engine.hpp) to the K2. It owns the engine (and with it the result),
// never draws (the Ui reads footer() for the one line a run puts on whatever page is up) and lives in Ui for as long as the K2 runs,
// so a run goes on while any page is shown and its result stays readable afterwards. Built with K2_PDSPEC=1 only.
//
// The seam: Env::request is fusb302::sink_request (the sink's own guards stay in force: the TX-OK gate, the monitor ceiling, one
// Request at a time), the snapshot is fusb302::sink_status() plus the monitor's latest VBUS (vbus_fast_mv), the capture is the
// transition recorder (k2/pd/transcap.hpp: armed and triggered with the step's own post window, analysed in place with the
// k2/pdspec/analyze.hpp templates once frozen), the Hard Reset is fusb302::sink_hard_reset, the detach gap rd_glitch_begin/end and
// the keep-alive silence fusb302::sink_keepalive_silence (bounded by the sink itself).
//
// Reboot safety: a K2 powered by the source under test (fed through the A port, or a boot-pinned Rd) is refused at start, so the
// run never cuts its own supply. A K2 that reboots anyway (a crash, the reboot chord) comes up passive: a plain boot presents no Rd,
// the source sees a detach and drops VBUS to vSafe0V; nothing of the run resumes (no journal), the result is lost.
//
// Two users. The charger test's Deep level runs the engine as its PD spec section (start_in_test(), engine_for_test(), cancel():
// the test owns Rd and the run, this session adds nothing visible). The remote (Cmd::PdSpec) starts a standalone run with start()
// and reads it with status() / result_read() / cancel().
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "k2/core/strpack.hpp"
#include "k2/core/bss_zero.hpp"
#include <optional>
#include <span>

#include "k2/pdspec/engine.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_pages.hpp"

namespace k2 {

// The footer a run puts on the page that is up, 8 px a character in 220 px: every form must fit (the widest family, two-digit counts).
inline constexpr const char* kPdSpecFooters[] = {
    K2_P("PD Spec: Transitions 56/56"),
    K2_P("PD Spec: PPS/AVS 16/16"),
    K2_P("PD Spec: stopping"),
};
static_assert(all_fit_p(kPdSpecFooters, 8, 220), "a PD Spec Check footer is wider than the footer band");

inline constexpr std::uint32_t kSaveGiveUpMs = 60000;

class PdSpecSession final : private pdspec::Env {
public:
    explicit PdSpecSession(UiContext& c) : ctx_(c) {}

    // Starts a run of the families in `families` (a bit per pdspec::Family, 0 = all) with the options in `opts` (pdspec::kOptFull20);
    // the caller has done any confirming. Ok = running; anything else = refused, nothing changed (a previous result stays).
    pdspec::StartResult start(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts = 0);
    // The tool's START. A charger already up (caps read) is start(); with nothing on the line it presents the Rd and waits for VBUS and
    // the caps as the charger test's Waiting does (waiting() until the run starts or the wait gave up; last_start() then names why),
    // then starts. Ok = running or waiting. cancel() / wait_abort() end a wait with nothing started: the Rd goes back.
    pdspec::StartResult start_waiting(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts = 0);
    bool waiting() const { return waiting_; }
    void wait_abort();
    std::uint32_t wait_total_ms() const { return wait_total_; }
    std::uint32_t wait_left_ms(std::uint32_t now_ms) const {   // the give-up clock (a retry's Rd-off reads empty)
        const std::uint32_t spent = now_ms - wait_t0_;
        return wait_paused_ || spent >= wait_total_ ? 0 : wait_total_ - spent;
    }
    std::uint8_t last_start() const { return last_start_; }   // pdspec::StartResult of the last start() / start_waiting()
    std::uint16_t run_no() const { return run_no_; }           // counts the started standalone runs (the page's "result seen" marker)
    // The charger test's Deep section: the families of specsec::kFamilyMask, no options, started INSIDE a test run: the test owns the
    // ports (no foreign-busy check), the run's Rd and the run-owner flag, so neither is taken or given back here and no footer is shown.
    // The engine stays readable through engine_for_test() until another run replaces it. run_id: the charger-test run whose moves
    // test_move() handed over (its engine and covered APDOs are kept; another run, or 0, starts from nothing). epr_avs: the EPR AVS APDO
    // the run met at epr_pos (pdspec::Env::epr_avs; nullptr = none).
    pdspec::StartResult start_in_test(std::uint32_t now_ms, std::uint32_t run_id = 0, const pd::Pdo* epr_avs = nullptr, std::uint8_t epr_pos = 0);
    // One PPS / AVS move of a Deep run before its stage (pdspec::MoveFlag bits). A recording capture is frozen now, a range row's
    // frozen one is taken as it is; the next poll() judges it into the run's engine. false = no capture to take, nothing waits.
    bool test_move(std::uint32_t run_id, const pdspec::ProgMove& mv, std::uint8_t flags, std::uint32_t now_ms);
    bool feeding() const { return feed_.pending; }
    const pdspec::Engine* engine_for_test() const { return test_run_ && engine_ ? &*engine_ : nullptr; }
    // The run ends at the next poll: the keep-alives come back, the Rd is on and the source is released to 5 V first. No-op when
    // nothing runs.
    void cancel();
    [[gnu::noinline]] void poll(std::uint32_t now_ms);

    bool running() const { return engine_ && engine_->running(); }
    bool active() const { return running() || waiting_; }
    // A finished standalone run whose result the tool page can show (a Deep run's engine or a dropped result is not one).
    bool result_ready() const { return engine_ && !test_run_ && engine_->finished(); }
    bool self_supplied() const;   // the K2 is fed by the source under test (a run is refused)
    const pdspec::Engine* engine() const { return engine_ ? &*engine_ : nullptr; }
    // A charger test or PD Stress took the borrowed point buffer: a finished standalone result is dropped.
    void yield_record();
    // The result blob (pdspec/result.hpp) from byte `off`; 0 when there is no result or `off` is past the end.
    std::size_t result_read(std::size_t off, std::span<std::uint8_t> out) const;
    std::uint16_t blob_len() const;

    // The status the remote op serves.
    enum class State : std::uint8_t { Idle, Running, Finished };
    struct Status {
        State state = State::Idle;
        std::uint8_t stop = 0;                 // pdspec::Stop
        std::uint8_t start = 0;                // pdspec::StartResult of the last start() call
        std::uint8_t family = 0, item = 0, items = 0, families = 0;
        std::uint8_t fails = 0, passes = 0, skips = 0;
        std::uint8_t flags = 0;                // bit0: the end-of-run 5 V restore was not confirmed
        std::uint16_t score = 0, elapsed_s = 0, blob_len = 0;
    };
    Status status(std::uint32_t now_ms) const;

    // The finished run's section on the charger's card (report_card::hw::put_spec): a Done run is saved from poll() once the card store
    // may write (the link quiet; tried for kSaveGiveUpMs), a stopped or faulted one is not (its cells are partial). Pending = waiting for
    // the store, Saved, Failed = refused or gave up. None = no run to save (or the result is gone).
    enum class Save : std::uint8_t { None, Pending, Saved, Failed };
    Save save() const { return save_; }
    std::uint16_t card_no() const { return card_no_; }   // the card the section is on, once Saved

    // The line for the footer of the page that is up; nullptr when no run goes on. Info tone.
    const char* footer() const { return foot_.c_str()[0] ? foot_.c_str() : nullptr; }
    const char* busy_reason() const { return active() ? K2_P("PD Spec: stop it") : nullptr; }
    // Another tool on the ports, which start() refuses (nullptr = free). The holds and the contract a run makes itself do not count.
    const char* foreign_busy() const;

private:
    // pdspec::Env
    std::span<std::uint8_t> record_pool() override { return pool_; }
    pdspec::Snapshot snapshot() override;
    const pd::SourceCaps& caps() override;
    std::uint32_t cap_mv() override { return ctx_.cap_mv; }
    bool epr_proof() override;
    std::uint8_t epr_avs(pd::Pdo& out) override { out = epr_avs_; return epr_pos_; }
    pd::Err request(const pd::Choice& c) override;
    void release() override;
    bool hard_reset() override;
    void rd_off(bool off) override;
    void keepalive_silence(pdspec::Silence s) override;
    pd::Err ask_pps_status() override;
    pd::Revision source_revision() override;
    pd::Err ask_revision() override;
    const pd::SourceCaps* epr_list() override;
    std::uint8_t ext_pdp_w(bool epr) override;
    bool cable_5a() override;
    bool caps_after_skedb() override;
    bool capture_start(std::uint32_t post_us) override;
    bool capture_frozen() override;
    pdspec::Edges capture_edges(std::uint32_t from_us) override;
    pdspec::TransitionOut capture_transition(const pdspec::TransitionIn& in) override;
    pdspec::StepOut capture_step(const pdspec::StepIn& in) override;
    void capture_stop() override;
    void on_item(pdspec::Family f, std::uint8_t idx, std::uint8_t total) override;
    void on_note(const char* why) override;
    void on_finish(pdspec::Stop why) override;
    void on_apdo(pdspec::Check c, const pdspec::Meas& m) override;

    pdspec::StartResult start_run(std::uint8_t families, std::uint32_t now_ms, std::uint8_t opts, bool in_test, std::uint16_t covered = 0,
                                  bool keep = false);
    bool started() const { return engine_ && (engine_->running() || engine_->finished()); }
    void feed_take(std::uint32_t now_ms);
    void feed_note(bool judged);
    void update_footer();
    void wait_poll(std::uint32_t now_ms);
    [[gnu::noinline]] void try_save(std::uint32_t now_ms);

    UiContext& ctx_;
    std::span<std::uint8_t> pool_ K2_BSS_ZERO;     // borrowed from ChargerTestSession when standalone (!test_run_)
    std::optional<pdspec::Engine> engine_;
    bool captured_ K2_BSS_INIT(false);              // the capture is ours (armed by capture_start, not yet stopped)
    bool rd_away_ K2_BSS_INIT(false);               // the detach gap is open (rd_off(true) without the matching rd_off(false))
    bool cancel_asked_ K2_BSS_INIT(false);
    bool test_run_ K2_BSS_INIT(false);              // the engine's run is the charger test's (start_in_test)
    std::uint8_t last_start_ K2_BSS_INIT(0);        // pdspec::StartResult of the last start() call
    std::uint16_t run_no_ K2_BSS_INIT(0);
    // The wait for the charger (start_waiting): the charger test's Waiting state.
    bool waiting_ K2_BSS_INIT(false), wait_retry_ K2_BSS_INIT(false), wait_paused_ K2_BSS_INIT(false);
    std::uint8_t wait_families_ K2_BSS_INIT(0), wait_opts_ K2_BSS_INIT(0);
    std::uint32_t wait_t0_ K2_BSS_INIT(0), wait_slow_ K2_BSS_INIT(0), wait_pause_until_ K2_BSS_INIT(0), wait_total_ K2_BSS_INIT(0);
    pd::VbusWait wait_;
    Save save_ K2_BSS_INIT(Save::None);
    std::uint16_t card_no_ K2_BSS_INIT(0);
    std::uint32_t save_t_ K2_BSS_INIT(0);           // when the run ended (the give-up clock)
    std::uint8_t foot_fam_ = 0xFF, foot_item_ = 0xFF, foot_items_ = 0xFF, foot_kind_ = 0xFF;
    StrBuf<28> foot_;
    // The moves of a Deep run before its stage (test_move): the one in flight, and per APDO position the sweep points offered and
    // judged; a sweep handed over (nearly) whole marks its APDO covered.
    struct Feed {
        pdspec::ProgMove mv K2_BSS_ZERO;
        std::uint32_t t K2_BSS_INIT(0);
        std::uint8_t flags K2_BSS_INIT(0);
        bool pending K2_BSS_INIT(false), release K2_BSS_INIT(false), last_ok K2_BSS_INIT(false);
    };
    Feed feed_ K2_BSS_ZERO;
    std::uint32_t fed_run_ K2_BSS_INIT(0);
    std::uint16_t covered_ K2_BSS_INIT(0);
    std::array<std::uint8_t, 16> sw_off_ K2_BSS_ZERO, sw_ok_ K2_BSS_ZERO;   // by APDO position (EPR AVS up to 11)
    pd::Pdo epr_avs_ K2_BSS_ZERO;                                            // start_in_test(): the run's EPR AVS APDO, for the engine's scan
    std::uint8_t epr_pos_ K2_BSS_INIT(0);
};

}  // namespace k2
