// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the remembered USB link setting (k2/drivers/usbcfg.hpp): record format, blank flash = the
// HID+WebUSB default, save and reload over a fake flash (a stored off stays off), a damaged record falls back to the default, records of older firmware with the retired
// drive flag migrate to a mode that still enumerates.
#include <cstring>

#include "k2/core/fs.hpp"
#include "ramdisk.hpp"
#include "k2/drivers/usbcfg.hpp"
#include "test_util.h"

using namespace k2;
using S = usbcfg::Setting;

namespace {
struct Vol {
    k2test::RamDisk d{96};
    fs::Fs f{d, 96};
    Vol() { bool x; f.mount_or_format(x); }
};

// A valid record with raw flag bits (older firmware wrote bit 1 for the drive).
std::array<std::uint8_t, 8> rec(std::uint8_t flags) {
    auto r = usbcfg::encode({});
    r[4] = flags;
    r[5] = static_cast<std::uint8_t>(~flags);
    return r;
}

bool same(S a, S b) { return usbcfg::same_mode(a, b); }

// A fresh K2 (no /usb.cfg) runs HID+WebUSB; a build without WebUSB runs HID; the shell follows from either.
void test_blank_flash_is_default() {
    Vol v_f; fs::Fs& f = v_f.f;
    const S s = usbcfg::load(f);
    CHECK_EQ(same(s, usbcfg::default_setting()), true);
    CHECK_EQ(same(usbcfg::default_setting(false, true), S{.hid = true, .webusb = true}), true);
    CHECK_EQ(same(usbcfg::default_setting(true, true), S{.hid = true, .webusb = true}), true);
    CHECK_EQ(same(usbcfg::default_setting(false, false), S{.hid = true}), true);   // K2_WEBUSB=0: HID
    CHECK_EQ(same(usbcfg::default_setting(true, false), S{.hid = true}), true);
    CHECK_EQ(usbcfg::shell_wanted(usbcfg::default_setting()), true);
    std::array<std::uint8_t, 8> r{};
    CHECK_EQ(usbcfg::read_record(f, r), false);
    if (usbcfg::kWebusbBuilt) CHECK_EQ(same(s, S{.hid = true, .webusb = true}), true);
    else CHECK_EQ(same(s, S{.hid = true}), true);
}

// The user chose off: a valid record with no flags stays off (it is a stored choice, not a missing record).
void test_stored_off_stays_off() {
    Vol v_f; fs::Fs& f = v_f.f;
    CHECK_EQ(usbcfg::save(f, S{}), true);
    CHECK_EQ(usbcfg::any(usbcfg::load(f)), 0);
    std::array<std::uint8_t, 8> r{};
    CHECK_EQ(usbcfg::read_record(f, r), true);
    CHECK_EQ(usbcfg::any(usbcfg::decode(r)), 0);
}

void test_save_and_reload() {
    Vol v_f; fs::Fs& f = v_f.f;
    CHECK_EQ(usbcfg::save(f, S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::load(f), S{.hid = true}), true);
    CHECK_EQ(usbcfg::save(f, S{.webusb = true}), true);
    CHECK_EQ(same(usbcfg::load(f), S{.webusb = true}), true);
    CHECK_EQ(usbcfg::save(f, S{.hid = true, .webusb = true}), true);
    CHECK_EQ(same(usbcfg::load(f), S{.hid = true, .webusb = true}), true);
    CHECK_EQ(f.exists(usbcfg::kPath), 1);
}

void test_damaged_record_is_default() {
    Vol v_f; fs::Fs& f = v_f.f;
    usbcfg::save(f, S{.hid = true});
    auto bad = usbcfg::encode(S{.hid = true});
    bad[4] ^= 0x01;                                                // flags no longer match their complement
    f.write_file(usbcfg::kPath, bad);
    CHECK_EQ(same(usbcfg::load(f), usbcfg::default_setting()), true);
    std::array<std::uint8_t, 8> r{};
    CHECK_EQ(usbcfg::read_record(f, r), false);
    Vol v_g; fs::Fs& g = v_g.f;
    usbcfg::save(g, S{.hid = true});
    auto bad2 = usbcfg::encode(S{.hid = true});
    bad2[0] = 'X';                                                 // wrong magic
    g.write_file(usbcfg::kPath, bad2);
    CHECK_EQ(same(usbcfg::load(g), usbcfg::default_setting()), true);
    const std::array<std::uint8_t, 4> shortrec{'K', '2', 'U', 'S'};   // wrong size
    g.write_file(usbcfg::kPath, shortrec);
    CHECK_EQ(same(usbcfg::load(g), usbcfg::default_setting()), true);
    CHECK_EQ(same(usbcfg::decode(bad2, true, true), S{.hid = true, .webusb = true}), true);
    CHECK_EQ(same(usbcfg::decode(bad2, false, false), S{.hid = true}), true);
}

void test_encode_decode() {
    const auto r = usbcfg::encode(S{.hid = true});
    CHECK_EQ(r[4], 1); CHECK_EQ(r[5], 0xFE);
    CHECK_EQ(same(usbcfg::decode(r), S{.hid = true}), true);
    // The retired drive bit is never written.
    for (unsigned i = 0; i < 16; i++) {
        const S s = usbcfg::from_flags(static_cast<std::uint8_t>(i), true, true);
        CHECK_EQ(usbcfg::encode(s)[4] & usbcfg::kFlagRetiredDrive, 0);
    }
}

void test_text() {
    CHECK_STR(usbcfg::describe(S{}), "off");
    CHECK_STR(usbcfg::describe(S{.hid = true}), "HID");
    CHECK_STR(usbcfg::describe(S{.hid = true, .net = true}), "HID+Net");
    CHECK_STR(usbcfg::describe(S{.webusb = true}), "WebUSB");
    CHECK_STR(usbcfg::describe(S{.hid = true, .webusb = true}), "HID+WebUSB");
}

// Records of firmware before 1.4 may carry bit 1 (the mass-storage drive). They must never boot with USB off:
// Drive -> HID, HID+Drive -> HID, WebUSB+Drive -> WebUSB, HID+WebUSB+Drive (ran as WebUSB+Drive) -> WebUSB,
// Net+Drive (ran as off) -> HID. A build without WebUSB runs every drive record as HID.
void test_retired_drive_migrates() {
    CHECK_EQ(same(usbcfg::decode(rec(2), true, true), S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(3), true, true), S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(10), true, true), S{.webusb = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(11), true, true), S{.webusb = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(6), true, true), S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(7), true, true), S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(10), true, false), S{.hid = true}), true);
    CHECK_EQ(same(usbcfg::decode(rec(2), false, false), S{.hid = true}), true);
    for (unsigned f = 0; f < 16; f++) {
        if (!(f & usbcfg::kFlagRetiredDrive)) continue;
        for (int b = 0; b < 4; b++) {
            const S s = usbcfg::decode(rec(static_cast<std::uint8_t>(f)), (b & 1) != 0, (b & 2) != 0);
            CHECK_EQ(usbcfg::any(s), true);                              // never off
            CHECK_EQ(same(s, usbcfg::normalize(s, (b & 1) != 0, (b & 2) != 0)), true);
        }
    }
    CHECK_EQ(usbcfg::has_retired_drive(rec(2)), true);
    CHECK_EQ(usbcfg::has_retired_drive(rec(9)), false);
    auto bad = rec(2); bad[5] ^= 1;
    CHECK_EQ(usbcfg::has_retired_drive(bad), false);                  // a damaged record asks for nothing
    // On flash: an old record loads as the migrated mode, and saving it clears the bit.
    Vol v_f; fs::Fs& f = v_f.f;
    f.write_file(usbcfg::kPath, rec(2));
    const S l = usbcfg::load(f);
    CHECK_EQ(l.hid, 1);
    usbcfg::save(f, l);
    std::array<std::uint8_t, 8> r{};
    std::size_t n = 0;
    CHECK_EQ(f.read_file(usbcfg::kPath, r, n) == fs::Err::Ok && n == r.size(), true);
    CHECK_EQ(usbcfg::has_retired_drive(r), false);
    CHECK_EQ(r[4], 1);
}

