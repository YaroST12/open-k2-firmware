// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Richtek Direct Charge (RTDC, SVID 0x29CF) mutual CRC-32 auth sequencer.
#include "k2/pd/rtdc_auth.hpp"

#include "k2/pd/pd_identify.hpp"  // vdm_header

namespace k2::pd::rtdc {

void Engine::start(std::uint8_t rev, std::uint32_t now) {
    *this = Engine{};
    rev_ = rev >= 2 ? 2 : 1;
    pd3_mode_ = rev_ >= 2;
    step_ = Step::DiscoverModes;
    at_ = now + kStepGapMs;
}

void Engine::finish() {
    step_ = Step::Done;
    waiting_ = false;
}

Action Engine::tick(std::uint32_t now, bool idle) {
    if (!active()) return {};
    if (waiting_) {
        if (std::int32_t(now - at_) >= 0) finish();
        return {};
    }
    if (!idle || std::int32_t(now - at_) < 0) return {};

    Action a;
    switch (step_) {
        case Step::DiscoverModes:
            a.want = Want::Vdm;
            a.n = 1;
            a.w[0] = vdm_header(kSvid, 3, rev_);
            break;
        case Step::EnterMode:
            a.want = Want::Vdm;
            a.n = 1;
            a.w[0] = (std::uint32_t(kSvid) << 16) | 0x8000u | (rev_ >= 2 ? 0x2000u : 0u) |
                     (std::uint32_t(mode_pos_) << 8) | 4u;
            break;
        case Step::Round1:
            a.want = Want::Vdm;
            a.n = 3;
            a.w[0] = tx_hdr();
            a.w[1] = kRn0;
            a.w[2] = kRn1;
            break;
        case Step::Round2:
            a.want = Want::Vdm;
            a.n = 3;
            a.w[0] = tx_hdr();
            a.w[1] = auth_code(adapter_rn_);
            a.w[2] = kRn2;
            break;
        case Step::GetCaps:
            a.want = Want::GetCaps;
            finish();
            return a;
        case Step::Idle:
        case Step::Done:
            return {};
    }
    waiting_ = true;
    at_ = now + kVdmTimeoutMs;
    return a;
}

bool Engine::on_vdm(std::span<const std::uint32_t> vdos, std::uint32_t now) {
    if (!awaiting() || vdos.empty()) return false;
    const std::uint32_t hdr = vdos[0];
    if ((hdr >> 16) != kSvid) return false;

    const bool structured = (hdr >> 15) & 1u;
    const std::uint8_t cmd_type = std::uint8_t((hdr >> 6) & 3u);
    const std::uint8_t cmd = std::uint8_t(hdr & 0x1Fu);

    switch (step_) {
        case Step::DiscoverModes:
            if (!structured || cmd != 3) return false;
            waiting_ = false;
            if (cmd_type == 1) {
                for (std::size_t i = 1; i < vdos.size(); i++) {
                    if (vdos[i] == kModeVal) {
                        mode_pos_ = std::uint8_t(i);
                        detected_ = true;
                        step_ = Step::EnterMode;
                        at_ = now + kStepGapMs;
                        return true;
                    }
                }
            }
            finish();
            return true;

        case Step::EnterMode:
            if (!structured || cmd != 4) return false;
            waiting_ = false;
            if (cmd_type == 1) {
                step_ = Step::Round1;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        case Step::Round1:
            if (pd3_mode_ && structured && cmd == 0x10 && (cmd_type == 2 || cmd_type == 3)) {
                on_refused(now);
                return true;
            }
            if (!rx_hdr_ok(hdr)) return false;
            waiting_ = false;
            if (vdos.size() >= 3 && vdos[1] == auth_code(round1_input(kRn0, kRn1))) {
                adapter_rn_ = vdos[2];
                step_ = Step::Round2;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        case Step::Round2:
            if (!rx_hdr_ok(hdr)) return false;
            waiting_ = false;
            if (vdos.size() >= 2 && vdos[1] == kUnlockOk) {
                authed_ = true;
                step_ = Step::GetCaps;
                at_ = now + kStepGapMs;
            } else {
                finish();
            }
            return true;

        default:
            return false;
    }
}

void Engine::on_refused(std::uint32_t now) {
    if (!awaiting()) return;
    if (step_ == Step::Round1 && pd3_mode_ && !tried_pd2_) {
        waiting_ = false;
        pd3_mode_ = false;
        tried_pd2_ = true;
        at_ = now + kStepGapMs;
        return;
    }
    finish();
}

}  // namespace k2::pd::rtdc
