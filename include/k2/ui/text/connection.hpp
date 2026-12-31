// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Who's attached copy: every fixed string the page shows, in one place, each table checked against the box it is drawn into.
// Layout and rules: docs/ui/UI_SYSTEM.md 5.8 (verdict band), 6 (copy), 7.13 (decisions). An empty tab is a verdict band (a
// dash and the word in font 24 from x32) over ONE line of font 16 at x6; footers state a fact and never name a key.
#pragma once
#include "k2/ui/trunc.hpp"

namespace k2::text::conn {

// The verdict band's word: font 24 (12 px a cell) from x32 to x220.
inline constexpr int kBandWordPx = 188;
// The one line under the band: font 16 (8 px a cell) from x6 to x218, 26 cells.
inline constexpr int kLinePx = 212;

// ---- empty tabs: the band word, then the one line ------------------------------------------------------------------
// The cable tab names the action that fills it (kReadEmarker is the Cable page's action). The offers tab names no test:
// the "Tests: Light, PD" caption left with the untangled tests (user 2026-12-19), so its line stays empty.
inline constexpr const char *kOffersNone = K2_P("No offers read");
inline constexpr const char *kReadEmarker = K2_P("Read e-marker");
inline constexpr const char *kCableNone = K2_P("Not read"),          *kCableNoneL = K2_P("Use Read e-marker");
// Source tab
inline constexpr const char *kDetached = K2_P("Detached by USB"),   *kDetachedL = K2_P("Use Reset & re-read");
inline constexpr const char *kLineInUse = K2_P("Line in use"),       *kLineInUseL = K2_P("VBUS live, no source PD");
inline constexpr const char *kCrossed = K2_P("CC CROSSED"),          *kCrossedL = K2_P("Flip one of the two cables");
inline constexpr const char *kFlip = K2_P("FLIP A CABLE?"),          *kFlipL = K2_P("Charger waits, no answer");
inline constexpr const char *kAsleep = K2_P("Source asleep"),        *kAsleepL = K2_P("Reset & re-read wakes it");
inline constexpr const char *kWaiting = K2_P("Charger waiting"),     *kWaitingL = "";
inline constexpr const char *kDualRole = K2_P("Dual-role port"),     *kDualRoleL = K2_P("Use Reset & re-read");
inline constexpr const char *kNoCharger = K2_P("No charger"),        *kNoChargerL = K2_P("Use either port");
// Sink tab
inline constexpr const char *kDevInUse = K2_P("Device in use"),      *kDevInUseL = K2_P("Ask to identify device");
inline constexpr const char *kDualRoleSinkHint = K2_P("Ask to read sink caps");
inline constexpr const char *kNoDevice = K2_P("No sink");
// "Ask device" on an attached source: while it runs, then a source with no sign of a sink side.
inline constexpr const char *kAsking = K2_P("Asking"),               *kAskingL = K2_P("for a sink side");
inline constexpr const char *kChargerOnlyL = K2_P("Charger only, no sink side");
// After the hand-back's Hard Reset the far sink made no Request (k2/core/handback.hpp): only a replug lets it ask.
inline constexpr const char *kReplugFastL = K2_P("Replug for fast charge");
inline constexpr std::string_view kHandedBackToast = K2_PSV("Handed back to the charger");
inline constexpr const char *kNoDevDirectL = K2_P("Plug into the other port"), *kNoDevViaL = K2_P("Charger only in this setup"),
                            *kNoDevL = K2_P("Plug into either port");
// Cable tab (Cable and Sink heads in sentence case, user 2026-11-29; one word for one state: "Not read")
inline constexpr const char *kCableNotRead = K2_P("Not read");
// One action per state, true for it: Read e-marker reads with a charger plugged in too (VCONN, then a CC cycle or the REBOOT
// CHARGER ask on a miss), so no hint says "unplug"; a chip silent alone is the worn port or a chip that wants a charger's VCONN.
// Inline only the charger's attach query reads it (the listen-miss toast says the same); beside a waiting charger Reset & re-read
// wakes it so it asks at attach.
inline constexpr const char *kReplugToRead = K2_P("Replug charger to read"), *kCableResetL = K2_P("Charger: Reset & re-read");
inline constexpr const char *kChipSilent = K2_P("Chip, no answer"),  *kChipSilentL = K2_P("Wiggle, or use a charger");
inline constexpr const char *kNoChip = K2_P("No chip"),        *kNoChipL = K2_P("Plain cable, no e-marker");
inline constexpr const char *kNoCable = K2_P("No cable"),            *kNoCableL = K2_P("Charger plugged in direct");
inline constexpr const char *kNoCableRead = kCableNotRead,          *kNoCableReadL = kCableNoneL;
// A read the PD chip cut (its VCONN switch tripped): the band says "Not read", the line why (k2/pd/cable_fact.hpp names).
inline constexpr const char *kVconnOcpL = K2_P("VCONN overcurrent"),  *kChipHotL = K2_P("PD chip overtemp");

inline constexpr const char *kBandWords[] = {kOffersNone, kCableNone, kDetached, kLineInUse, kCrossed, kFlip, kAsleep, kWaiting, kDualRole, kNoCharger, kDevInUse,
                                             kNoDevice, kAsking, kCableNotRead, kChipSilent, kNoChip, kNoCable, kNoCableRead};
static_assert(all_fit_p(kBandWords, 12, kBandWordPx), "a Who's attached band word is wider than the band");
inline constexpr const char *kLines[] = {kCableNoneL, kDetachedL, kLineInUseL, kCrossedL, kFlipL, kAsleepL, kWaitingL, kDualRoleL, kNoChargerL,
                                         kDevInUseL, kDualRoleSinkHint, kAskingL, kChargerOnlyL, kNoDevDirectL, kNoDevViaL, kNoDevL, kReplugToRead, kReplugFastL, kCableResetL,
                                         kChipSilentL, kNoChipL, kNoCableL, kNoCableReadL, kVconnOcpL, kChipHotL};
static_assert(all_fit_p(kLines, 8, kLinePx), "a Who's attached line is wider than 26 cells");

// ---- no PD this attach: the band, one line, then the measured rows ---------------------------------------------------
inline constexpr const char *kNoPd = K2_P("No PD");
inline constexpr const char *kNoPdNeverL = K2_P("No PD offers seen");            // Source tab, and a sink when no PD offers were seen
inline constexpr const char *kNoPdUnansweredL = K2_P("PD offers went unanswered");  // Sink tab: the device took power, never talked
inline constexpr const char *kNoPdLines[] = {kNoPdNeverL, kNoPdUnansweredL};
static_assert(all_fit_p(kNoPdLines, 8, kLinePx), "a no-PD line is wider than 26 cells");
// pattern vbus-cut-rp-stays: the charger cut VBUS under our Rd and kept its Rp (no PD); the K2 holds its Rd on that line (no retry
// of its own, so the charger's other port keeps power). Only what the lines show (user 2026-12-16): the cause is not observable.
inline constexpr const char *kCutHead = K2_P("VBUS cut"), *kCutL = K2_P("Rp kept, no VBUS"), *kCutL2 = K2_P("Rd held on CC");   // + the line digit
inline constexpr const char *kCutLines[] = {kCutL, K2_P("Rd held on CC2")};
static_assert(all_fit_p(kCutLines, 8, kLinePx), "a VBUS-cut line is wider than 26 cells");

// ---- footers (at most 27 characters, facts, no key names; the Source hint names an action, not a key) -----------------------------------------------------------
inline constexpr const char *kSourceUnread = K2_P("Not asked. Reset & re-read");   // the attach's auto read did not run (a tool, inline or passive link)
inline constexpr const char *kCableUnread = K2_P("Cable not fully read yet");
inline constexpr const char *kSinkUnread = K2_P("Sink caps not read yet");
inline constexpr const char *kArmedBar = K2_P("Armed. Replug to apply");
inline constexpr const char *kReadingCharger = K2_P("Reading charger ");   // + "n/m" while a survey runs (the survey only asks the charger)
inline constexpr const char *kFooters[] = {kSourceUnread, kCableUnread, kSinkUnread, kArmedBar};
static_assert(all_fit_p(kFooters, 8, 27 * 8), "a Who's attached footer is over 27 characters");
static_assert(strpack::cells_packed(kReadingCharger) + 5 <= 27, "\"Reading charger nn/nn\" fits the status line");
inline constexpr const char *kWakingCharger = K2_P("Waking charger");   // the Charger overview woke a sleeping source by itself (toast, 24 cells)
static_assert(strpack::cells_packed(kWakingCharger) <= 24, "the wake toast fits the op buffer");

// ---- Overview and action row copy (width-checked against RowList / 208 px slice canvas) --------------------------
inline constexpr int kActionLabelMaxPx = 128;   // 16 cells of S16 beside a right-side tail/pill
inline constexpr int kActionNoteMaxPx = 174;    // kit::kNoteMaxPx (29 cells of font 12)
inline constexpr int kSliceLineMaxPx = 192;     // 32 cells of font 12 (x8..200 on 208 px canvas)

inline constexpr const char *kActResetLink = K2_P("Reset & re-read");
inline constexpr const char *kActionLabels[] = {kActResetLink, kReadEmarker};
static_assert(all_fit_p(kActionLabels, 8, kActionLabelMaxPx), "an action row label is wider than the row box");

inline constexpr std::string_view kNoteResetArmed = K2_PSV("Hard Reset drops VBUS ~0.8s");
inline constexpr std::string_view kNoteReadEpr = K2_PSV("As a 5A cable. VBUS drops");
inline constexpr std::string_view kNoteReadEprSelf = K2_PSV("As a 5A cable. K2 reboots");   // the charger powers the K2 (Ui::present_reboots)
inline constexpr std::string_view kNoteResetCharger = K2_PSV("Reset link and read offers");
inline constexpr std::string_view kNoteLearnInline = K2_PSV("Best inline: K2 on a charger");   // Save as twin (user 2026-12-01)
inline constexpr std::string_view kActionNotes[] = {kNoteResetArmed, kNoteReadEpr,    kNoteReadEprSelf, kNoteResetCharger, kNoteLearnInline};
static_assert(all_fit_p(kActionNotes, 6, kActionNoteMaxPx), "an action row note is wider than kit::kNoteMaxPx");

inline constexpr const char *kSliceTagCharger = K2_P("CHARGER");
inline constexpr const char *kSliceTagCable = K2_P("CABLE");
inline constexpr const char *kSliceTagSink = "SINK";
inline constexpr const char *kSliceBottleneck = K2_P("Bottleneck: caps link");
static_assert(fits_px_p(6, kSliceBottleneck, kSliceLineMaxPx), "an Overview slice line is wider than 32 cells");
static_assert(fits_px_p(6, kDualRoleL, kSliceLineMaxPx) && fits_px_p(6, kDualRoleSinkHint, kSliceLineMaxPx) &&
              fits_px_p(6, kChargerOnlyL, kSliceLineMaxPx),
              "a DRP Overview slice line is wider than 32 cells");

}  // namespace k2::text::conn
