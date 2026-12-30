// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Quick source probe for the charger report card, pure logic (host-tested in tests/test_pd_probe.cpp).
// With the source in a 5 V contract it asks, on SOP and one message at a time: Discover Identity (VDM),
// Get_Manufacturer_Info (extended, PD 3.x only) and Get_Source_Cap_Extended (control, PD 3.x only).
// Unlike pd::Identify it never retries: silence, NAK / BUSY / Reject / Not_Supported and a failed
// transmit all skip the step, each step waits at most kProbeRespMs and the whole probe ends by
// kProbeTotalMs, so a charger that ignores it costs the run under one second. Answers are decoded by the
// engine (VdmInfo, ExtInfo); this class tracks progress, and probe_result() merges what was answered.
// Only answers carry over from an earlier read of the same attach (known_steps): a refused or unanswered step is asked again.
#pragma once
#include <array>
#include <cstdint>
#include <span>

#include "k2/pd/pd_engine.hpp"
#include "k2/pd/pd_identify.hpp"
#include "k2/pd/pd_sink.hpp"

namespace k2::pd {

inline constexpr std::uint32_t kProbeRespMs = 250, kProbeTotalMs = 900;
// The wait for an attach question (below): SenderResponseTimer at its shortest, tSenderResponse 27 ms, +1 for the ms clock.
inline constexpr std::uint32_t kAskRespMs = 28;

// The tail the probe and the re-read share: after their own steps, the questions of pd_ext.hpp's AskQ still owed on this attach,
// one message at a time, never retried. A refusal is recorded; silence leaves Asked::NoAnswer.
struct SourceAsks {
    Engine* x = nullptr;   // the attach's record; null = ask nothing
    std::uint8_t n = 0;     // the first n of AskQ
    std::uint8_t q = 0;     // the one being asked
    bool next();            // picks q; false = none owed
    TxMsg msg(std::uint8_t rev) const;
    // -1 = the message is not about q, 1 = answered, 0 = over without an answer (Not_Supported, Reject, Wait)
    int reply(std::uint16_t header);
};

// Get_Manufacturer_Info for the port (target 0, ref 0) as the K2 sends it: chunked, like every extended message it sends
// (the K2 never claims unchunked extended message support, so the unchunked form is not allowed). Extended header 0x8002
// (chunked, chunk 0, data size 2), then the 2-byte data block: 4 bytes, one data object, already on the 4-byte boundary.
// The probe and the re-read share it.
inline TxMsg get_manufacturer_info_msg(std::uint8_t rev) {
    TxMsg m;
    m.header = make_header(kExtGetManufacturerInfo, 1, rev, true);
    m.len = 4;
    m.data[0] = 2;
    m.data[1] = 0x80;
    m.data[2] = 0;   // Manufacturer Info Target: the port
    m.data[3] = 0;   // Manufacturer Info Ref
    return m;
}

enum class ProbeStep : std::uint8_t { Identity, MfrInfo, CapsExt, Done, Ask };   // Ask = the tail (SourceAsks)
enum class ProbeState : std::uint8_t { Idle, Running, Done, Aborted };

// How the Discover Identity step ended. Stored with the charger card and decoded by the tools by value: new values go last.
// NotAsked / Resumed are the charger test's (no probe this run; a resumed run does not ask again).
enum class IdOut : std::uint8_t { None, Ack, Nak, Busy, NotSupported, Reject, Wait, NoReply, TxFail, Reset, Stopped, NotAsked, Resumed };
inline constexpr std::size_t kIdVdos = 6;   // an ACK's ID header, Cert Stat, Product VDO and up to three product-type VDOs

struct ProbeStatus {
    ProbeState state = ProbeState::Idle;
    ProbeStep step = ProbeStep::Identity;
    std::uint8_t ok_mask = 0;       // bit per ProbeStep that was answered
    std::uint8_t skipped_mask = 0;  // bit per ProbeStep that was refused, ignored or never asked
    IdOut id = IdOut::None;         // the Identity step's outcome (None while it is open)
    std::uint8_t id_n = 0;          // VDOs of this probe's own ACK kept in id_vdo
    std::uint8_t asked = 0;         // bit per AskQ sent by this probe
    std::array<std::uint32_t, kIdVdos> id_vdo{};
};
constexpr std::uint8_t probe_bit(ProbeStep s) { return std::uint8_t(1u << unsigned(s)); }

class Probe {
public:
    // rev = wire spec revision of the source (1 = PD 2.0: no extended messages, only Discover Identity).
    // known: steps this attach already answered (probe_bit). They count as answered and are not asked again; id_vdos = the known Identity's VDOs.
    // ask / asks: the attach's record and how many of its questions follow the steps (null = none).
    void start(std::uint8_t rev, std::uint32_t now, std::uint8_t known = 0, std::span<const std::uint32_t> id_vdos = {},
               Engine* ask = nullptr, unsigned asks = 0);
    // why: the Identity outcome when that step was still open (Reset = a hard reset or detach cut it).
    void abort(IdOut why = IdOut::Stopped) {
        if (st_.state == ProbeState::Running) { id_end(why); st_.state = ProbeState::Aborted; }
        tx_pending_ = awaiting_ = false;
    }
    bool running() const { return st_.state == ProbeState::Running; }
    bool finished() const { return st_.state == ProbeState::Done || st_.state == ProbeState::Aborted; }

