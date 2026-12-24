// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The question a K2 asks a charger that lists a vendor protocol it knows: Motorola's (SVID 0x22B8) charger rating and login, or
// Richtek Direct Charge's (0x29CF) login. One chain for both: the words are in moto_auth.hpp and rtdc_auth.hpp, the pacing, the
// answer window and the ways it ends are here. The sink (pd_sink.cpp) owns it, sends its messages and asks once per attach; when it
// may run at all is core/survey.cpp's decision. Pure logic, host-tested in tests/test_vendor_auth.cpp.
#pragma once

#include <cstdint>
#include <span>

#include "k2/pd/apple_readout.hpp"
#include "k2/pd/moto_auth.hpp"
#include "k2/pd/rtdc_auth.hpp"

namespace k2::pd::vauth {

enum class Kind : std::uint8_t { None, Moto, Rtdc };

constexpr Kind kind_of(std::uint16_t svid) {
    return svid == moto::kSvid ? Kind::Moto : svid == rtdc::kSvid ? Kind::Rtdc : Kind::None;
}
constexpr std::uint16_t svid_of(Kind k) { return k == Kind::Moto ? moto::kSvid : k == Kind::Rtdc ? rtdc::kSvid : std::uint16_t(0); }

// How the chain of this attach stands. The numbers are on the wire (GET_IDENTITY flags bits 4..7): append only.
enum class End : std::uint8_t {
    None,        // nothing was asked
    Running,
    Unlocked,    // the charger took the login: its list is asked again
    ReadOnly,    // the rating was read, no login: this build has no key
    NoAnswer,
    Refused,     // Not_Supported, Reject, NAK or BUSY
    BadAnswer,   // an answer that is not the protocol's (a wrong code, no such mode)
    Reset,       // the contract went meanwhile (a Hard Reset, a detach)
    Stopped,     // something else needed the link for longer than kBoundMs
    SelfPowered, // not asked: the K2 runs on this charger, and one that cuts its output on the question would restart the K2 for ever
    Barred,      // not asked: the charger dropped the link on the question before (pd::VendorOnce)
};

inline constexpr std::uint32_t kStepGapMs = 50;    // between an answer and the next message
inline constexpr std::uint32_t kAnswerMs = 500;    // the answer window of one message
inline constexpr std::uint32_t kBoundMs = 3000;    // no new message after this long

class Chain {
public:
    void start(Kind k, std::uint8_t rev, std::uint32_t now, bool login = moto::kHasPrivKeys);
    // Not asked on this attach, and why (SelfPowered, Barred).
    void skip(Kind k, End why);
    // The answer window and the bound; call every pass.
    void tick(std::uint32_t now);
    // The next message may go now, the link permitting.
    bool due(std::uint32_t now) const { return running() && !waiting_ && std::int32_t(now - at_) >= 0; }
    // The due message into `out`, its answer window open. False: the login is done and Get_Source_Cap is what goes now.
    bool next(AppleVdm& out, std::uint32_t now);
    // A VDM of this chain's SVID that is no request. One that is not the awaited answer (late, unknown) changes nothing.
    void on_vdm(std::span<const std::uint32_t> w, std::uint32_t now);
    void end(End e);   // no-op unless running; one log line

    bool asked() const { return end_ != End::None && end_ < End::SelfPowered; }
    bool running() const { return end_ == End::Running; }
    bool awaiting() const { return running() && waiting_; }   // a message is out and its answer is not in
    Kind kind() const { return kind_; }                       // the one asked on this attach
    End result() const { return end_; }

private:
    enum class Step : std::uint8_t { Capacity, Auth, Verify, Modes, Enter, Round1, Round2, Caps };
    void go(Step s, std::uint32_t now);
    void on_moto(std::span<const std::uint32_t> w, std::uint32_t now);
    void on_rtdc(std::span<const std::uint32_t> w, std::uint32_t now);

    std::uint32_t at_ = 0;       // the next message's time, or the end of the answer window
    std::uint32_t start_ = 0;
    std::uint32_t rn_ = 0;       // the Richtek charger's random word
    std::uint32_t rating_ = 0;   // the Motorola rating, four characters
    Kind kind_ = Kind::None;
    End end_ = End::None;
    Step step_ = Step::Capacity;
    std::uint8_t rev_ = 0;       // set by start(); all zeros here keep a reset of the chain a plain clear
    std::uint8_t mode_ = 0;      // the Richtek mode's object position
    bool waiting_ = false;
    bool login_ = false;
};

}  // namespace k2::pd::vauth
