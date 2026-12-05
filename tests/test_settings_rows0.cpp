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

// 9 settings, Display (heading + 3), Home boxes (heading + 4), Memory (heading + 9 + Scrub), System (heading + 10), Boot info.
static_assert(SettingsPage::kRows == 41, "the K2 page rows without Screenshot");
static_assert(SettingsPage::kUnitsRow == 6);
static_assert(SettingsPage::kSweepRow == 7);
static_assert(SettingsPage::kLongBackRow == 8);
static_assert(SettingsPage::kDisplayRow == 10);
static_assert(SettingsPage::kHomeBoxesRow == 14);
static_assert(SettingsPage::kResetBoxesRow == 17);
static_assert(SettingsPage::kMemoryRow == 19);
static_assert(SettingsPage::kScrubRow == 28);
static_assert(SettingsPage::kSystemRow == 30);
static_assert(SettingsPage::kDiagRow == 35);
static_assert(SettingsPage::kBootRow == 40);
static_assert(SettingsPage::kBootRow == SettingsPage::kRows - 1);

int main() {
    // Runtime copies of the compile-time facts, so the run shows what was checked.
    constexpr int rows = SettingsPage::kRows;
    CHECK_EQ(rows, 41);
    return test_report("test_settings_rows0");
}
