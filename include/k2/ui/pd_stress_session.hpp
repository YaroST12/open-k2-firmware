// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// PD Stress, resident half: binds the pure engine (k2/pdstress/engine.hpp) to the K2. It owns the engine, the journal image and the
// reboot-resume decision; it never draws (the Ui reads footer() for the one line a run puts on whatever page is up). It lives in Ui for
// as long as the K2 runs, like ChargerTestSession, so a run goes on while any page is shown and its result stays readable afterwards.
//
// The seam: Env::request is fusb302::sink_request (the sink's own guards stay in force), the snapshot is fusb302::sink_status() plus the
// monitor's latest VBUS, and the record buffer is lent by the charger test's deep-sweep point buffer (ChargerTestSession::claim_record),
// so the tool costs no second 1.3 KB of .bss. A charger test that starts afterwards takes the buffer back: a finished result is dropped
// then (has_result() turns false).
//
// A K2 powered by the charger under test (a pinned Rd, or fed through the A port) writes its journal at every sequence boundary on a quiet
// link and, after a reboot, resumes by itself once VBUS has been steady (pdstress/journal.hpp). It presents no Rd of its own: a resume
// needs the Rd the boot already has, and a host-powered K2 never journals (a charger cut does not reboot it).
//
// The Tools-page entry is PdStressPage (ui_pdstress_page.hpp, Menu::PdStress): it picks the sequences, the cycle scale and the pace,
// calls start() after a two-press confirm, reads engine() while a run goes on and the result blob afterwards (run_no() tells it which
// result the user has already saved or discarded). It only reads this class, apart from start() and cancel().
#pragma once

#include <cstddef>
#include <cstdint>
#include <memory>
#include "k2/core/bss_zero.hpp"
#include <span>
#include <utility>

#include "k2/pdstress/engine.hpp"
#include "k2/pdstress/journal.hpp"
#include "k2/pdstress/result.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_calc.hpp"
#include "k2/ui/ui_pages.hpp"
#include "k2/chargertest/charger_journal.hpp"

namespace k2 {

// The footer a run puts on the page that is up, 8 px a character in 220 px: every form must fit (worst case with two-digit counts).
inline constexpr const char* kPdStressFooters[] = {
    "PD Stress: seq 12 of 12",
    "PD Stress resuming",
    "PD Stress: stopping",
};
static_assert(all_fit(kPdStressFooters, 8, 220), "a PD Stress footer is wider than the footer band");

class PdStressSession final : private pdstress::Env {
public:
    // A boot that found a journal waits this long for the charger to come back before it gives the run up.
    static constexpr std::uint32_t kRestoreWaitMs = 60000;
    // The journal is written only when the PD link has been quiet this long (a flash write holds the main loop up to ~250 ms).
    static constexpr std::uint32_t kQuietMs = 300;

    PdStressSession(UiContext& c, ChargerTestSession& ct) : ctx_(c), ct_(ct) {}
    ~PdStressSession() { clear_slot(); }
    PdStressSession(const PdStressSession&) = delete;
    PdStressSession& operator=(const PdStressSession&) = delete;

    // Starts a run (the caller has done any confirming). Ok = running. NoMonitor / NoStore / Busy ... = refused, nothing changed.
    pdstress::StartResult start(const pdstress::Options& o, std::uint32_t now_ms);
    // The run ends at the next poll: the source is released to 5 V first, like the charger test's cancel. No-op when nothing runs.
    void cancel();
    void poll(std::uint32_t now_ms);

    // Called once from Ui::init: a journal of a run that never finished is loaded and waits for VBUS. `cancel` = BACK held at power-up:
    // the journal is dropped. True = a restore is pending.
    bool boot_restore(bool cancel, std::uint32_t now_ms);

    bool running() const { return engine_ptr() && engine_ptr()->running(); }
    bool restoring() const { return restore_ != Restore::None; }
    bool active() const { return running() || restoring(); }
    bool has_result() const { return slot_kind_ == SlotKind::Engine; }
    const pdstress::Engine* engine() const { return engine_ptr(); }
    // Which result has_result() holds: a new number (never 0) each time a run starts or resumes into a new engine. The page keeps
    // the number of the result the user saved or discarded, so it opens on the results only for one not dealt with yet.
    std::uint16_t run_no() const { return run_no_; }
    // The result blob (pdstress/result.hpp) from byte `off`; 0 when there is no result or `off` is past the end.
    std::size_t result_read(std::size_t off, std::span<std::uint8_t> out) const;
    // Elapsed run time: frozen when the run ended.
    std::uint32_t elapsed_ms(std::uint32_t now_ms) const;

