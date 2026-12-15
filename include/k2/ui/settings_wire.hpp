// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The K2 Settings rows on the remote wire (Cmd::Settings, 0x38): one id table (kind and range per row) and the pure parts
// of the command: value checks, the USB-link transport guard and the reply layout. tools/k2_remote.py SETTINGS and
// tools/web/k2proto.js SETTINGS carry the same rows with their labels (tests/test_settings_table.py compares all three).
// Ids are fixed on the wire, apart from SettingRow: a row this build lacks (Screenshot without K2_SCREENSHOT) keeps its id
// and the reply's build byte says it is absent. The firmware half that applies a write is k2/ui/settings_set.hpp.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/sweep.hpp"
#include "k2/core/build_config.h"
#include "k2/core/idle.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "k2/ui/home_cards.hpp"
#include "k2/ui/smoothing.hpp"
#include "k2/ui/ui_display.hpp"
#include "k2/ui/ui_ring.hpp"

namespace k2::setwire {

// The rows in K2 Settings order. Appended only: the numbers are on the wire.
enum class Id : std::uint8_t {
    UsbLink,        // next-boot USB mode, usbcfg flags (hid 1, net 4, webusb 8; 2 retired); only normalized modes
    Autorotate,     // 0 Auto, 1..4 locked at 0/90/180/270 deg
    RotateButtons,  // 0 Off, 1 On
    Screenshot,     // retired 2026-12-05: never present (id kept on the wire)
    Smoothing,      // smoothing::Preset index: 0 Off, 1 Low, 2 Medium, 3 High
    WakePort,       // 0 Off, 1 On (Settings > Wake sleeping port)
    TestLevel,      // charger_test::Level: 0 Medium, 1 Light, 2 Deep; 3 Deep + Spec (kPickDeepSpec, K2_PDSPEC builds only)
    LegacyUnits,    // Huawei/Samsung: 0 hidden, 1 shown
    SweepRes,       // retired 2026-12-15 (Sweep step; was ctsweep::Depth): never present (id kept on the wire), a write is BadArg
    LongBack,       // ring::Pos
    HomeBox1, HomeBox2, HomeBox3,   // home::BoxKind per Home box
    Brightness,     // percent, idle::kMinSavedPct..100
    DimAfter,       // seconds, one of uidisp::kDimAfter (0 = never)
    ScreenOff,      // seconds, one of uidisp::kOffAfter (0 = never)
    SpecAfter,      // retired 2026-12-15 (Then PD Spec is Test level Deep + Spec): never present (id kept on the wire), a write is BadArg
    Count
};
inline constexpr std::size_t kCount = static_cast<std::size_t>(Id::Count);

// Toggle 0..1; Pick 0..max (labels on the host); Range min..max; List one of the row's values; UsbMode a normalized usbcfg mode.
enum class Kind : std::uint8_t { Toggle, Pick, Range, List, UsbMode };
struct Def { Kind kind; std::uint16_t min, max; };

inline constexpr std::array<Def, kCount> kDefs{{
    {Kind::UsbMode, 0, 15},
    {Kind::Pick, 0, 4},
    {Kind::Toggle, 0, 1},
    {Kind::Toggle, 0, 1},
    {Kind::Pick, 0, smoothing::kPresetCount - 1},
    {Kind::Toggle, 0, 1},
    {Kind::Pick, 0, charger_test::kPickCount - 1},
    {Kind::Toggle, 0, 1},
    {Kind::Pick, 0, ctsweep::kDepthCount - 1},
    {Kind::Pick, 0, ring::kCount - 1},
    {Kind::Pick, 0, static_cast<std::uint16_t>(home::BoxKind::Count) - 1},
    {Kind::Pick, 0, static_cast<std::uint16_t>(home::BoxKind::Count) - 1},
    {Kind::Pick, 0, static_cast<std::uint16_t>(home::BoxKind::Count) - 1},
    {Kind::Range, idle::kMinSavedPct, idle::kMaxPct},
    {Kind::List, 0, 300},
    {Kind::List, 0, 1800},
    {Kind::Toggle, 0, 1},
}};
// Host-facing keys, the names k2_remote.py and k2proto.js use; never read by the firmware code, so never in the image.
// k2-plain-begin: wire keys, test-only
inline constexpr std::array<const char*, kCount> kKeys{
    "usb_link", "autorotate", "rotate_buttons", "screenshot", "smoothing", "wake_port", "test_level", "legacy_units",
    "sweep_resolution", "long_back", "home_box_1", "home_box_2", "home_box_3", "brightness", "dim_after", "screen_off", "spec_after"};
// k2-plain-end

// The reply's build byte: which optional rows and USB functions this image has. kBuildScreenshot named the Screenshot row; the row
// went 2026-12-05 (screenshots always allowed), so no image sets it and hosts hide the row.
// kBuildPdSpec: PD Spec is built in, so Test level offers Deep + Spec (3).
inline constexpr std::uint8_t kBuildScreenshot = 1 << 0, kBuildNet = 1 << 1, kBuildWebusb = 1 << 2, kBuildPdSpec = 1 << 3,
                         kBuildDeepSpec = 1 << 4;   // Test level 3 (Deep + Spec, 2026-12-15): what a web page or tool may offer
inline constexpr std::uint8_t kBuild = (usbcfg::kNetBuilt ? kBuildNet : 0) |
                                       (usbcfg::kWebusbBuilt ? kBuildWebusb : 0) | (K2_PDSPEC ? kBuildPdSpec | kBuildDeepSpec : 0);

constexpr std::uint8_t usb_flags(usbcfg::Setting s) {
    return usbcfg::encode(s)[4];
}
constexpr usbcfg::Setting usb_from(std::uint16_t v) {
    return {.hid = (v & usbcfg::kFlagHid) != 0, .net = (v & usbcfg::kFlagNet) != 0, .shell = false, .webusb = (v & usbcfg::kFlagWebusb) != 0};
}

constexpr bool present(Id id, std::uint8_t build = kBuild) {
    return id < Id::Count && id != Id::SweepRes && id != Id::SpecAfter && (id != Id::Screenshot || (build & kBuildScreenshot));
}

// A value the row accepts in this build. USB Link takes only a mode usbcfg::normalize keeps as it is (the K2's USB Link
// page reaches nothing else), so a host never stores a mode that would boot as something different.
constexpr bool valid(Id id, std::uint16_t v, std::uint8_t build = kBuild) {
    if (!present(id, build)) return false;
    const Def d = kDefs[static_cast<std::size_t>(id)];
    if (v < d.min || v > d.max) return false;
    switch (d.kind) {
    case Kind::UsbMode: {
        if (v & usbcfg::kFlagRetiredDrive) return false;   // the drive was removed in 1.4
        const usbcfg::Setting s = usb_from(v);
        return usbcfg::same_mode(usbcfg::normalize(s, (build & kBuildNet) != 0, (build & kBuildWebusb) != 0), s);
    }
    case Kind::List:
        return uidisp::index_of(id == Id::DimAfter ? std::span<const std::uint16_t>(uidisp::kDimAfter)
                                                   : std::span<const std::uint16_t>(uidisp::kOffAfter), v) >= 0;
    default:
        return true;
    }
}

// The transport guard: a next-boot mode without the function this request came in on (HID, or the WebUSB vendor pipe)
// leaves the host no way back after the replug. Such a write needs the confirm flag.
constexpr bool drops_transport(usbcfg::Setting next, bool via_vendor) { return via_vendor ? !next.webusb : !next.hid; }

// Request: [] or [0] reads; [1, id, value u16 LE, flags] writes one row (flags bit0 = confirm), then reads.
inline constexpr std::uint8_t kOpRead = 0, kOpWrite = 1, kFlagConfirm = 1;
inline constexpr std::size_t kWriteLen = 5;

// Reply: [n, build, usb_now, value u16 LE x n]. usb_now = this boot's USB mode (usbcfg flags); the UsbLink value is the
// stored next-boot mode, so a host can say "Replug to apply" when they differ. A row the build lacks reads 0.
struct Values {
    std::array<std::uint16_t, kCount> v{};
    std::uint8_t usb_now = 0;
};
inline constexpr std::size_t kHead = 3, kReplyLen = kHead + 2 * kCount;

constexpr std::size_t encode(std::span<std::uint8_t> out, const Values& s, std::uint8_t build = kBuild) {
    if (out.size() < kReplyLen) return 0;
    out[0] = static_cast<std::uint8_t>(kCount);
    out[1] = build;
    out[2] = s.usb_now;
    for (std::size_t i = 0; i < kCount; i++) {
        out[kHead + 2 * i] = static_cast<std::uint8_t>(s.v[i] & 0xFF);
        out[kHead + 2 * i + 1] = static_cast<std::uint8_t>(s.v[i] >> 8);
    }
    return kReplyLen;
}

}  // namespace k2::setwire