void test_net_mode() {
    const auto r = usbcfg::encode(S{.hid = true, .net = true});
    CHECK_EQ(r[4], 5); CHECK_EQ(r[5], 0xFA);
    const S s = usbcfg::decode(r, true);
    CHECK_EQ(s.hid, 1); CHECK_EQ(s.net, 1);
    // Net without HID is stored as HID+Net (net implies hid).
    const S n = usbcfg::normalize(S{.net = true}, true);
    CHECK_EQ(n.hid, 1); CHECK_EQ(n.net, 1);
    Vol v_f; fs::Fs& f = v_f.f;
    usbcfg::save(f, S{.hid = true, .net = true});
    CHECK_EQ(usbcfg::decode(usbcfg::encode(S{.hid = true, .net = true}), true).net, 1);
}

// The USB link page flips one row at a time; the result is always a valid mode.
void test_toggle_rows() {
    using usbcfg::Row;
    S s{};
    s = usbcfg::toggle(s, Row::Hid, true);   CHECK_EQ(s.hid, 1); CHECK_EQ(s.net, 0);
    s = usbcfg::toggle(s, Row::Net, true);   CHECK_EQ(s.hid, 1); CHECK_EQ(s.net, 1);
    s = usbcfg::toggle(s, Row::Hid, true);   // HID off takes Net with it
    CHECK_EQ(s.hid, 0); CHECK_EQ(s.net, 0);
    s = usbcfg::toggle(s, Row::Net, true);   // from off: Net on brings HID
    CHECK_EQ(s.hid, 1); CHECK_EQ(s.net, 1);
    s = usbcfg::toggle(s, Row::Net, true);
    CHECK_EQ(s.hid, 1); CHECK_EQ(s.net, 0);
}