    void on_message(Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, std::uint32_t now);
    void on_tx_result(bool ok, std::uint32_t now);
    // hold: the source's own conversation is still going (RereadLink::hold): no question of the tail meanwhile.
    void tick(std::uint32_t now, bool cc_idle, bool hold = false);
    bool take_tx(TxMsg& out);
    const ProbeStatus& status() const { return st_; }

private:
    void step_done(bool ok);
    void next_step();   // from step on, the first one neither answered nor skipped; none left = Done
    void id_end(IdOut o) { if (st_.id == IdOut::None) st_.id = o; }   // the first word on the Identity step stands
    void build();
    ProbeStatus st_{};
    std::uint8_t rev_ = 2;
    std::uint32_t started_ = 0, deadline_ = 0;
    bool awaiting_ = false, tx_pending_ = false, tx_sent_ = false;
    SourceAsks asks_{};
    TxMsg tx_{};
};

// All-ones / zero are "no vendor" placeholders (an Anker Prime A2343 answers FFFF:FFFF): never an identity.
constexpr bool real_vid(std::uint16_t v) { return v != 0 && v != 0xFFFF; }

struct VidPid {
    std::uint16_t vid = 0, pid = 0;
    constexpr bool valid() const { return real_vid(vid); }
};

// Resolves charger VID/PID with priority: Discover Identity -> Manufacturer_Info -> Source_Cap_Extended.
// Rejects 0x0000 and 0xFFFF placeholder VIDs.
VidPid resolve_vid_pid(const Identity& id, const ExtInfo& ext);

// What the probe learned about the charger, merged from the engine's decoded answers.
struct ProbeResult {
    std::uint16_t vid = 0, pid = 0;
    std::uint8_t pdp_w = 0;     // Source_Cap_Extended PDP, else the largest PDO power (0 = unknown)
    char mfr[13] = {};          // Manufacturer_Info name, first 12 characters, printable ASCII only
};
// A Discover Identity answer counts whenever it is valid (the probe or a passive one); Manufacturer_Info and
// Source_Cap_Extended only when the probe got their answer. VID/PID priority: Identity, Mfr info, Cap_Ext.
ProbeResult probe_result(const ProbeStatus&, const VdmInfo&, const ExtInfo&, const SourceCaps&);
// The steps the engine already holds answers to. Source_Caps_Ext is not one of them when it claims less than a fixed offer.
std::uint8_t known_steps(const VdmInfo&, const ExtInfo&, const SourceCaps& caps, const SourceCaps& epr);

}  // namespace k2::pd
