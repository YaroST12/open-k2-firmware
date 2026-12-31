// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// "Identify device" sequencer, pure logic (host-tested in tests/test_pd_identify.cpp).
// With the CC line idle it asks the port partner, one message at a time:
//   Discover Identity, Discover SVIDs, Discover Modes (first kIdModeSvids SVIDs), Get_Sink_Cap,
//   Get_Status and Get_Revision (the last two PD 3.x only), then the battery and manufacturer reads and
//   Get_Sink_Cap_Extended (PD 3.x only: the partner's sink PDPs and modes, kept raw). A PD 3.x partner whose sink list reaches
//   20 V is also asked EPR_Get_Sink_Cap (kept: the EPR objects, positions 8..11); a partner that cannot do EPR is never asked.
// A step is retried (up to kMaxAttempts, backing off kBackoffMs * attempt) when the partner stays
// silent, answers BUSY or the transmit fails (a collision on the wire); NAK / Not_Supported /
// Reject skip the step. Answers are decoded elsewhere (the engine's VdmInfo); this class only
// tracks the progress and keeps the Sink_Cap and Revision words.
// The driver owns the wire: it feeds frames and tx results in and sends whatever take_tx() returns.
#pragma once
#include <array>
#include <cstdint>
#include <span>

#include "k2/pd/pd_sink.hpp"

namespace k2::pd {

inline constexpr std::uint8_t kIdModeSvids = 2;
inline constexpr std::uint8_t kIdMaxAttempts = 3;
inline constexpr std::uint32_t kIdRespMs = 300, kIdBackoffMs = 40;

// Bit positions of ok_mask / skipped_mask (wire and tools decode them by index: new steps go before Done). The asking order
// is id_next_step(), not the enum order.
enum class IdStep : std::uint8_t { Identity, Svids, Modes, SinkCap, Status, Revision, BatCap, BatStatus, MfrInfo, BattMfrInfo, SinkCapExt, EprSinkCap, Done };
enum class IdState : std::uint8_t { Idle, Running, Done, Aborted };
// Why a running identify was cut short: Other = the driver did not say (shown as "link dropped").
enum class IdWhy : std::uint8_t { None, Other, Detached, HardReset, Stopped };

// Structured VDM header: SVID, structured bit 15, VDM version 2.0 (PD 3.x) in bits 14:13, command.
constexpr std::uint32_t vdm_header(std::uint16_t svid, std::uint8_t cmd, std::uint8_t rev) {
    return (std::uint32_t(svid) << 16) | 0x8000u | (rev >= 2 ? 0x2000u : 0u) | cmd;
}

inline constexpr std::size_t kIdSinkExtBytes = 24;   // a Sink_Capabilities_Extended data block (PD 3.1 and later)
inline constexpr std::size_t kIdEprPdos = 4;         // the EPR objects of EPR_Sink_Capabilities kept: positions 8..11
inline constexpr std::size_t kIdEprBytes = 44;       // the whole list, 11 objects: two chunks

// Why the partner reads as dual-role (IdStatus::dual_role bits). Its PDO bit 29 alone is not trusted: a power bank that
// toggles and answers Get_Sink_Cap leaves it 0 in both lists (HW 2026-11-30).
inline constexpr std::uint8_t kIdDrpToggle = 1;   // its CC toggled Rp <-> open before the attach (raguard::WaitKind::DualRolePort)
inline constexpr std::uint8_t kIdDrpSinkPdo = 2;  // as the source it answered Get_Sink_Cap with a Sink PDO that draws current
inline constexpr std::uint8_t kIdDrpBit = 4;      // Dual-Role Power (bit 29) in its source PDO1 or sink PDO1

struct IdStatus {
    IdState state = IdState::Idle;
    IdStep step = IdStep::Identity;
    std::uint16_t ok_mask = 0;      // bit per IdStep that was answered
    std::uint16_t skipped_mask = 0; // bit per IdStep that was refused or gave up
    std::uint8_t retries = 0;       // total retries so far (silence, BUSY, tx failure)
    std::uint8_t num_sink_pdos = 0;
    std::array<std::uint32_t, 7> sink_pdos{};
    std::uint32_t revision = 0;     // Revision message data object (0 = none)
    IdWhy why = IdWhy::None;        // set with state Aborted
    // The first mode VDO of each Discover Modes ACK (at most kIdModeSvids): DisplayPort capabilities, Thunderbolt mode ...
    std::uint8_t num_modes = 0;
    std::array<std::uint16_t, kIdModeSvids> mode_svid{};
    std::array<std::uint32_t, kIdModeSvids> mode_vdo{};
    std::uint8_t dual_role = 0;     // kIdDrp* bits, 0 = no sign of a dual-role port
    std::uint8_t sink_ext_len = 0;  // Sink_Capabilities_Extended bytes kept (0 = not read)
    std::array<std::uint8_t, kIdSinkExtBytes> sink_ext{};
    std::uint8_t num_epr_pdos = 0;  // EPR_Sink_Capabilities objects kept (positions 8.., raw, zero words included as sent)
    std::array<std::uint32_t, kIdEprPdos> epr_pdos{};
};

// A Sink PDO the partner would really draw from: a Fixed or Variable one with current, a Battery one with power, or an APDO.
constexpr bool id_sink_pdo_real(std::uint32_t pdo) {
    return (pdo >> 30) == 3 ? (pdo & 0x3FFFFFFFu) != 0 : (pdo & 0x3FFu) != 0;
}

// Whether the answers show a sink side at all. A charger alone answers Identify too, with its own identity (HW 2026-12-31).
constexpr bool id_sink_side(const IdStatus& s) { return s.dual_role != 0 || s.num_sink_pdos != 0; }

// The asking order: Get_Sink_Cap_Extended right after Get_Sink_Cap; PD 2.0 stops after Get_Sink_Cap.
constexpr IdStep id_next_step(IdStep s, std::uint8_t rev) {
    switch (s) {
        case IdStep::Identity: return IdStep::Svids;
        case IdStep::Svids: return IdStep::Modes;
        case IdStep::Modes: return IdStep::SinkCap;
        case IdStep::SinkCap: return rev >= 2 ? IdStep::SinkCapExt : IdStep::Done;
        case IdStep::SinkCapExt: return IdStep::EprSinkCap;
        case IdStep::EprSinkCap: return IdStep::Status;
        case IdStep::Status: return IdStep::Revision;
        case IdStep::Revision: return IdStep::BatCap;
        case IdStep::BatCap: return IdStep::BatStatus;
        case IdStep::BatStatus: return IdStep::MfrInfo;
        case IdStep::MfrInfo: return IdStep::BattMfrInfo;
        default: return IdStep::Done;
    }
}
constexpr bool id_pdo_drp(std::uint32_t pdo1) { return (pdo1 >> 30) == 0 && (pdo1 & (1u << 29)); }

// The SVID Discover Modes asks about at position `idx` (0 = first): DisplayPort (0xFF01) and Thunderbolt (0x8087) when the
// partner listed them, then the rest in list order. 0 when there is none at that position.
std::uint16_t id_modes_svid(std::span<const std::uint16_t> svids, unsigned idx);

const char* id_step_name(IdStep s);
const char* id_step_short(IdStep s);   // for the result: "SVIDs", "Sink caps"

// Precheck before transmitting: nothing on the CC lines (no Rp, under kIdRpMinMv) and VBUS under
// kIdVbusMinMv means there is no device to ask, and every try would burn its retries into silence.
// Unknown readings (-1) never block: a missing measurement is not proof.
inline constexpr std::int32_t kIdRpMinMv = 200, kIdVbusMinMv = 3000;
constexpr bool identify_no_device(std::int32_t cc1_mv, std::int32_t cc2_mv, std::int32_t vbus_mv) {
    const bool cc_idle = cc1_mv >= 0 && cc2_mv >= 0 && cc1_mv < kIdRpMinMv && cc2_mv < kIdRpMinMv;
    return cc_idle && vbus_mv >= 0 && vbus_mv < kIdVbusMinMv;
}

class Identify {
public:
    // rev = wire spec revision of the partner (1 = PD 2.0, 2 = PD 3.x). drp_toggle = its CC toggled before the attach;
    // src_pdo1 = the first PDO of the Source_Capabilities it sent (0 = none): both feed IdStatus::dual_role.
    void start(std::uint8_t rev, std::uint32_t now, bool drp_toggle = false, std::uint32_t src_pdo1 = 0);
    // Only a running identify can be aborted: with nothing running (a detach, a hard reset) the state stays Idle / Done.
    void abort(IdWhy why = IdWhy::Other) {
        if (st_.state == IdState::Running) { st_.state = IdState::Aborted; st_.why = why; }
        tx_pending_ = false; awaiting_ = false;
    }
    bool running() const { return st_.state == IdState::Running; }

