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
// The PD Spec tool page and the remote (Cmd::PdSpec) start a run with start() / start_waiting() and read it with status() /
// result_read() / cancel().
#pragma once

#include <array>
#include <cstddef>
#include <cstdint>
#include "k2/core/strpack.hpp"
#include "k2/core/bss_zero.hpp"
#include <optional>
#include <span>

#include "k2/chargertest/provenance.hpp"
#include "k2/chargertest/spec_tool.hpp"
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
    bool limit_present() K2_ENV_OVERRIDE;   // the cable limit stage's identity (engine.hpp)
    bool limit_asked() K2_ENV_OVERRIDE;
    explicit PdSpecSession(UiContext& c) : ctx_(c) {}

    // Starts a run of the families in `families` (the family mask, pdspec kFam*; 0 = all) with the options in `opts` (pdspec::kOptFull20);
    // the caller has done any confirming. Ok = running; anything else = refused, nothing changed (a previous result stays).
    pdspec::StartResult start(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts = 0);
    // The tool's START. A charger already up (caps read) is start(); with nothing on the line it presents the Rd and waits for VBUS and
    // the caps as the charger test's Waiting does (waiting() until the run starts or the wait gave up; last_start() then names why),
    // then starts. Ok = running or waiting. cancel() / wait_abort() end a wait with nothing started: the Rd goes back.
    // A charger whose list differs from its card's last one (same cable lane: plain and 5 A together, each OEM spoof its own) is not started: the session holds with the Rd, the cable and the
    // run ownership kept (list_held()), list_warning() says what changed, and list_continue() (Start anyway) / list_abort() (Cancel, cancel(),
    // the page's BACK) answer it. A START while the list warning holds goes past it.
    pdspec::StartResult start_waiting(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts = 0);
    bool list_held() const { return warn_hold_; }
    const report_card::ListWarn& list_warning() const { return warn_; }
    void list_continue(std::uint32_t now_ms);
    void list_abort();
    // The cable the next run presents (pdspec::kPick*: Off, 3 A, 5 A, EPR, a vendor's identity; 0 = EPR). A spoof choice is armed through
    // the charger test's own path (CableIdentityList::present) at the START and taken off at the end of the run.
    void set_cable(std::uint8_t pick) { cable_pick_ = pick; }
    std::uint8_t cable_pick() const { return cable_pick_; }
    bool waiting() const { return waiting_ || vid_hold_; }
    void wait_abort();
    std::uint32_t wait_total_ms() const { return wait_total_; }
    std::uint32_t wait_left_ms(std::uint32_t now_ms) const {   // the give-up clock (a retry's Rd-off reads empty)
        const std::uint32_t spent = now_ms - wait_t0_;
        return wait_.paused() || spent >= wait_total_ ? 0 : wait_total_ - spent;
    }
    std::uint8_t last_start() const { return last_start_; }   // pdspec::StartResult of the last start() / start_waiting()
    std::uint16_t run_no() const { return run_no_; }           // counts the started standalone runs (the page's "result seen" marker)
    // The run ends at the next poll: the keep-alives come back, the Rd is on and the source is released to 5 V first. No-op when
    // nothing runs.
    void cancel();
    [[gnu::noinline]] void poll(std::uint32_t now_ms);
    // The finished run's save, one flash write a call at most (the card, the section, the caps it owes, the run file): the main loop's
    // flash step calls it on a quiet pass no other writer took. True when it touched the flash (the later writers wait a pass).
    // may_write false: no write this pass (the link is not quiet, another writer took the pass); the give-up clock still runs.
    [[gnu::noinline]] bool save_poll(std::uint32_t now_ms, bool may_write);

    bool running() const { return engine_ && engine_->running(); }
    bool active() const { return running() || waiting_ || vid_hold_ || warn_hold_ || seg_next_ || unl_next_; }
    bool unlocks() const { return unl_on_; }
    // One row per run of the START (a list change or a presentation made several): what the list-of-runs page shows. The last row is the run in
    // RAM (its Results); an earlier one is read from its card (run_card, 0 = not saved).
    struct RunRow {
        std::uint32_t id = 0;       // the list the run stood on (list_epoch.hpp list_id)
        std::uint16_t card = 0;     // its card once the next run began (the last row reads card_no_ while it is the run in RAM)
        std::uint16_t score = 0;
        std::uint16_t fails = 0;
        std::uint8_t v = 0, a50 = 0;   // the highest fixed offer: volts, amps in 50 mA
        std::uint8_t flags = 0;        // kRowPps, kRowAvs, kRowSame
        std::uint8_t ref = 0;          // kRowSame: the row (1-based) that judged this list
        std::uint8_t stop = 0;         // pdspec::Stop
        std::uint8_t pass = 0;         // the presentation
    };
    static constexpr std::uint8_t kRunRows = 8, kRowPps = 1, kRowAvs = 2, kRowSame = 4;
    int run_rows() const { return n_rows_; }
    const RunRow& run_row(int i) const;
    std::uint16_t run_card(int i) const;
    bool between() const { return seg_next_ || unl_next_; }   // the START goes on in its next run
    // Between two runs of a START, waiting only for the finished run's save (nothing on the wire): the flash gate lets that save write.
    bool save_gap() const { return between() && !running() && !waiting_ && !vid_hold_ && !warn_hold_; }
    std::uint8_t unlock_pass() const { return unl_pass_; }
    // A run ended because the source's list changed (a finished segment): its save is under way and the next segment, on the new list,
    // starts when it is done (the same card, only what the group has not judged). seg_next_ keeps the line, the Rd and the cable meanwhile.
    bool segment_pending() const { return seg_next_; }
    // A finished run whose result the tool page can show (not a dropped one).
    bool result_ready() const { return engine_ && engine_->finished(); }
    bool self_supplied() const;   // the K2 is fed by the source under test (a run is refused)
    const pdspec::Engine* engine() const { return engine_ ? &*engine_ : nullptr; }
    // A charger test or PD Stress took the borrowed point buffer: a finished standalone result is dropped.
    void yield_record();
    // The result blob (pdspec/result.hpp) from byte `off`; 0 when there is no result or `off` is past the end.
    std::size_t result_read(std::size_t off, std::span<std::uint8_t> out) const;
    std::uint16_t blob_len() const;
    // This build and the cable the charger saw, as the blob's tail and the card's section carry it.
    void prov_now(std::span<std::uint8_t, provenance::kBytes> out) const;
    // The finished run as a PdSpec share record (qrshare_records.hpp pdspec()) into `out`; its length, 0 when there is no result or it does not fit.
    std::size_t share_record(std::span<std::uint8_t> out) const;

    // The status the remote op serves.
    enum class State : std::uint8_t { Idle, Running, Finished };
    struct Status {
        State state = State::Idle;
        std::uint8_t stop = 0;                 // pdspec::Stop
        std::uint8_t start = 0;                // pdspec::StartResult of the last start() call
        std::uint8_t family = 0, item = 0, items = 0, families = 0;
        std::uint8_t fails = 0, passes = 0, skips = 0;
        std::uint8_t flags = 0;                // bit0: the end-of-run 5 V restore was not confirmed; bit1: waiting for the charger (state reads Idle);
                                               // bit3: START re-attached the charger to present the cable; bits4-6: why the cable was not presented (kCableWhy*)
        std::uint16_t score = 0, elapsed_s = 0, blob_len = 0;
        std::uint8_t save = 0;                 // kSave* below: what became of the finished run on its card
        std::uint8_t seen = 0;                 // Same: how often the stored run's outcome was seen (saturates at 255)
        std::uint8_t chained = 0;              // retired 2026-12-19 (Then PD Spec left): written 0; older firmware: bit0 chained, bits1-3 the outcome
    };
    // The status's save byte (remote PD_SPEC status): none, pending, saved, same as the saved run (counted, not stored), summary only
    // (older firmware: a card with no charger test kept no full run; retired 2026-12-19, never sent), failed (nothing saved), partial (the section only: the
    // run file was refused for room, or gave up / lost).
    static constexpr std::uint8_t kSaveNone = 0, kSavePending = 1, kSaveSaved = 2, kSaveSame = 3, kSaveSummary = 4, kSaveFailed = 5,
                                  kSavePartial = 6, kSaveKept = 7;
    Status status(std::uint32_t now_ms) const;
    static constexpr std::uint8_t kCableWhyNotShown = 7;   // status bits4-6 beyond emkra::Refuse: no such cable / source attached

    // The finished run's section on the charger's card (report_card::hw::spec_card / spec_section): a Done run is saved from save_poll() once the card store
    // may write (the link quiet; tried for kSaveGiveUpMs), a stopped or faulted one is not (its cells are partial). Pending = waiting for
    // the store, Saved, Failed = refused or gave up. None = no run to save (or the result is gone). The full run (the result blob) follows
    // the section into the card's run file (report_card::hw::put_run): RunPending = the section is in, the file waits for the store;
    // Partial = the section is in, the file was refused (storage full) or the result went first. Only a card a charger test made keeps
    // the full run: Summary = the section is in, the card has no charger test. A card whose stored run has this run's outcome
    // (pdspec::same_agg on every check) is not written: Same, its seen count bumped (seen()). A run of a part of the families is not
    // written over a card's run of all of them (pdspec::fam_keeps): Kept, the run is in RAM only.
    enum class Save : std::uint8_t { None, Pending, Saved, Failed, RunPending, Partial, Same, Kept };
    Save save() const { return save_; }
    bool run_full() const { return run_full_; }   // Partial because the volume had no room (else: refused, gave up, result gone)
    std::uint16_t seen() const { return seen_; }  // Same: how often the stored run's outcome was seen, this run included
    std::uint16_t card_no() const { return card_no_; }   // the card the section is on, once Saved

    // The line for the footer of the page that is up; nullptr when no run goes on. Info tone.
    const char* footer() const { return foot_.c_str()[0] ? foot_.c_str() : nullptr; }
    const char* busy_reason() const { return active() ? K2_P("PD Spec on. Stop it") : nullptr; }
    // Another tool on the ports, which start() refuses (nullptr = free). The holds and the contract a run makes itself do not count.
    const char* foreign_busy() const;

