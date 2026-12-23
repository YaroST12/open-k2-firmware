// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Link's "Ask for 5A/EPR offers" (and a Refresh with a spoof armed): the charger reads the cable only at an attach
// (docs/features/CHARGER_QUIRKS.md cable-look-at-attach), so the armed identity is presented by a re-attach with the Ra up, then the
// Ra goes and the survey reads the new contract. Pure sequencing; Ui::present_poll does the wire work for each act.
//   Gap      the Rd off and the CC path open for pd::kRdOffGapMs (a host-powered K2: the source sees a clean detach)
//   Wait     the Rd back (the re-read's attach): until the K2 holds a Ready contract, the re-read is over and the charger's SOP'
//            talk to the spoof has been quiet for kSopQuietMs, kPresentSettleMs more
//   Survey   the Ra is off, the Refresh survey reads the contract (caps, wire fields, EPR list)
// A comeback boot (a K2 the charger powers: it died in the gap) starts at Wait with the Ra already up.
#pragma once
#include <cstdint>

#include "k2/core/bss_zero.hpp"
#include "k2/pd/pd_ccmode.hpp"

namespace k2::pd {

inline constexpr std::uint32_t kPresentWaitMs = 10000;    // Rd back -> the contract: a source that needs longer has not read the cable
inline constexpr std::uint32_t kPresentSettleMs = 800;    // the contract held this long: the source's own follow-up traffic is over
inline constexpr std::uint32_t kPresentSurveyMs = 12000;  // the survey's own bound is shorter: a stuck one ends the read anyway

class PresentRead {
public:
    enum class Act : std::uint8_t { None, RdBack, Release, Done };
    struct In {
        std::uint32_t now = 0;
        bool ready = false;            // the K2's own Ready contract with caps (survey owns_contract)
        bool reread_running = false;   // the re-read that made the attach still holds the wire
        bool survey_running = false;
        bool sop_quiet = true;         // no SOP' message to the armed spoof for pd::kSopQuietMs (the charger's cable talk is over)
    };
    void begin_gap(std::uint32_t now) { ph_ = Ph::Gap; gap_.begin(now); t_ = now; timed_out_ = false; }
    void begin_wait(std::uint32_t now) { ph_ = Ph::Wait; t_ = now; settling_ = timed_out_ = false; }
    void cancel() { ph_ = Ph::Idle; gap_.cancel(); }
    bool active() const { return ph_ != Ph::Idle; }
    bool gap() const { return ph_ == Ph::Gap; }
    bool ra_phase() const { return ph_ == Ph::Gap || ph_ == Ph::Wait; }   // the Ra is up: the survey waits
    bool timed_out() const { return timed_out_; }                          // Release came from the wait's bound, not a contract

    Act step(const In& in) {
        switch (ph_) {
        case Ph::Idle: return Act::None;
        case Ph::Gap:
            if (!gap_.over(in.now)) return Act::None;
            gap_.cancel();
            begin_wait(in.now);
            return Act::RdBack;
        case Ph::Wait:
            if (in.ready && !in.reread_running && in.sop_quiet) {
                if (!settling_) { settling_ = true; ready_at_ = in.now; }
                if (std::int32_t(in.now - ready_at_) < std::int32_t(kPresentSettleMs)) return Act::None;
            } else {
                settling_ = false;
                if (std::int32_t(in.now - t_) < std::int32_t(kPresentWaitMs)) return Act::None;
                timed_out_ = true;
            }
            ph_ = Ph::Survey;
            t_ = in.now;
            return Act::Release;
        case Ph::Survey:
            if (in.survey_running && std::int32_t(in.now - t_) < std::int32_t(kPresentSurveyMs)) return Act::None;
            ph_ = Ph::Idle;
            return Act::Done;
        }
        return Act::None;
    }

private:
    enum class Ph : std::uint8_t { Idle, Gap, Wait, Survey };
    RdGap gap_;
    Ph ph_ K2_BSS_INIT(Ph::Idle);
    bool timed_out_ K2_BSS_INIT(false), settling_ K2_BSS_INIT(false);
    std::uint32_t t_ K2_BSS_INIT(0), ready_at_ K2_BSS_INIT(0);
};

}  // namespace k2::pd
