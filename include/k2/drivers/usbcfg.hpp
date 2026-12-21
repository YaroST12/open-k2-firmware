// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The remembered USB link setting. A fresh K2 comes up with HID+WebUSB (HID alone in a build without WebUSB); the user
// can turn it off, or pick another mode, in Settings > USB Link. Off is a stored choice: the device then does not
// enumerate at all.
// The choice lives in the file /usb.cfg of the littlefs volume (k2/core/fs.hpp), as an 8-byte record:
// "K2US", flags (bit0 hid, bit1 retired drive, bit2 net, bit3 webusb), ~flags, 2 zero bytes. Missing or damaged = the default
// mode (init() prefers the settings EEPROM copy of the choice over it). The record was a raw flash page (0x080E6000) before
// littlefs. A change takes effect at the next boot, because the configuration descriptor is built once before the host
// sees the device.
// DFU entry (MINUS held at plug-in) is the bootloader's and is never affected.
#pragma once
#include <array>
#include <cstdint>
#include <string_view>

#include "k2/core/build_config.h"
#include "k2/core/fs.hpp"

namespace k2::usbcfg {

// Is the network function part of this build (K2_NET, k2/core/build_config.h)? The functions below take it as a
// defaulted argument rather than testing the macro in their bodies, so one host build covers both cases.
inline constexpr bool kNetBuilt = K2_NET != 0;
// Is the WebUSB transport part of this build (K2_WEBUSB)? Same argument convention as net_built.
inline constexpr bool kWebusbBuilt = K2_WEBUSB != 0;

inline constexpr std::uint32_t kLegacyAddr = 0x080E6000;   // pre-littlefs raw page, read once for the import
inline constexpr const char* kPath = "/usb.cfg";   // k2-plain: littlefs path
inline constexpr std::array<std::uint8_t, 4> kMagic{'K', '2', 'U', 'S'};

struct Setting {
    bool hid = false;     // the HID logger + remote channel (interface 0)
    bool net = false;     // CDC-NCM network link + web dashboard (implies hid)
    bool shell = false;   // CDC-ACM debug shell; derived, never stored: on with HID or WebUSB unless Net (see with_shell)
    bool webusb = false;  // the WebUSB vendor interface carrying the remote protocol (replaces HID; K2_WEBUSB builds only)
};
constexpr bool any(Setting s) { return s.hid || s.net || s.webusb; }

// Valid modes: off, HID, HID+Net, WebUSB, HID+WebUSB. Net implies HID. WebUSB replaces the Net web path, so WebUSB+Net
// runs as WebUSB. Without the network function (K2_NET=0) or the WebUSB transport (K2_WEBUSB=0) a request for it is
// dropped, and what else the record says stays: HID+Net runs as HID.
constexpr Setting normalize(Setting s, bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    if (!net_built) s.net = false;
    if (!webusb_built) s.webusb = false;
    if (s.webusb) s.net = false;
    if (s.net) s.hid = true;
    return s;
}

// The debug shell (k2/core/shell.hpp) is a CDC-ACM function added whenever HID or WebUSB is on and Net is not
// (Net has its own web remote). It is not a user setting and not stored: init() derives it.
constexpr bool shell_wanted(Setting s) { return (s.hid || s.webusb) && !s.net; }
constexpr Setting with_shell(Setting s) { s.shell = shell_wanted(s); return s; }

// The rows of the USB link page. toggle() flips one and keeps the result a valid mode:
// Net turns HID on and WebUSB off, HID off turns Net off, WebUSB on turns Net off.
enum class Row : std::uint8_t { Hid, Net, Webusb };

// Without the network function the Net row does not exist, without the WebUSB transport the WebUSB row does not: the page
// shows rows(false, false) = 1 and those toggles are no-ops. The page lists HID, [Net], [WebUSB] in that order.
constexpr int rows(bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    return 1 + (net_built ? 1 : 0) + (webusb_built ? 1 : 0);
}
constexpr Row row_at(int i, bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    if (i == 0) return Row::Hid;
    if (i == 1 && net_built) return Row::Net;
    (void)webusb_built;
    return Row::Webusb;
}

constexpr Setting toggle(Setting s, Row r, bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    switch (r) {
        case Row::Hid:
            s.hid = !s.hid;
            if (!s.hid) s.net = false;
            break;
        case Row::Net:
            if (!net_built) break;
            s.net = !s.net;
            if (s.net) { s.hid = true; s.webusb = false; }
            break;
        case Row::Webusb:
            if (!webusb_built) break;
            s.webusb = !s.webusb;
            if (s.webusb) s.net = false;
            break;
    }
    return s;
}

// What this boot runs with. The firmware sets it from flash before usb::init(); the host tests of
// the descriptors leave the default (HID) unless they set a mode.
inline Setting current{true};

// Record flag bits. Bit 1 was the mass-storage drive (removed in 1.4): reserved, never written; decode() migrates it.
inline constexpr std::uint8_t kFlagHid = 1, kFlagRetiredDrive = 2, kFlagNet = 4, kFlagWebusb = 8;

constexpr std::array<std::uint8_t, 8> encode(Setting s) {
    const std::uint8_t f = static_cast<std::uint8_t>((s.hid ? kFlagHid : 0) | (s.net ? kFlagNet : 0) | (s.webusb ? kFlagWebusb : 0));
    return {kMagic[0], kMagic[1], kMagic[2], kMagic[3], f, static_cast<std::uint8_t>(~f), 0, 0};
}

constexpr bool valid_record(const std::array<std::uint8_t, 8>& r) {
    for (std::size_t i = 0; i < kMagic.size(); i++) if (r[i] != kMagic[i]) return false;
    return static_cast<std::uint8_t>(r[4] ^ r[5]) == 0xFF && !(r[4] & ~15u);
}

// The mode a flag byte asks for. A retired drive flag (records of older firmware) keeps USB alive: beside WebUSB the
// mode stays WebUSB (what WebUSB+Drive ran as besides the drive), otherwise HID comes on (Drive and HID+Drive -> HID).
constexpr Setting from_flags(std::uint8_t f, bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    Setting s{.hid = (f & kFlagHid) != 0, .net = (f & kFlagNet) != 0, .shell = false, .webusb = (f & kFlagWebusb) != 0};
    if (f & kFlagRetiredDrive) {
        if (s.webusb && webusb_built) s.hid = false;
        else s.hid = true;
        s.net = false;
    }
    return normalize(s, net_built, webusb_built);
}

// What a K2 with no (or a damaged) record runs: HID+WebUSB, normalized for the build.
constexpr Setting default_setting(bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    return normalize(Setting{.hid = true, .net = false, .shell = false, .webusb = true}, net_built, webusb_built);
}

constexpr Setting decode(const std::array<std::uint8_t, 8>& r, bool net_built = kNetBuilt, bool webusb_built = kWebusbBuilt) {
    if (!valid_record(r)) return default_setting(net_built, webusb_built);
    return from_flags(r[4], net_built, webusb_built);
}

// A valid record whose net / webusb flag is set: usbcfg::init() logs it when this build lacks that function.
constexpr bool requests_net(const std::array<std::uint8_t, 8>& r) { return valid_record(r) && (r[4] & kFlagNet) != 0; }
constexpr bool requests_webusb(const std::array<std::uint8_t, 8>& r) { return valid_record(r) && (r[4] & kFlagWebusb) != 0; }
// A valid record of older firmware that still carries the retired drive flag: init() rewrites it as decode() reads it.
constexpr bool has_retired_drive(const std::array<std::uint8_t, 8>& r) { return valid_record(r) && (r[4] & kFlagRetiredDrive) != 0; }

// k2-plain-begin: constexpr LinkNote copies raw bytes; tests compare
constexpr const char* describe(Setting s) {
    if (s.net) return "HID+Net";
    if (s.webusb) return s.hid ? "HID+WebUSB" : "WebUSB";
    return s.hid ? "HID" : "off";
}

// The same USB mode, the derived shell flag aside (this boot's setting carries it, the stored one never does).
[[gnu::noinline]] constexpr bool same_mode(Setting a, Setting b) {
    return a.hid == b.hid && a.net == b.net && a.webusb == b.webusb;
}

// One line of text, at most 31 characters (the focused row's note in font 12).
struct LinkNote {
    char s[32] = {};
    std::uint8_t n = 0;
    constexpr void put(const char* t) { while (*t && n < sizeof s - 1) s[n++] = *t++; }
    constexpr std::string_view view() const { return {s, n}; }
    constexpr const char* c_str() const { return s; }
};
// The USB link in one line, from this boot's mode and the stored next-boot mode: what the USB Link page's footer says
// ("Active this boot", "USB link off", "Replug to apply"), with the mode named. The Settings row shows it.
constexpr LinkNote link_note(Setting now, Setting next) {
    LinkNote t;
    if (!same_mode(now, next)) {
        t.put(any(next) ? describe(next) : "USB off");
        t.put(" after a replug");
    } else if (any(now)) {
        t.put(describe(now));
        t.put(" active");
    } else {
        t.put("USB link off");
    }
    return t;
}
// k2-plain-end

// The file's record when it is there, the right size and valid.
inline bool read_record(fs::Fs& f, std::array<std::uint8_t, 8>& r) {
    std::size_t n = 0;
    return f.read_file(kPath, r, n) == fs::Err::Ok && n == r.size() && valid_record(r);
}

// The stored setting; the default when the file is missing or damaged.
inline Setting load(fs::Fs& f) {
    std::array<std::uint8_t, 8> r{};
    return read_record(f, r) ? decode(r) : default_setting();
}

inline bool save(fs::Fs& f, Setting s) {
    const auto r = encode(s);
    return f.write_file(kPath, r) == fs::Err::Ok;
}

// Firmware side (src/drivers/usbcfg.cpp, not linked into the host tests).
void init();                    // load the stored setting into `current`; call before usb::init()
Setting stored();               // what flash holds now (the setting for the next boot), cached: no file read
bool set(Setting s);            // write the next-boot setting; true when flash took it

}  // namespace k2::usbcfg