    void on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, std::uint32_t now);
    void on_tx_result(bool ok, std::uint32_t now);
    // `svids` = SVIDs found so far (the engine's VdmInfo); `cc_idle` = nothing on the wire right now.
    void tick(std::uint32_t now, bool cc_idle, std::span<const std::uint16_t> svids);
    bool take_tx(TxMsg& out);
    // A Chunk Request for the rest of an answer waits: the driver sends it without the idle gap, since the partner's
    // tChunkSenderResponse (24-30 ms) is shorter than that gap.
    bool chunk_due() const { return tx_pending_ && chunk_req_; }
    const IdStatus& status() const { return st_; }

private:
    void advance();
    void attempt_failed(std::uint32_t now);
    void step_ok();
    void step_skipped();
    bool build(std::span<const std::uint16_t> svids);
    bool epr_plausible() const;

    std::uint8_t rev_ = 2;
    std::uint8_t mode_idx_ = 0;
    std::uint8_t attempts_ = 0;
    std::uint16_t cur_svid_ = 0;
    bool epr_chunk0_ = false;      // chunk 0 of this question arrived
    std::uint32_t deadline_ = 0, next_at_ = 0;
    bool awaiting_ = false, tx_pending_ = false, tx_sent_ = false, chunk_req_ = false;
    std::uint16_t epr_size_ = 0;   // EPR_Sink_Capabilities: the data size chunk 0 announced (chunk 1 must say the same)
    IdStatus st_{};
    TxMsg tx_{};
};

}  // namespace k2::pd
