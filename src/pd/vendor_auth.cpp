// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/vendor_auth.hpp"

#include "k2/core/log.hpp"
#include "k2/core/strpack.hpp"
#include "k2/pd/pd_identify.hpp"

namespace k2::pd::vauth {

namespace {

constexpr std::uint8_t kDiscoverModes = 3, kEnterMode = 4;
constexpr std::uint32_t kRound1Code = rtdc::auth_code(rtdc::round1_input(rtdc::kRn0, rtdc::kRn1));   // the charger's answer to our two words

const char* end_text(End e) {
    switch (e) {
        case End::Unlocked: return K2_P("login ok");
        case End::ReadOnly: return K2_P("rating read, no key in this build");
        case End::NoAnswer: return K2_P("no answer");
        case End::Refused: return K2_P("refused");
        case End::BadAnswer: return K2_P("wrong answer");
        case End::Reset: return K2_P("link reset");
        case End::SelfPowered: return K2_P("not asked, the K2 runs on this charger");
        case End::Barred: return K2_P("not asked, it dropped the link on this before");
        default: return K2_P("stopped");
    }
}

}  // namespace

void Chain::start(Kind k, std::uint8_t rev, std::uint32_t now, bool login) {
    *this = Chain{};
    kind_ = k;
    end_ = End::Running;
    step_ = k == Kind::Moto ? Step::Capacity : Step::Modes;
    rev_ = rev;
    login_ = login;
    at_ = start_ = now;
}

void Chain::skip(Kind k, End why) {
    kind_ = k;
    end_ = End::Running;
    end(why);
}

void Chain::end(End e) {
    if (!running()) return;
    end_ = e;
    waiting_ = false;
    K2LOG("[PD] SVID %04X: %s (step %u, rating %08lX)\n", unsigned(svid_of(kind_)), end_text(e), unsigned(step_), static_cast<unsigned long>(rating_));
}

void Chain::go(Step s, std::uint32_t now) {
    step_ = s;
    waiting_ = false;
    at_ = now + kStepGapMs;
}

void Chain::tick(std::uint32_t now) {
    if (waiting_ && std::int32_t(now - at_) >= 0) end(End::NoAnswer);
    else if (!waiting_ && now - start_ >= kBoundMs) end(End::Stopped);
}

bool Chain::next(AppleVdm& out, std::uint32_t now) {
    if (step_ == Step::Caps) {
        end(End::Unlocked);
        return false;
    }
    out.n = 1;
    switch (step_) {
        case Step::Capacity: out.w[0] = moto::kCapReq; break;
        case Step::Auth:
            out.n = 5;
            out.w[0] = moto::kAuthReq;
            for (unsigned i = 0; i < 4; i++) out.w[1 + i] = moto::kChallenge[i];
            break;
        case Step::Verify: out.w[0] = moto::kVerifyReq; break;
        case Step::Modes: out.w[0] = vdm_header(rtdc::kSvid, kDiscoverModes, rev_); break;
        case Step::Enter: out.w[0] = vdm_header(rtdc::kSvid, kEnterMode, rev_) | (std::uint32_t(mode_) << 8); break;
        case Step::Round1:
        case Step::Round2: {
            const bool first = step_ == Step::Round1;
            out.n = 3;
            out.w[0] = rev_ >= 2 ? rtdc::kPd3TxHdr : rtdc::kPd2TxHdr;   // the contract's revision picks the form; the other is not tried
            out.w[1] = first ? rtdc::kRn0 : rtdc::auth_code(rn_);
            out.w[2] = first ? rtdc::kRn1 : rtdc::kRn2;
            break;
        }
        case Step::Caps: break;
    }
    waiting_ = true;
    at_ = now + kAnswerMs;
    return true;
}

void Chain::on_moto(std::span<const std::uint32_t> w, std::uint32_t now) {
    switch (step_) {
        case Step::Capacity:
            if (w[0] != moto::kCapAck) return;
            if (!moto::capacity_word(w, rating_)) return end(End::BadAnswer);
            if (!login_) return end(End::ReadOnly);
            return go(Step::Auth, now);
        case Step::Auth:
            if (w[0] != moto::kAuthAck) return;
            if (w.size() < 5 || !moto::verify_auth(moto::kChallenge, &w[1])) return end(End::BadAnswer);
            return go(Step::Verify, now);
        default:
            if (w[0] != moto::kVerifyAck) return;
            if (w.size() < 2 || w[1] != 1u) return end(End::BadAnswer);
            return go(Step::Caps, now);
    }
}

void Chain::on_rtdc(std::span<const std::uint32_t> w, std::uint32_t now) {
    const bool svdm_ack = (w[0] & 0x80C0u) == 0x8040u;
    const std::uint32_t cmd = w[0] & 0x1Fu;
    const bool login_ack = rev_ >= 2 ? rtdc::is_pd3_rx_hdr(w[0]) : w[0] == rtdc::kPd2RxHdr;
    switch (step_) {
        case Step::Modes:
            if (!svdm_ack || cmd != kDiscoverModes) return;
            for (std::size_t i = 1; i < w.size(); i++) {
                if (w[i] != rtdc::kModeVal) continue;
                mode_ = std::uint8_t(i);
                return go(Step::Enter, now);
            }
            return end(End::BadAnswer);
        case Step::Enter:
            if (svdm_ack && cmd == kEnterMode) go(Step::Round1, now);
            return;
        case Step::Round1:
            if (!login_ack) return;
            if (w.size() < 3 || w[1] != kRound1Code) return end(End::BadAnswer);
            rn_ = w[2];
            return go(Step::Round2, now);
        default:
            if (!login_ack) return;
            if (w.size() < 2 || w[1] != rtdc::kUnlockOk) return end(End::BadAnswer);
            return go(Step::Caps, now);
    }
}

void Chain::on_vdm(std::span<const std::uint32_t> w, std::uint32_t now) {
    if (!awaiting() || w.empty()) return;
    if ((w[0] & 0x8080u) == 0x8080u) return end(End::Refused);   // a structured NAK or BUSY
    if (kind_ == Kind::Moto) on_moto(w, now);
    else on_rtdc(w, now);
}

}  // namespace k2::pd::vauth