private:
    friend class pdspec::Engine;
    // pdspec::Env
    std::span<std::uint8_t> record_pool() K2_ENV_OVERRIDE { return pool_; }
    std::span<std::uint8_t> probe_pool() K2_ENV_OVERRIDE { return probes_; }
    pdspec::Snapshot snapshot() K2_ENV_OVERRIDE;
    const pd::SourceCaps& caps() K2_ENV_OVERRIDE;
    std::uint32_t cap_mv() K2_ENV_OVERRIDE { return ctx_.cap_mv; }
    bool epr_proof() K2_ENV_OVERRIDE;
    pd::Err request(const pd::Choice& c) K2_ENV_OVERRIDE;
    void release() K2_ENV_OVERRIDE;
    bool hard_reset() K2_ENV_OVERRIDE;
    void rd_off(bool off) K2_ENV_OVERRIDE;
    void keepalive_silence(pdspec::Silence s) K2_ENV_OVERRIDE;
    pd::Err ask_pps_status() K2_ENV_OVERRIDE;
    pd::Revision source_revision() K2_ENV_OVERRIDE;
    pd::Err ask_revision() K2_ENV_OVERRIDE;
    const pd::SourceCaps* epr_list() K2_ENV_OVERRIDE;
    pd::Err ask_epr_list() K2_ENV_OVERRIDE;
    bool epr_list_pending() K2_ENV_OVERRIDE;
    std::uint8_t epr_avs(pd::Pdo& out) K2_ENV_OVERRIDE;
    std::uint8_t ext_pdp_w(bool epr) K2_ENV_OVERRIDE;
    bool sce_heard() K2_ENV_OVERRIDE;
    pd::Err ask_sce() K2_ENV_OVERRIDE;
    bool caps_gated() K2_ENV_OVERRIDE;
    bool cable_quiet() K2_ENV_OVERRIDE;
    bool settle_busy() K2_ENV_OVERRIDE;
    void on_settled(const pd::SourceCaps& list, std::uint16_t busy_ms) K2_ENV_OVERRIDE;
    pd::Err ask_caps() K2_ENV_OVERRIDE;
    bool cable_read() const;               // the source read the cable this START presented
    bool fresh_poll(std::uint32_t now);    // the wait's Get_Source_Cap (caps_gated): true = still asking
    bool cable_5a() K2_ENV_OVERRIDE;
    pdspec::Cable cable() K2_ENV_OVERRIDE;
    bool caps_after_skedb() K2_ENV_OVERRIDE;
    bool capture_start(std::uint32_t post_us) K2_ENV_OVERRIDE;
    bool capture_frozen() K2_ENV_OVERRIDE;
    pdspec::Edges capture_edges(std::uint32_t from_us) K2_ENV_OVERRIDE;
    pdspec::TransitionOut capture_transition(const pdspec::TransitionIn& in) K2_ENV_OVERRIDE;
    pdspec::StepOut capture_step(const pdspec::StepIn& in) K2_ENV_OVERRIDE;
    void capture_stop() K2_ENV_OVERRIDE;
    void capture_label(std::uint8_t pos, std::uint16_t mv, std::size_t row, bool pass) K2_ENV_OVERRIDE;
    void on_item(pdspec::Family f, std::uint8_t idx, std::uint8_t total) K2_ENV_OVERRIDE;
    void on_note(const char* why) K2_ENV_OVERRIDE;
    void on_hold(std::uint8_t pos, std::uint16_t mv, std::int32_t spread_mv, std::uint32_t ms) K2_ENV_OVERRIDE;
    void on_shape(std::uint8_t pos, std::uint8_t cls, std::int32_t res_mv, std::uint16_t flat, std::int32_t jump_mv, std::int32_t gain_e4,
                  std::int32_t offset_mv) K2_ENV_OVERRIDE;
    void on_toggle(const pdspec::Toggle& t) K2_ENV_OVERRIDE;
    void on_unheld(std::uint8_t pos, std::uint16_t n) K2_ENV_OVERRIDE;
    void on_span(const pdspec::UdSpan& u) K2_ENV_OVERRIDE;
    void on_hit(bool updown, std::uint8_t pos, std::int32_t req_mv, std::int32_t size_mv, bool kept) K2_ENV_OVERRIDE;
    void on_resume(std::uint8_t pos, std::uint16_t mv, std::uint8_t n) K2_ENV_OVERRIDE;
    void on_caps(pdspec::CapsEv ev, pd::CapsFault why, std::uint8_t pos) K2_ENV_OVERRIDE;
    void on_settle(std::uint8_t lists, std::uint16_t ms) K2_ENV_OVERRIDE;
    void on_finish(pdspec::Stop why) K2_ENV_OVERRIDE;
    pdspec::Judged* judged() K2_ENV_OVERRIDE { return &judged_; }
    pdspec::LoopStall loop_stall() K2_ENV_OVERRIDE;
    void loop_stall_reset() K2_ENV_OVERRIDE;

    pdspec::StartResult start_run(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts);
    void begin_start(std::uint8_t opts);
    void drop_engine();                    // the engine and the store pieces lent to it
    bool other_test() const;               // a charger test or a stress run has the line and the lent store
    bool saving() const { return save_ == Save::Pending || save_ == Save::RunPending || trim_owed_; }
    bool save_over(std::uint32_t now_ms);
    void seg_poll(std::uint32_t now_ms);   // the next segment, once the finished one is saved
    void seg_release();                    // the line and the cable given back (the run's end, or a segment that cannot go on)
    pdspec::StartResult run_now(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts);      // start() without the run reset
    pdspec::StartResult wait_start(std::uint16_t families, std::uint32_t now_ms, std::uint8_t opts);   // start_waiting() without the run reset
    std::uint8_t pick() const { return unl_on_ ? kUnlPicks[unl_pass_] : cable_pick_ ? cable_pick_ : pdspec::kPickEpr; }
    specsec::ToolMeta meta() const;   // what the run was set up with and heard (the card's trailer, the share record's header)
    // The picked cable as the source will see it (arms the spoof). A Ra mode that would detach an attached source only arms with
    // may_detach (start_waiting: it waits for the re-attach); a spoof that cannot be presented runs as Off does (cable_real), id kCableRefused.
    void present_cable(bool may_detach);
    void cable_real(std::uint8_t id);   // the physical cable's e-marker when one was read, else a 3 A / 20 V one, under this id
    pdspec::StartResult refuse_cable(bool detached);   // a warm START whose cable cannot be presented: refused, with a toast and the reason
    bool spoofed() const { return cable_id_ >= pdspec::kCable5A && cable_id_ <= pdspec::kCableVendor; }   // an identity this tool presented
    void drop_cable();      // the spoof this tool armed goes off again (a charger that read it is detached: forget_cable)
    void forget_cable();    // the charger read the presented cable: the K2 detaches it, the gap's plain attach makes it read the K2's own
    void reattach_if_dark();   // a warm wait ended and the source it re-attached is still dark: the plain Rd attach brings it back (after the Rd-off gap)
    void dark_gap_poll(std::uint32_t now);
    // The warm START emulates a fresh plug: Warm = the Ra and the spoof armed and the Rd off for kRdOffGapMs, Check = the Rd back, the
    // source has kStartCableReadMs to send its SOP' request (then one Hard Reset: Cable). For a source the K2 left dark (a power bank),
    // bounded to one plain wake and one Hard Reset: Gap = Ra and Rd off for kRdOffGapMs, Plain = the Rd as `pd attach` presents it
    // until the 5 V contract is back, Cable = the Ra armed on the attached source and a Hard Reset sent, its SOP' request awaited.
    // None = the ordinary wait.
    enum class Wake : std::uint8_t { None, Warm, Check, Gap, Plain, Cable };
    void wake_plain(std::uint32_t now);
    bool cable_rearm(std::uint32_t now);      // false = refused (the cable ends refused), true = the Hard Reset is out
    bool list_hold(std::uint8_t cls, std::uint16_t families, std::uint8_t opts, bool after_wait);   // the list check before a start: true = held, nothing starts
    void wait_release();                      // the wait's (or the hold's) claims go: run owner, Rd, cable, a dark source re-attached
    void wait_refused();                      // the start after a wait was refused: give the line back
    void wait_give_up_up();                   // a warm wait that ended refused while the source it disturbed is up: Ra off, Rd and contract kept
    bool cable_read_poll(std::uint32_t now);  // true = the window is over, the wait goes on
    void cable_refused(bool unasked);
    void wait_restart(std::uint32_t now);
    bool started() const { return engine_ && (engine_->running() || engine_->finished()); }
    void update_footer();
    void wait_poll(std::uint32_t now_ms);
    bool vid_poll(std::uint32_t now_ms);        // START's VID read: true while it reads
    void vid_hold_poll(std::uint32_t now_ms);   // the no-wait START held for it: the list check and the run once it is in
    bool save_step(std::uint32_t now_ms, bool may_write);   // save_poll's work, one flash step
    [[gnu::noinline]] bool try_save(std::uint32_t now_ms);   // Pending: the card (when new), then the section; true: touched the flash
    bool try_save_run(std::uint32_t now_ms);   // RunPending: the result blob into the card's run file
    // The run file of card `no` holds this run's outcome (the same blob form, every check within pdspec::same_agg).
    [[gnu::noinline]] bool same_as_saved(std::uint16_t no) const;
    // The list fingerprint the kept PD Spec run of card `no` ran on (its blob's fp tail), 0 when none.
    static std::uint32_t saved_run_fp(std::uint16_t no);
    // The charger's identity and manufacturer text as the run starts (and the vendor, once the run has heard it): what the card is made
    // from, as the charger test takes it at START. At the save the run's resets have cleared the info and moved the PDO0 flags.
    [[gnu::noinline]] void note_identity(bool first);

    // The unlock passes (opts kOptUnlocks): the same START presents the plain cable, the EPR spoof and the Xiaomi 6 A cable in turn
    // (the user: the Xiaomi and OnePlus identities exclude each other and OnePlus unlocks nothing over PD, so OnePlus is not one). Each
    // is a real re-attach through the Ra mode; the lists a presentation brings are epochs of its pass (Judged), one already judged is skipped.
    static constexpr std::uint8_t kUnlPasses = 3;
    static constexpr std::uint8_t kUnlPicks[kUnlPasses] = {pdspec::kPickOff, pdspec::kPickEpr, pdspec::kPickBuiltin + 2};
    void unl_poll(std::uint32_t now_ms);
    void note_run_row(const pdspec::Engine& e, pdspec::Stop why);
    // A run of a START several runs make (a list change or a presentation split it): its blob carries the segment tag, its save the
    // own-list card.
    bool group_run() const { return engine_->continues() || judged_.seg > 0 || judged_.pass > 0 || unl_on_; }
    std::uint16_t saved_card() const;
    void row_card();
    void unl_reset() { unl_on_ = false; unl_next_ = false; unl_pass_ = 0; }

    // --- Hot 1-byte flags/enums in offset 4..31 (16-bit Thumb ldrb/strb after 4 B vptr) ---
    bool waiting_ K2_BSS_INIT(false);
    bool vid_hold_ K2_BSS_ZERO;            // a START with no wait, held for the VID read alone; vid_cls_: its list check's cable class
    bool warn_hold_ K2_BSS_INIT(false), warn_wait_ K2_BSS_INIT(false);   // the list warning holds / it came after a wait (the Rd is ours)
    bool seg_next_ K2_BSS_ZERO;            // the finished run ended on a list change: the next segment follows its save
    bool unl_on_ K2_BSS_ZERO;
    bool unl_next_ K2_BSS_ZERO;            // the pass just ended; the next presentation starts after its save
    std::uint8_t unl_pass_ K2_BSS_ZERO;
    Save save_ K2_BSS_INIT(Save::None);
    Wake wake_ K2_BSS_INIT(Wake::None);
    bool capture_refused_ K2_BSS_ZERO;    // capture_start was refused in this run (logged once)
    bool captured_ K2_BSS_INIT(false);     // the capture is ours (armed by capture_start, not yet stopped)
    bool rd_away_ K2_BSS_INIT(false);      // the detach gap is open (rd_off(true) without the matching rd_off(false))
    bool cancel_asked_ K2_BSS_INIT(false);
    std::uint8_t last_start_ K2_BSS_INIT(0);        // pdspec::StartResult of the last start() call
    // The pick, then what the run presents (pdspec::Cable, limits in 50 mA / V; every START writes them before a read).
    std::uint8_t cable_pick_ K2_BSS_INIT(0), cable_id_ K2_BSS_INIT(0), cable_ma50_ K2_BSS_INIT(0), cable_v_ K2_BSS_INIT(0);
    // The wait for the charger (start_waiting): the charger test's Waiting state.
    bool wait_warm_ K2_BSS_INIT(false), wait_woken_ K2_BSS_INIT(false);   // it re-attached a live source (the K2 took it off its Rd) / the wake went out
    bool wait_hr_ K2_BSS_INIT(false);      // the Hard Reset for the cable went out (one per START, plus the wake's)
    bool wait_no_pd_ K2_BSS_ZERO;          // at START the link had settled on "source never offered PD", no caps held: no Hard Reset for the cable
    // START's VID read (vid_read_start, the charger test's): the card is keyed by the charger's VID:PID (user 2026-12-13), and a re-attach
    // forgets what was decoded. 0 not asked, 1 reading, 2 done (wait_start clears it).
    std::uint8_t vid_read_ K2_BSS_ZERO;
    std::uint8_t vid_cls_ K2_BSS_ZERO;
    bool cable_own_ K2_BSS_ZERO;           // this tool armed the spoof
    bool cable_shown_ K2_BSS_ZERO;         // present_cable armed an identity this START (Ra and spoof on)
    bool limit_on_ K2_BSS_ZERO;            // limit_present put the K2's 3 A identity on (until drop_cable)
    bool prov_kept_ K2_BSS_ZERO;           // ... and took save_prov_ before it: the provenance is the run's cable, not that one
    ctcable::Choice lim_back_ K2_BSS_ZERO; // the identity the user had armed before it (Off = none)
    bool forget_ K2_BSS_ZERO;              // the gap_ is forget_cable's: its attach goes out on a live source too
    // The rows live in ui_pdspec.cpp's own state (one resident session): the Ui object keeps its member offsets, which the selftest
    // image's inlining of Ui::repaint depends on (gate step 12).
    std::uint8_t n_rows_ K2_BSS_ZERO;
    std::uint8_t foot_fam_ K2_BSS_INIT(0), foot_item_ K2_BSS_INIT(0), foot_items_ K2_BSS_INIT(0), foot_kind_ K2_BSS_INIT(0);

    // --- Hot 32-bit/16-bit fields in offset 32..124 (16-bit Thumb ldr/str) ---
    UiContext& ctx_;
    std::uint32_t run_id_ K2_BSS_INIT(0);           // the live capture's run id: uptime ms at START (transcap::Tag)
    std::uint32_t wait_t0_ K2_BSS_INIT(0), wait_pause_until_ K2_BSS_INIT(0), wait_total_ K2_BSS_INIT(0);   // pause: the cable-read window
    std::uint32_t fresh_rx_ K2_BSS_INIT(0);         // fusb302::caps_count() after fresh_'s answer: the engine's START ask is not sent again
    std::uint32_t wake_req0_ K2_BSS_INIT(0);        // emk_spoof::requests() when the Hard Reset went out / the warm gap ended
    std::uint32_t vid_t0_ K2_BSS_ZERO;
    std::uint32_t cable_req0_ K2_BSS_INIT(0);       // emk_spoof::requests() when the identity went on: more = the charger read it
    std::uint32_t save_t_ K2_BSS_INIT(0);           // the first save try's poll time (the give-up clock; 0 = not tried yet)
    K2_BSS_OBJ(std::span<std::uint8_t>, pool_);      // borrowed from ChargerTestSession
    K2_BSS_OBJ(std::span<std::uint8_t>, probes_);    // its bytes past the record pool (pdspec::ProbeState)
    std::uint16_t run_no_ K2_BSS_INIT(0);
    std::uint16_t wait_families_ K2_BSS_INIT(0);
    std::uint16_t seg_fam_ K2_BSS_ZERO;            // with seg_opts_: what the segment's START asked (the next one asks the same)
    std::uint16_t card_no_ K2_BSS_INIT(0);
    std::uint16_t save_passes_ K2_BSS_ZERO;        // passes that wrote, for the save's end line
    std::uint16_t seen_ K2_BSS_INIT(0);

    // --- Remaining compact fields ---
    std::uint8_t wait_opts_ K2_BSS_INIT(0);
    std::uint8_t seg_opts_ K2_BSS_ZERO;
    bool keyed_ K2_BSS_ZERO;               // id_ was taken again from the settled start list (the first settle window)
    bool reattach_ K2_BSS_ZERO;            // this START detached the charger itself to present the cable (status bit3)
    bool cable_unasked_ K2_BSS_ZERO;       // the charger never asked the presented cable (cable_refused): Cable::unasked, until drop_cable
    std::uint8_t cable_why_ K2_BSS_ZERO;   // why the cable was not presented: emkra::Refuse 1..6, kCableWhyNotShown (status bits4-6)
    bool run_full_ K2_BSS_INIT(false);
    bool card_in_ K2_BSS_ZERO;             // Pending: the section's card is found or made (card_no_), the section comes next
    bool trim_owed_ K2_BSS_ZERO;           // the caps the saved section or run file may owe (report_card::hw::trim_step)
    bool v6_said_ K2_BSS_ZERO;             // the version 6 fallback was logged once this save
    std::uint8_t cable_cls_ K2_BSS_INIT(0);   // the cable class of the run (report_card::kCls*)
    std::uint8_t num_pdos_ K2_BSS_INIT(0);    // the length of its source list
    char mfr_[13] K2_BSS_ZERO;             // the charger's manufacturer text
    K2_BSS_OBJ(report_card::Identity, id_);                                 // the charger of the run (note_identity)

    // --- Medium structs & buffers ---
    K2_BSS_OBJ(report_card::ListWarn, warn_);   // what differs (12 B)
    // The Rd-off gap before a plain attach: the retry's, the plain wake's, and a dark give-up's (it outlives the wait).
    pd::RdGap gap_;
    pd::StartWait wait_;                   // the VBUS wait, the scan pace and the one retry (the plain wake stands in for it: mark_retried)
    // Latched when the run ends: a stepped write is made again each pass from the same inputs (report_card::hw::Scope).
    K2_BSS_OBJ(report_card::Context, save_cx_);                             // a new card's fw, boots, uptime
    std::array<std::uint8_t, provenance::kBytes> save_prov_ K2_BSS_ZERO;   // the section's provenance (prov_now)
    StrBuf<28> foot_;
    // fresh_: the wait's Get_Source_Cap once the source read the presented cable (fresh_poll). list_: the list the run saw (id_.list
    // points at it), cls filled from cable_cls_ at the save. judged_: what the runs of this START have judged (list_epoch.hpp).
#ifdef __arm__
    union { pd::CapsAsk fresh_; };                  // all-zero default state (.bss already zeroed)
    union { report_card::ListTag list_; };          // all-zero default state (.bss already zeroed)
    union { pdspec::Judged judged_; };              // all-zero default state (.bss already zeroed)
#else
    pd::CapsAsk fresh_{};
    report_card::ListTag list_ K2_BSS_ZERO;
    pdspec::Judged judged_{};
#endif

    // --- Largest member last so every session scalar/struct stays within 16-bit / #imm12 offsets ---
    std::optional<pdspec::Engine> engine_;
};

}  // namespace k2