// K2_NET=0 (the default firmware build): the network function does not exist, so a stored request for it
// runs as the rest of the record (HID+Net -> HID), the page has no Network row, and the row cannot be toggled.
void test_net_not_built() {
    using usbcfg::Row;
    CHECK_EQ(same(usbcfg::normalize(S{.hid = true, .net = true}, false), S{.hid = true}), true);
    CHECK_EQ(usbcfg::any(usbcfg::normalize(S{.net = true}, false)), 0);   // net alone was never storable
    const auto r = usbcfg::encode(S{.hid = true, .net = true});
    CHECK_EQ(same(usbcfg::decode(r, false), S{.hid = true}), true);
    CHECK_EQ(usbcfg::requests_net(r), 1);
    CHECK_EQ(usbcfg::requests_net(usbcfg::encode(S{.hid = true})), 0);
    auto bad = r; bad[5] ^= 1;
    CHECK_EQ(usbcfg::requests_net(bad), 0);
    const S t = usbcfg::toggle(S{.hid = true}, Row::Net, false);
    CHECK_EQ(t.hid, 1); CHECK_EQ(t.net, 0);
    CHECK_EQ(usbcfg::toggle(S{}, Row::Net, false).hid, 0);
    CHECK_EQ(usbcfg::rows(false, false), 1);
    CHECK_EQ(usbcfg::rows(true, false), 2);
    CHECK_EQ(usbcfg::shell_wanted(usbcfg::normalize(S{.hid = true, .net = true}, false)), 1);
}

// WebUSB (a vendor bulk interface carrying the remote protocol) replaces the HID remote channel and the Net web path.
void test_webusb_mode() {
    using usbcfg::Row;
    const auto r = usbcfg::encode(S{.webusb = true});
    CHECK_EQ(r[4], 8); CHECK_EQ(r[5], 0xF7);
    const S s = usbcfg::decode(r, true, true);
    CHECK_EQ(s.webusb, 1); CHECK_EQ(s.hid, 0); CHECK_EQ(s.net, 0);
    CHECK_EQ(usbcfg::any(s), 1);
    auto bad = r; bad[4] = 0x18; bad[5] = static_cast<std::uint8_t>(~0x18);
    CHECK_EQ(usbcfg::valid_record(bad), 0);                            // bits above bit 3 are garbage
    const S hw = usbcfg::normalize(S{.hid = true, .webusb = true}, true, true);
    CHECK_EQ(hw.webusb, 1); CHECK_EQ(hw.hid, 1);
    const S wn = usbcfg::normalize(S{.net = true, .webusb = true}, true, true);
    CHECK_EQ(wn.webusb, 1); CHECK_EQ(wn.net, 0);
    CHECK_EQ(usbcfg::shell_wanted(S{.webusb = true}), 1);
    CHECK_EQ(usbcfg::shell_wanted(S{.hid = true, .net = true}), 0);
    CHECK_EQ(usbcfg::with_shell(S{.webusb = true}).shell, 1);
    CHECK_EQ(usbcfg::any(usbcfg::decode(r, true, false)), 0);
    CHECK_EQ(usbcfg::requests_webusb(r), 1);
    CHECK_EQ(usbcfg::requests_webusb(usbcfg::encode(S{.hid = true})), 0);
    // Rows: HID, [Net], [WebUSB].
    CHECK_EQ(usbcfg::rows(false, true), 2);
    CHECK_EQ(usbcfg::rows(true, true), 3);
    CHECK_EQ(usbcfg::row_at(0, true, true) == Row::Hid, 1);
    CHECK_EQ(usbcfg::row_at(1, true, true) == Row::Net, 1);
    CHECK_EQ(usbcfg::row_at(2, true, true) == Row::Webusb, 1);
    CHECK_EQ(usbcfg::row_at(1, false, true) == Row::Webusb, 1);
    Vol v_f; fs::Fs& f = v_f.f;
    usbcfg::save(f, S{.webusb = true});
    CHECK_EQ(same(usbcfg::decode(usbcfg::encode(S{.webusb = true}), true, true), S{.webusb = true}), true);
}

