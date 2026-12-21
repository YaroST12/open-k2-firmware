// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remembered USB link setting on the littlefs volume. See include/k2/drivers/usbcfg.hpp.
#include "k2/core/log.hpp"
#include "k2/core/change_events.hpp"
#include "k2/drivers/usbcfg.hpp"

#include <cstring>

#include "k2/core/eekeep.hpp"
#include "k2/drivers/flash.hpp"
#include "k2/drivers/fs_flash.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/strpack.hpp"

namespace k2::usbcfg {

#if !K2_NET
// This build has no network function (K2_NET=0): a stored HID+Net record runs as the rest of it. The record
// stays on flash untouched, so a K2_NET=1 build reads it again.
static void note_net_dropped(fs::Fs& f) {
    std::array<std::uint8_t, 8> r{};
    std::size_t n = 0;
    if (f.read_file(kPath, r, n) != fs::Err::Ok || n != r.size() || !requests_net(r)) return;
    K2LOG("[USBCFG] net not built (K2_NET=0): stored %s runs as %s\n", describe(decode(r, true)), describe(decode(r)));
}
#endif

#if !K2_WEBUSB
// Same for WebUSB (K2_WEBUSB=0): the stored record keeps the flag for a K2_WEBUSB=1 build.
static void note_webusb_dropped(fs::Fs& f) {
    std::array<std::uint8_t, 8> r{};
    std::size_t n = 0;
    if (f.read_file(kPath, r, n) != fs::Err::Ok || n != r.size() || !requests_webusb(r)) return;
    K2LOG("[USBCFG] webusb not built (K2_WEBUSB=0): stored %s runs as %s\n", describe(decode(r, kNetBuilt, true)), describe(decode(r, kNetBuilt, false)));
}
#endif

// A record of older firmware with the retired drive flag: store the mode decode() turned it into, so the USB Link page and
// the remote read a mode this firmware can set.
static void migrate_drive(fs::Fs& f) {
    std::array<std::uint8_t, 8> r{};
    std::size_t n = 0;
    if (f.read_file(kPath, r, n) != fs::Err::Ok || n != r.size() || !has_retired_drive(r)) return;
    const Setting s = decode(r);
    const bool ok = save(f, s);
    K2LOG("[USBCFG] drive removed: stored mode now %s (%s)\n", describe(s), ok ? K2_P("saved") : K2_P("FLASH ERROR"));
}

// What flash holds, kept in RAM: init() reads it, set() updates it when flash took the write. The Settings row reads
// stored() on every repaint, so it must not cost a file read.
static Setting g_stored{};

void init() {
    fs::Fs& f = fs::instance();
#if !K2_NET
    note_net_dropped(f);
#endif
#if !K2_WEBUSB
    note_webusb_dropped(f);
#endif
    g_stored = load(f);   // the default when the file is missing or damaged
    migrate_drive(f);
    std::array<std::uint8_t, 8> rec{};
    if (read_record(f, rec)) {
        eekeep::usb_want(encode(g_stored)[4]);   // the EEPROM copy follows the file (written once the loop is quiet)
    } else if (const auto flags = eekeep::usb_flags()) {
        // No valid /usb.cfg (a clean flash, a wiped volume or a damaged file): the copy in the settings EEPROM, kept through all.
        std::array<std::uint8_t, 8> r = encode({});
        r[4] = *flags;
        r[5] = static_cast<std::uint8_t>(~*flags);
        g_stored = decode(r);
        K2LOG("[USBCFG] no valid /usb.cfg: %s from the settings EEPROM\n", describe(g_stored));
    }
    current = with_shell(g_stored);
}

Setting stored() { return g_stored; }

bool set(Setting s) {
    const bool ok = save(fs::instance(), s);
    if (ok) g_stored = s;
    events::mark(events::kSettings);
    eekeep::usb_want(encode(s)[4]);
    K2LOG("[USBCFG] next boot: %s (%s)\n", describe(s), ok ? K2_P("saved") : K2_P("FLASH ERROR"));
    return ok;
}

}  // namespace k2::usbcfg
