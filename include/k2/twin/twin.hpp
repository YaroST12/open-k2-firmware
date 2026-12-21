// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Device twin: what the K2 remembers about one device it has met, enough to answer "what would this device get from THIS
// charger" without the device (k2/twin/predict.hpp) and to negotiate as that device (the live proof). Pure data, host-tested in
// tests/test_twin_predict.cpp and tests/test_twin_lib.cpp.
//
// Where the words come from (reverse-engineered on the bench, never from a document):
//  - sink PDOs: the Sink_Capabilities the device answered to Get_Sink_Cap (Identify alone, pd::IdStatus::sink_pdos, at most 7;
//    an SPR AVS APDO is one of them), and the EPR ones of its EPR_Sink_Capabilities (positions 8..11, kMaxEprPdos);
//  - product type, VID/PID: its Discover Identity answer;
//  - the Request: sniffed on the wire while the K2 sat inline between this device and its own charger, plus the Source_Capabilities
//    PDO that Request pointed at (the PDO tells whether the device asked for less than it was offered). An EPR or AVS Request is
//    kept the same way: the RDO and the PDO word (the EPR_Request's copy), the kind follows from that word.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>

namespace k2::twin {

inline constexpr std::size_t kMaxSinkPdos = 7;  // the 3-bit object count of a Sink_Capabilities message
inline constexpr std::size_t kNameMax = 24;     // same rule and size as the saved-cable names (k2/pd/emlib.hpp)
inline constexpr std::size_t kSinkExtBytes = 24; // a Sink_Capabilities_Extended data block (PD 3.1 and later: 24 bytes)
// EPR_Sink_Capabilities holds up to 11 objects; positions 1..7 repeat the SPR ones the twin keeps already (zero-padded), so only
// positions 8..11 are new: four words, enough for the three fixed levels (28, 36, 48 V) and the one EPR AVS APDO the spec allows
// (the list order PD Spec's pdo_order judges). A fifth word would never be a legal one.
inline constexpr std::size_t kMaxEprPdos = 4;
// An EPR sink object the twin keeps: a fixed level above 20 V, or an EPR AVS APDO. Anything else at positions 8+ is not read.
constexpr bool epr_pdo_word(std::uint32_t w) {
    return ((w >> 30) == 0 && ((w >> 10) & 0x3FFu) * 50u > 20000u) || (w >> 28) == 0xDu;
}

// Sink PDO 1 (the vSafe5V one) carries the flags; bit 28 = Higher Capability: the device needs more than 5 V for full function.
inline constexpr std::uint32_t kPdoHigherCapability = 1u << 28;

// What the device DECLARES about its USB data side, read with Identify while it sat alone on the K2 (raw words, decoded by
// k2/twin/usbdata.hpp). The product-type VDOs are Discover Identity words 4 and 5 as the engine keeps them (UFP VDO, then
// DFP VDO, the order the ID Header's product types give); the SVIDs are its Discover SVIDs answer (the first six); the modes
// are the first mode VDO of the Discover Modes ACKs (DisplayPort capabilities, Thunderbolt mode).
inline constexpr std::size_t kMaxProductVdos = 2, kMaxDeclSvids = 6, kMaxDeclModes = 2;
struct Declared {
    std::uint8_t n_pt = 0, n_svids = 0, n_modes = 0;
    std::array<std::uint32_t, kMaxProductVdos> pt{};
    std::array<std::uint16_t, kMaxDeclSvids> svids{};
    std::array<std::uint16_t, kMaxDeclModes> mode_svid{};
    std::array<std::uint32_t, kMaxDeclModes> mode_vdo{};
    bool any() const { return n_pt != 0 || n_svids != 0 || n_modes != 0; }
};

// What the K2 SAW this device negotiate while it sat inline between the device (or its host) and the other end: the
// usblink summary plus the raw words that decided it. A speed here is what the PD messages configured, never a measured rate.
inline constexpr std::uint8_t kObsDp = 1, kObsDp4 = 2, kObsDp2 = 4, kObsCableLimited = 8, kObsEnterUsb = 16, kObsTbtEnter = 32;
struct Observed {
    bool valid = false;
    std::uint16_t partner_vid = 0;    // the VID of the other end ("with <partner>"), 0 = not seen
    std::uint8_t family = 0;          // usblink::Family
    std::uint8_t tbt = 0;             // usblink::Tbt
    std::uint8_t flags = 0;           // kObs*
    std::uint8_t dp_pin = 0;          // the DP Configure pin assignment the partner ACKed (A = b0 .. F = b5), 0 = none
    std::uint32_t mbps = 0;           // the nominal rate of the negotiated speed
    std::uint32_t enter_usb = 0;      // the Enter_USB data object (flag kObsEnterUsb)
    std::uint32_t tbt_enter = 0;      // the Thunderbolt Enter_Mode VDO (flag kObsTbtEnter)
};

// Which KIND of source level the device chose the last time a sniff saw it choose while two of the kinds above 5 V (a fixed level,
// EPR ones included; a PPS range; an AVS range, SPR or EPR) were offered (k2/twin/learn.hpp from_sniffed). None = never seen
// choosing (the policy's default applies).
enum class KindPref : std::uint8_t { None, Pps, Fixed, Avs };

// How the twin was last learned, stamped by the learner (k2/twin/learn.hpp). None = an old record that did not store it.
enum class Method : std::uint8_t { None, Alone, Sniff, Asked };

struct Twin {
    std::array<char, kNameMax + 1> name{};
    std::uint16_t vid = 0, pid = 0;  // 0 = not read
    std::uint16_t id_hi = 0;         // Discover Identity ID Header bits 31:23: USB comms host / device, UFP type, modal, DFP type (0 = not read)
    std::uint8_t pd_rev = 0;         // wire revision of its messages: 1 PD 2.0, 2 PD 3.x, 0 = not read
    std::uint8_t num_pdos = 0;       // sink PDOs held in `pdos`
    std::array<std::uint32_t, kMaxSinkPdos> pdos{};
    std::uint8_t num_epr = 0;        // EPR sink PDOs held in `epr` (positions 8..11 of its EPR_Sink_Capabilities; record version 5)
    std::array<std::uint32_t, kMaxEprPdos> epr{};
    // The last Request seen on the wire from this device. rdo == 0: none. rdo_pdo = the source PDO word it pointed at.
    std::uint32_t rdo = 0, rdo_pdo = 0;
    Declared decl;   // USB data, declared (device alone)
    Observed obs;    // USB data, observed (sniffed inline)
    Method method = Method::None;     // Identify alone, inline sniff or inline interrogation (record version 4)
    KindPref pref = KindPref::None;   // the kind it chose when it had both (flag bits of the record, k2/twin/library.hpp)
    // PD 3 answers read by an inline interrogation (k2/pd/pd_interrogate.hpp), raw: the Revision data object (0 = not read)
    // and the Sink_Capabilities_Extended data block (sink_ext_len bytes, 0 = not read).
    std::uint32_t revision = 0;
    std::uint8_t sink_ext_len = 0;
    std::array<std::uint8_t, kSinkExtBytes> sink_ext{};

    bool has_request() const { return rdo != 0 && rdo_pdo != 0; }
    bool has_epr() const { return num_epr != 0; }
    std::uint8_t ufp_type() const { return std::uint8_t((id_hi >> 4) & 7u); }   // ID Header 29:27: 1 hub, 2 peripheral, 3 power bank
    std::uint8_t dfp_type() const { return std::uint8_t(id_hi & 7u); }          // ID Header 25:23: 1 hub, 2 host, 3 charger
    // What an imported twin (the made-up ones of the lab rig, Cmd::Twin IMPORT) must hold: sink PDOs, the first the fixed 5 V one
    // every sink lists first (the learners never keep a list without it).
    bool importable() const { return num_pdos != 0 && (pdos[0] >> 30) == 0 && ((pdos[0] >> 10) & 0x3FFu) == 100; }
};

}  // namespace k2::twin
