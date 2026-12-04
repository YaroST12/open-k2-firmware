// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// USB link = HID only: one interface, the same HID bytes as the HID-only golden
// configuration, so the host sees exactly the M1 logger.
#include "../src/drivers/usb_descriptors.cpp"
#include "usb_desc_check.hpp"

int main() {
    k2::usbcfg::current = {.hid = true};
    check_common();
    const std::uint8_t* c = tud_descriptor_configuration_cb(0);
    CHECK_EQ(same(c, golden::config), 1);
    // No configuration carries a mass-storage interface (class 08) any more, nor EP2 bulk.
    for (unsigned f = 0; f < 16; f++) {
        k2::usbcfg::current = k2::usbcfg::with_shell(k2::usbcfg::from_flags(static_cast<std::uint8_t>(f)));
        if (!k2::usbcfg::any(k2::usbcfg::current)) continue;
        c = tud_descriptor_configuration_cb(0);
        const unsigned total = c[2] | (c[3] << 8);
        for (unsigned i = 0; i < total; i += c[i]) {
            if (c[i + 1] == TUSB_DESC_INTERFACE) CHECK_EQ(c[i + 5] != TUSB_CLASS_MSC, 1);
            if (c[i + 1] == TUSB_DESC_ENDPOINT) CHECK_EQ(c[i + 2] != 0x02 && !(c[i + 2] == 0x82 && c[i + 3] == 2), 1);
        }
    }
    k2::usbcfg::current = {.hid = true};
    return test_report("test_usb_desc_hidonly");
}