void test_webusb_toggle() {
    using usbcfg::Row;
    S s{};
    s = usbcfg::toggle(s, Row::Webusb, true, true);   // from off: WebUSB alone, no HID
    CHECK_EQ(s.webusb, 1); CHECK_EQ(s.hid, 0);
    s = usbcfg::toggle(s, Row::Hid, true, true);      // HID joins as the fallback
    CHECK_EQ(s.webusb, 1); CHECK_EQ(s.hid, 1);
    s = usbcfg::toggle(s, Row::Net, true, true);      // Net replaces WebUSB
    CHECK_EQ(s.net, 1); CHECK_EQ(s.hid, 1); CHECK_EQ(s.webusb, 0);
    s = usbcfg::toggle(s, Row::Webusb, true, true);   // WebUSB on turns Net off
    CHECK_EQ(s.webusb, 1); CHECK_EQ(s.net, 0);
    CHECK_EQ(usbcfg::any(usbcfg::toggle(S{}, Row::Webusb, true, false)), 0);   // not built: no-op
    // Every reachable state is already normalized.
    for (unsigned i = 0; i < 16; i++) {
        if (i & usbcfg::kFlagRetiredDrive) continue;
        const S t = usbcfg::from_flags(static_cast<std::uint8_t>(i), true, true);
        for (Row r : {Row::Hid, Row::Net, Row::Webusb}) {
            const S u = usbcfg::toggle(t, r, true, true);
            CHECK_EQ(same(u, usbcfg::normalize(u, true, true)), true);
        }
    }
}

// The Settings row's note and the USB Link page read one truth: this boot's mode against the stored next-boot mode.
void test_link_note() {
    const S hid_web{.hid = true, .webusb = true};
    const S running = usbcfg::with_shell(hid_web);   // this boot's setting carries the derived shell flag
    CHECK_EQ(usbcfg::same_mode(running, hid_web), true);
    CHECK_STR(usbcfg::link_note(running, hid_web).c_str(), "HID+WebUSB active");
    CHECK_STR(usbcfg::link_note(S{}, S{}).c_str(), "USB link off");
    CHECK_EQ(usbcfg::same_mode(running, S{.hid = true}), false);
    CHECK_STR(usbcfg::link_note(running, S{.hid = true}).c_str(), "HID after a replug");
    CHECK_STR(usbcfg::link_note(running, S{}).c_str(), "USB off after a replug");
    CHECK_STR(usbcfg::link_note(S{}, S{.webusb = true}).c_str(), "WebUSB after a replug");
    int longest = 0;   // every pair of modes fits the focused row's note line (31 characters of font 12)
    for (unsigned a = 0; a < 16; a++)
        for (unsigned b = 0; b < 16; b++) {
            const S x = usbcfg::from_flags(static_cast<std::uint8_t>(a), true, true);
            const S y = usbcfg::from_flags(static_cast<std::uint8_t>(b), true, true);
            const int n = int(usbcfg::link_note(x, y).view().size());
            if (n > longest) longest = n;
        }
    CHECK_EQ(longest <= 31, true);
}
}  // namespace

int main() {
    test_link_note();
    test_webusb_mode();
    test_webusb_toggle();
    test_net_not_built();
    test_blank_flash_is_default();
    test_save_and_reload();
    test_stored_off_stays_off();
    test_damaged_record_is_default();
    test_encode_decode();
    test_text();
    test_retired_drive_migrates();
    test_net_mode();
    test_toggle_rows();
    return test_report("test_usbcfg");
}
