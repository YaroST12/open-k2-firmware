// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Vendor_Defined message decoding for what a source sends on SOP: Discover Identity,
// Discover SVIDs and Discover Modes ACKs, the SVID name table and the Apple Product-VDO
// model lookup. Pure logic, host-tested in tests/test_pd_vdm.cpp.
#pragma once
#include <array>
#include <cstdint>
#include <span>

#include "k2/pd/vendor_name.hpp"

namespace k2::pd {

inline constexpr std::uint8_t kMsgVendorDefined = 0x0F;
inline constexpr std::uint16_t kSvidPd = 0xFF00;  // the PD SID: Discover Identity/SVIDs

// SVID or vendor name in capitals: the SVID table first, then the vendor table, else "Unknown". A value: see VendorName.
VendorName svid_name(std::uint16_t svid);
// The same name, empty when neither table knows the SVID.
VendorName svid_find(std::uint16_t svid);

// Apple device name from the Product VDO PID (VID 0x05AC); nullptr for an unknown PID and for
// the placeholder values 0x0000, 0xFFFF, 0x00FF and 0xFF00.
const char* apple_model(std::uint16_t pid);

// Discover Identity ID header (PD 3.x): "Peripheral", "Hub", "Power bank", "Charger" (DFP power brick),
// "Host"; "" when the product type is undefined. The UFP type (29:27) wins over the DFP type (25:23).
const char* id_product_type(std::uint32_t id_header);
// USB capability bits 31 (host) and 30 (device): "Host+Device", "Host", "Device" or "".
const char* id_usb_role(std::uint32_t id_header);

struct Identity {  // Discover Identity ACK: VDM header, ID header, cert stat, product VDO, ...
    bool valid = false;
    std::uint16_t vid = 0, pid = 0, bcd = 0;
    std::uint32_t id_header = 0, cert_stat = 0;
    VendorName vendor;             // set whenever valid, capitals
    const char* model = nullptr;  // Apple only
    std::array<std::uint32_t, 6> vdos{};
    std::uint8_t num_vdos = 0;
};

inline constexpr std::size_t kMaxSvids = 12;
inline constexpr std::size_t kMaxModes = 6;

// Compact vendor-protocol SVID/VID presence bits (VdmInfo::vendor_svids, SinkStatus::vendor_svids).
inline constexpr std::uint8_t kSvidBitMoto   = 1u << 0;  // 0x22B8 Motorola TurboPower
inline constexpr std::uint8_t kSvidBitRtdc   = 1u << 1;  // 0x29CF Richtek Direct Charge
inline constexpr std::uint8_t kSvidBitOppo   = 1u << 2;  // 0x22D9 OPPO / OnePlus / realme
inline constexpr std::uint8_t kSvidBitDell   = 1u << 3;  // 0x413C Dell PD
inline constexpr std::uint8_t kSvidBitLenovo = 1u << 4;  // 0x17EF Lenovo PD
inline constexpr std::uint8_t kSvidBitAsus   = 1u << 5;  // 0x0B05 ASUS PD
inline constexpr std::uint8_t kSvidBitApple  = 1u << 6;  // 0x05AC Apple PD

constexpr std::uint8_t svid_bit(std::uint16_t svid) {
    switch (svid) {
        case 0x22B8: return kSvidBitMoto;
        case 0x29CF: return kSvidBitRtdc;
        case 0x22D9: return kSvidBitOppo;
        case 0x413C: return kSvidBitDell;
        case 0x17EF: return kSvidBitLenovo;
        case 0x0B05: return kSvidBitAsus;
        case 0x05AC: return kSvidBitApple;
        default:     return 0;
    }
}

struct VdmInfo {
    Identity identity;
    std::array<std::uint16_t, kMaxSvids> svids{};
    std::array<std::uint32_t, kMaxModes> modes{};
    std::uint32_t moto_rating_raw = 0;  // big-endian 4 ASCII chars when `moto` is set
    std::uint16_t modes_svid = 0;       // SVID of the last Discover Modes ACK
    std::uint16_t requests = 0;         // structured REQs from the source (we never answer them)
    std::uint16_t oppo_imax_ma = 0;
    std::uint16_t oppo_vmax_mv = 0;
    std::uint8_t vendor_svids = 0;      // kSvidBit* flags seen in Identity, SVIDs or VDMs
    std::uint8_t num_svids : 4 = 0;
    std::uint8_t num_modes : 3 = 0;
    bool cuktech : 1 = false;           // SVID 0x2E87 with the "A080" / 0x424E0000 signature
    std::uint8_t xiaomi_cmd : 4 = 0;
    bool xiaomi : 1 = false;            // SVID 0x2717 proprietary command 1..8 seen
    bool moto : 1 = false;              // SVID 0x22B8 capacity ACK ("MOTO" + rating) seen
    bool rtdc : 1 = false;              // SVID 0x29CF mode 0x01 or auth ACK seen
    bool oppo_vdm : 1 = false;          // SVID 0x22D9 auth/power/exapdo VDM seen
    bool oppo_extra_pps : 1 = false;    // EXAPDO num==1, bit==7

    void moto_rating_str(char out[5]) const {
        if (!moto) { out[0] = '\0'; return; }
        for (unsigned i = 0; i < 4; i++) {
            const char c = char((moto_rating_raw >> (24 - 8 * i)) & 0xFFu);
            out[i] = (c >= 0x20 && c <= 0x7E) ? c : '?';
        }
        out[4] = '\0';
    }
};

// One Vendor_Defined message: `payload` = the VDOs (VDM header first), little endian.
void parse_vdm(VdmInfo& info, std::span<const std::uint8_t> payload);

}  // namespace k2::pd
