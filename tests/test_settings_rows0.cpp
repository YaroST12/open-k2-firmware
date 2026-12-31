// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Settings page's row constants in the default firmware build (K2_SCREENSHOT=0: no Screenshot row). The host tests
// build with K2_SCREENSHOT=1, so this one object is built with K2_SCREENSHOT=0 (the Makefile sets HOST_K2_SCREENSHOT=0 for
// it, as test_usb_desc_nonet does for K2_NET). ui_pages.cpp static_asserts the same constants against its SettingRow enum in
// whichever build compiles it; this pins the numbers the K2_SCREENSHOT=0 image really has.
#include "k2/core/build_config.h"
#include "k2/ui/ui_pages.hpp"
#include "test_util.h"

using namespace k2;

#if K2_SCREENSHOT
#error "test_settings_rows0 is the K2_SCREENSHOT=0 object"
#endif

// 6 settings (Scan setup opens its own page), Display (heading + 3), Home boxes (heading + 4), USB (heading + a row per function),
// QR codes (heading + Boot info, Share log), Memory (heading + 9 + Scrub), System (heading + 10).
constexpr int kUsb = usbcfg::rows();
static_assert(SettingsPage::kRows == 41 + kUsb, "the K2 page rows without Screenshot");
static_assert(SettingsPage::kCtRow == 0);
static_assert(SettingsPage::kAutorotateRow == 1);
static_assert(SettingsPage::kWakeRow == 4);
static_assert(SettingsPage::kLongBackRow == 5);
static_assert(SettingsPage::kDisplayRow == 7);
static_assert(SettingsPage::kHomeBoxesRow == 11);
static_assert(SettingsPage::kResetBoxesRow == 14);
static_assert(SettingsPage::kUsbRow == 16);
static_assert(SettingsPage::kBootRow == 17 + kUsb);
static_assert(SettingsPage::kMemoryRow == 20 + kUsb);
static_assert(SettingsPage::kScrubRow == 29 + kUsb);
static_assert(SettingsPage::kSystemRow == 31 + kUsb);
static_assert(SettingsPage::kDiagRow == 36 + kUsb);

int main() {
    // Runtime copies of the compile-time facts, so the run shows what was checked.
    constexpr int rows = SettingsPage::kRows;
    CHECK_EQ(rows, 41 + kUsb);
    return test_report("test_settings_rows0");
}