    // The status the remote op and the shell serve (one place, so both say the same).
    enum class State : std::uint8_t { Idle, Restoring, Running, Finished };
    struct Status {
        State state = State::Idle;
        std::uint8_t stop = 0;                 // pdstress::Stop
        std::uint8_t start = 0;                // pdstress::StartResult of the last start() call
        std::uint8_t seq_idx = 0, seq_total = 0, seq_cur = 0;
        std::uint8_t reboots = 0;
        std::uint16_t transitions = 0;
        std::uint32_t elapsed_ms = 0;
        std::uint32_t score_cp = 0;
        std::uint16_t blob_len = 0;
    };
    Status status(std::uint32_t now_ms) const;

    // The line for the footer of the page that is up; nullptr when there is none (no run, restore not pending). Info tone.
    const char* footer() const { return foot_.c_str()[0] ? foot_.c_str() : nullptr; }
    // Why a charger test / identity / trigger must not start now (nullptr = free); the Ui folds it into busy_reason().
    const char* busy_reason() const;
    // A charger test took the point buffer: a finished result is dropped. The Ui calls this each tick.
    void yield_record();
    void drop_result();   // a finished result, if any: another tool is taking the buffer its record sits in

private:
    enum class Restore : std::uint8_t { None, Waiting };

    // pdstress::Env
    pdstress::Snapshot snapshot() override;
    const pd::SourceCaps& caps() override;
    std::uint32_t cap_mv() override { return ctx_.cap_mv; }
    bool epr_proof() override;
    const char* busy() override;
    pd::Err request(const pd::Choice& c) override;
    bool get_caps() override;
    bool soft_reset() override;
    void release() override;
    bool boundary_ok(std::uint32_t now_ms) override;
    void on_seq_start(pdstress::Seq s, std::uint8_t idx, std::uint8_t total, std::uint16_t steps) override;
    void on_seq_end(pdstress::Seq s, const pdstress::Counts& c, bool skipped) override;
    void on_event(pdstress::Seq s, pdstress::Event e, std::uint32_t detail) override;
    void on_note(const char* why) override;
    void on_finish(pdstress::Stop why) override;

    pdstress::StartResult start_run(const pdstress::Options& o, std::uint32_t now_ms);
    void restore_step(std::uint32_t now_ms);
    void drop_restore(const char* why);
    bool self_supplied() const;
    bool journaling() const { return journal_on_; }
    bool save_journal(std::uint32_t now_ms);
    pdstress::result::Info info(std::uint32_t now_ms) const;
    void update_footer();
    void next_run_no() { run_no_ = static_cast<std::uint16_t>(run_no_ + 1 ? run_no_ + 1 : 1); }

    enum class SlotKind : std::uint8_t { Empty, Engine, Image };
    union Slot {
        pdstress::Engine eng;
        pdstress::journal::Image img;
        Slot() {}
        ~Slot() {}
    };
    void clear_slot() {
        if (slot_kind_ == SlotKind::Engine) std::destroy_at(&slot_.eng);
        else if (slot_kind_ == SlotKind::Image) std::destroy_at(&slot_.img);
        slot_kind_ = SlotKind::Empty;
    }
    template <class... Args>
    pdstress::Engine& emplace_engine(Args&&... args) {
        clear_slot();
        std::construct_at(&slot_.eng, std::forward<Args>(args)...);
        slot_kind_ = SlotKind::Engine;
        return slot_.eng;
    }
    pdstress::journal::Image& emplace_img() {
        clear_slot();
        std::construct_at(&slot_.img);
        slot_kind_ = SlotKind::Image;
        return slot_.img;
    }
    pdstress::Engine* engine_ptr() { return slot_kind_ == SlotKind::Engine ? &slot_.eng : nullptr; }
    const pdstress::Engine* engine_ptr() const { return slot_kind_ == SlotKind::Engine ? &slot_.eng : nullptr; }

    UiContext& ctx_;
    ChargerTestSession& ct_;
    Slot slot_;                          // Engine and pending boot-restore Image never coexist
    SlotKind slot_kind_ K2_BSS_INIT(SlotKind::Empty);
    charger_journal::ResumeGate gate_;
    Restore restore_ K2_BSS_INIT(Restore::None);
    std::uint32_t restore_t0_ K2_BSS_INIT(0);
    bool journal_on_ K2_BSS_INIT(false);            // this run writes a journal (self-supplied K2, the store worked)
    bool cancel_asked_ K2_BSS_INIT(false);
    std::uint8_t last_start_ K2_BSS_INIT(0);        // pdstress::StartResult of the last start() call
    bool frozen_ K2_BSS_INIT(false);               // the run ended: elapsed_ms is fixed
    std::uint32_t frozen_ms_ K2_BSS_INIT(0);
    std::uint32_t last_now_ K2_BSS_INIT(0);
    std::uint16_t run_no_ K2_BSS_INIT(0);           // run_no()
    std::uint8_t footer_seq_ = 0xFF, footer_total_ = 0xFF, footer_kind_ = 0xFF;
    StrBuf<28> foot_;
};

}  // namespace k2
