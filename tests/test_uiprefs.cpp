// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host tests for the remembered user preferences (k2/ui/uiprefs.hpp): record format, blank flash =
// defaults, save and reload over a fake flash, a damaged record falls back to the defaults.
#include <cstring>

#include "k2/drivers/flash.hpp"
#include "k2/core/fs.hpp"
#include "ramdisk.hpp"
#include "k2/ui/uiprefs.hpp"
#include "test_util.h"

using namespace k2;

namespace {
struct Vol {
    k2test::RamDisk d{96};
    fs::Fs f{d, 96};
    Vol() { bool x; f.mount_or_format(x); }
};

void test_blank_is_default() {
    Vol v; fs::Fs& f = v.f;
    CHECK_EQ(uiprefs::load(f).qc_after_pd, 0);
}

void test_save_and_reload() {
    Vol v; fs::Fs& f = v.f;
    CHECK_EQ(uiprefs::save(f, {true}) == true, 1);
    CHECK_EQ(uiprefs::load(f).qc_after_pd, 1);
    CHECK_EQ(uiprefs::save(f, {false}) == true, 1);
    CHECK_EQ(uiprefs::load(f).qc_after_pd, 0);
    CHECK_EQ(uiprefs::save(f, {true}) == true, 1);
    CHECK_EQ(uiprefs::load(f).qc_after_pd, 1);
}

void test_record_format() {
    const auto r = uiprefs::encode({true});
    const std::array<std::uint8_t, 8> want{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};
    CHECK_EQ(r == want, 1);
    CHECK_EQ(uiprefs::decode(r).qc_after_pd, 1);
}

void test_damage_falls_back() {
    auto r = uiprefs::encode({true});
    r[5] ^= 1;                                  // complement mismatch
    CHECK_EQ(uiprefs::decode(r).qc_after_pd, 0);
    r = uiprefs::encode({true});
    r[0] = 'X';                                 // wrong magic
    CHECK_EQ(uiprefs::decode(r).qc_after_pd, 0);
    r = uiprefs::encode({true});
    r[4] = 4; r[5] = 0xFB;                      // unknown flag bit
    CHECK_EQ(uiprefs::decode(r).qc_after_pd, 0);
}

void test_screenshot_switch() {
    CHECK_EQ(uiprefs::Prefs{}.screenshot, 1);                          // default on
    CHECK_EQ(uiprefs::decode(uiprefs::encode({false, true})).screenshot, 1);
    const auto off = uiprefs::encode({false, false});
    const std::array<std::uint8_t, 8> want{'K', '2', 'U', 'P', 2, 0xFD, 0, 0};
    CHECK_EQ(off == want, 1);
    CHECK_EQ(uiprefs::decode(off).screenshot, 0);
    CHECK_EQ(uiprefs::decode(off).qc_after_pd, 0);
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};   // record from before the switch
    CHECK_EQ(uiprefs::decode(old).screenshot, 1);
    CHECK_EQ(uiprefs::decode(old).qc_after_pd, 1);
    std::array<std::uint8_t, 8> bad = off; bad[5] ^= 1;               // damaged = defaults = on
    CHECK_EQ(uiprefs::decode(bad).screenshot, 1);
}

void test_smoothing_preset() {
    using smoothing::Preset;
    CHECK_EQ(uiprefs::Prefs{}.smoothing == Preset::Medium, 1);          // default
    // the default adds nothing to the record: byte 6 stays 0, so the file is the one older firmware wrote
    const std::array<std::uint8_t, 8> plain{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};
    CHECK_EQ(uiprefs::encode({true, true, Preset::Medium}) == plain, 1);
    CHECK_EQ(uiprefs::decode(plain).smoothing == Preset::Medium, 1);    // an old record = the default
    // the other presets are stored as 1 + index in byte 6, flags untouched
    const std::array<std::uint8_t, 8> off{'K', '2', 'U', 'P', 1, 0xFE, 1, 0};
    CHECK_EQ(uiprefs::encode({true, true, Preset::Off}) == off, 1);
    const std::array<std::uint8_t, 8> high{'K', '2', 'U', 'P', 2, 0xFD, 4, 0};
    CHECK_EQ(uiprefs::encode({false, false, Preset::High}) == high, 1);
    for (unsigned i = 0; i < smoothing::kPresetCount; i++) {
        const Preset p = static_cast<Preset>(i);
        const auto back = uiprefs::decode(uiprefs::encode({true, false, p}));
        CHECK_EQ(back.smoothing == p, 1);
        CHECK_EQ(back.qc_after_pd, 1);
        CHECK_EQ(back.screenshot, 0);
    }
    // an unknown byte 6 keeps the flags and falls back to the default preset
    std::array<std::uint8_t, 8> odd = plain; odd[6] = 9;
    CHECK_EQ(uiprefs::decode(odd).smoothing == Preset::Medium, 1);
    CHECK_EQ(uiprefs::decode(odd).qc_after_pd, 1);
    // survives the file system
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, {false, true, Preset::Low}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).smoothing == Preset::Low, 1);
}

void test_orientation_byte() {
    using uiprefs::Prefs;
    // Defaults add nothing: byte 7 stays 0 (auto rotation, buttons not rotated), the file older firmware wrote.
    const std::array<std::uint8_t, 8> plain{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};
    CHECK_EQ(Prefs{}.rotation_manual, 0);
    CHECK_EQ(Prefs{}.rotation, 0);
    CHECK_EQ(Prefs{}.rotate_buttons, 0);
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true}) == plain, 1);
    const Prefs old = uiprefs::decode(plain);   // an old record (byte 7 = 0) reads as today's defaults
    CHECK_EQ(old.rotation_manual, 0); CHECK_EQ(old.rotation, 0); CHECK_EQ(old.rotate_buttons, 0);
    // byte 7: bit0..1 manual rotation, bit2 manual (0 = auto), bit3 rotate buttons; flags and smoothing stay put
    const std::array<std::uint8_t, 8> m270{'K', '2', 'U', 'P', 1, 0xFE, 0, 0x07};
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true, .rotation_manual = true, .rotation = 3}) == m270, 1);
    const std::array<std::uint8_t, 8> btn{'K', '2', 'U', 'P', 1, 0xFE, 0, 0x08};
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true, .rotate_buttons = true}) == btn, 1);
    // the rotation value alone (auto mode) is stored but means nothing until manual is set
    const std::array<std::uint8_t, 8> auto2{'K', '2', 'U', 'P', 1, 0xFE, 0, 0x02};
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true, .rotation = 2}) == auto2, 1);
    for (unsigned rot = 0; rot < 4; rot++) for (bool manual : {false, true}) for (bool buttons : {false, true}) {
        const Prefs in{.qc_after_pd = true, .screenshot = false, .smoothing = smoothing::Preset::High,
                       .rotation_manual = manual, .rotation = static_cast<std::uint8_t>(rot), .rotate_buttons = buttons};
        const Prefs back = uiprefs::decode(uiprefs::encode(in));
        CHECK_EQ(back.rotation_manual, manual); CHECK_EQ(back.rotation, rot); CHECK_EQ(back.rotate_buttons, buttons);
        CHECK_EQ(back.qc_after_pd, 1); CHECK_EQ(back.screenshot, 0); CHECK_EQ(back.smoothing == smoothing::Preset::High, 1);
    }
    // the unused high bits of byte 7 are ignored, not a reason to drop the record
    std::array<std::uint8_t, 8> odd = btn; odd[7] |= 0xF0;
    CHECK_EQ(uiprefs::decode(odd).rotate_buttons, 1);
    CHECK_EQ(uiprefs::decode(odd).qc_after_pd, 1);
    // survives the file system
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.rotation_manual = true, .rotation = 2, .rotate_buttons = true}) == true, 1);
    const Prefs loaded = uiprefs::load(v.f);
    CHECK_EQ(loaded.rotation_manual, 1); CHECK_EQ(loaded.rotation, 2); CHECK_EQ(loaded.rotate_buttons, 1);
}

// Settings > Wake sleeping port: bit4 of the orientation byte, 0 = off (the default, and what every older file holds).
void test_idle_wake_bit() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.idle_wake, 0);
    const std::array<std::uint8_t, 8> plain{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};
    CHECK_EQ(uiprefs::decode(plain).idle_wake, 0);
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true, .idle_wake = false}) == plain, 1);   // off adds nothing to the file
    const std::array<std::uint8_t, 8> on{'K', '2', 'U', 'P', 1, 0xFE, 0, 0x10};
    CHECK_EQ(uiprefs::encode(Prefs{.qc_after_pd = true, .idle_wake = true}) == on, 1);
    CHECK_EQ(uiprefs::decode(on).idle_wake, 1);
    // the other byte-7 settings ride along, in both directions
    const Prefs in{.rotation_manual = true, .rotation = 3, .rotate_buttons = true, .idle_wake = true};
    const Prefs back = uiprefs::decode(uiprefs::encode(in));
    CHECK_EQ(back.idle_wake, 1); CHECK_EQ(back.rotation, 3); CHECK_EQ(back.rotation_manual, 1); CHECK_EQ(back.rotate_buttons, 1);
    CHECK_EQ(uiprefs::decode(uiprefs::encode(Prefs{.rotate_buttons = true})).idle_wake, 0);
    // survives the file system
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.idle_wake = true}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).idle_wake, 1);
}

// Home hero (Long Back cycles W -> V -> A): bits 5..6 of the orientation byte, 0 = W (the default, and what every older
// file holds); 3 is not a hero and reads as W.
void test_home_hero_bits() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.home_hero, 0);
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 0, 0xFF, 0, 0x1B};   // an older record: rotation bits only
    CHECK_EQ(uiprefs::decode(old).home_hero, 0);
    CHECK_EQ(uiprefs::encode(Prefs{}) == uiprefs::encode(Prefs{.home_hero = 0}), 1);   // W adds nothing to the file
    const std::array<std::uint8_t, 8> amps{'K', '2', 'U', 'P', 0, 0xFF, 0, 0x40};
    CHECK_EQ(uiprefs::encode(Prefs{.home_hero = 2}) == amps, 1);
    CHECK_EQ(uiprefs::decode(amps).home_hero, 2);
    const std::array<std::uint8_t, 8> bad{'K', '2', 'U', 'P', 0, 0xFF, 0, 0x60};
    CHECK_EQ(uiprefs::decode(bad).home_hero, 0);
    for (std::uint8_t h = 0; h < 3; h++) {
        const Prefs in{.rotation_manual = true, .rotation = 2, .rotate_buttons = true, .idle_wake = true, .home_hero = h};
        const Prefs back = uiprefs::decode(uiprefs::encode(in));
        CHECK_EQ(back == in, 1);
    }
    CHECK_EQ(uiprefs::decode(uiprefs::encode(Prefs{.home_hero = 1})).idle_wake, 0);
}

// Bits 4..5 of the smoothing byte held a theme (1 Paper, 2 Classic, 0 Night) for a few builds. Classic is the only palette
// now: a record that stores one of them loads as Classic with its smoothing intact, and nothing is written there.
void test_retired_theme_bits() {
    using uiprefs::Prefs;
    CHECK_EQ(uiprefs::encode(Prefs{.smoothing = smoothing::preset_from_index(2)})[6] & 0x30, 0);   // written 0
    for (std::uint8_t b : {0x00, 0x10, 0x20, 0x30}) {   // Night, Paper, Classic, unknown: all just the preset
        const std::array<std::uint8_t, 8> r{'K', '2', 'U', 'P', 0, 0xFF, static_cast<std::uint8_t>(b | 2), 0};   // preset index 1
        const Prefs p = uiprefs::decode(r);
        CHECK_EQ(p.smoothing == smoothing::preset_from_index(1), 1);
        CHECK_EQ(p == Prefs{.smoothing = smoothing::preset_from_index(1)}, 1);
    }
    const std::array<std::uint8_t, 8> paper{'K', '2', 'U', 'P', 0, 0xFF, 0x10, 0};   // Paper, default smoothing
    CHECK_EQ(uiprefs::decode(paper) == Prefs{}, 1);
}

// Settings > Test level (user decision 2026-11-15): bits 6..7 of the smoothing byte hold the charger test's default level,
// 0 = Medium (the default, and what every older file holds); 3 is no level and reads Medium; the smoothing preset beside it is
// untouched either way.
void test_ct_level_bits() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.ct_level, 0);
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 0, 0xFF, 0x02, 0};   // an older record: preset index 1 only
    CHECK_EQ(uiprefs::decode(old).ct_level, 0);
    CHECK_EQ(uiprefs::encode(Prefs{}) == uiprefs::encode(Prefs{.ct_level = 0}), 1);   // Medium adds nothing to the file
    const std::array<std::uint8_t, 8> light{'K', '2', 'U', 'P', 0, 0xFF, 0x42, 0};
    CHECK_EQ(uiprefs::encode(Prefs{.smoothing = smoothing::preset_from_index(1), .ct_level = 1}) == light, 1);
    CHECK_EQ(uiprefs::decode(light).ct_level, 1);
    CHECK_EQ(uiprefs::decode(light).smoothing == smoothing::preset_from_index(1), 1);
    const std::array<std::uint8_t, 8> bad{'K', '2', 'U', 'P', 0, 0xFF, 0xC0, 0};
    CHECK_EQ(uiprefs::decode(bad).ct_level, 0);
    for (std::uint8_t l = 0; l < 3; l++) {
        const Prefs in{.smoothing = smoothing::preset_from_index(3), .rotation_manual = true, .idle_wake = true, .home_hero = 2, .ct_level = l};
        CHECK_EQ(uiprefs::decode(uiprefs::encode(in)) == in, 1);
    }
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.ct_level = 2}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).ct_level, 2);
}
// Settings > Long Back: the ring position long Back jumps to. An optional 9th byte, written only when it is not Home (0), so the
// default keeps the 8-byte file older firmware wrote; a 9-byte file decodes through the same call, a value past the ring is Home.
void test_long_back_byte() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.long_back, 0);
    CHECK_EQ(uiprefs::record_len(Prefs{}), 8u);                       // Home adds nothing to the file
    constexpr std::uint8_t kLink = static_cast<std::uint8_t>(ring::Pos::Link);
    CHECK_EQ(uiprefs::record_len(Prefs{.long_back = kLink}), 9u);
    const auto r = uiprefs::encode_ext(Prefs{.qc_after_pd = true, .long_back = kLink});
    // flagged: stored in the nine-page numbering (Link at 5), so older firmware reads the same page
    const std::array<std::uint8_t, 9> want{'K', '2', 'U', 'P', 1, 0xFE, 0, 0, uiprefs::kRing9 | 5};
    CHECK_EQ(std::equal(want.begin(), want.end(), r.begin()), 1);
    CHECK_EQ(uiprefs::decode(std::span<const std::uint8_t>(r.data(), 9)).long_back, kLink);
    CHECK_EQ(uiprefs::decode(r).long_back, kLink);
    CHECK_EQ(uiprefs::decode(r).qc_after_pd, 1);
    // Home boxes (bytes 9..10) written only when non-default; round-trip preserves them.
    CHECK_EQ(uiprefs::record_len(Prefs{.home_boxes = {3, 4, 5}}), 11u);
    const Prefs custom_boxes{.home_boxes = {3, 4, 5}};
    CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(custom_boxes)) == custom_boxes, 1);
    // an old 8-byte record has no ring target
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 1, 0xFE, 0, 0};
    CHECK_EQ(uiprefs::decode(old).long_back, 0);
    // a value past the last ring position reads as Home; every real position survives
    std::array<std::uint8_t, 9> odd = want; odd[8] = uiprefs::kRing9 | 9;
    CHECK_EQ(uiprefs::decode(odd).long_back, 0);
    odd[8] = 0x3F;   // the top two bits are the sweep depth now
    CHECK_EQ(uiprefs::decode(odd).long_back, 0);
    for (std::uint8_t p = 0; p < ring::kCount; p++) {
        const Prefs in{.screenshot = false, .rotation_manual = true, .rotation = 1, .home_hero = 2, .ct_level = 1, .long_back = p};
        CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(in)) == in, 1);
    }
    // any other length is no record
    CHECK_EQ(uiprefs::decode(std::span<const std::uint8_t>(want.data(), 7)) == Prefs{}, 1);
    // survives the file system, and a smaller record replaces a larger one
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.long_back = 6}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).long_back, 6);
    CHECK_EQ(uiprefs::save(v.f, Prefs{.home_hero = 1}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).long_back, 0);
    CHECK_EQ(uiprefs::load(v.f).home_hero, 1);
    // a legacy 8-byte file loads as before
    CHECK_EQ(v.f.write_file(uiprefs::kPath, std::span<const std::uint8_t>(old)) == fs::Err::Ok, 1);
    CHECK_EQ(uiprefs::load(v.f).qc_after_pd, 1);
}
// Settings > Sweep depth: the top two bits of the optional 9th byte, (depth - 1) & 3, so the default (200 mV) and every older
// file read 200 mV and add nothing to the file; the Long Back target keeps the low bits.
void test_sweep_depth_bits() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.sweep_depth, 1);                                  // Step200 is the default
    CHECK_EQ(uiprefs::record_len(Prefs{}), 8u);
    CHECK_EQ(uiprefs::record_len(Prefs{.legacy_units = true, .sweep_depth = 1}), 8u);
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 0, 0xFF, 0, 0};
    CHECK_EQ(uiprefs::decode(old).sweep_depth, 1);
    const std::array<std::uint8_t, 9> backed{'K', '2', 'U', 'P', 0, 0xFF, 0, 0, 5};   // an older 9-byte file: Long Back 5
    CHECK_EQ(uiprefs::decode(backed).sweep_depth, 1);
    CHECK_EQ(uiprefs::decode(backed).long_back, int(ring::Pos::Link));
    // A file from the ten-page ring (Battery at 7) carries no kRing9 flag: Battery moved into Tools, Log and K2 step down one.
    const auto old_lb = [](std::uint8_t v) { return int(uiprefs::decode(std::array<std::uint8_t, 9>{'K', '2', 'U', 'P', 0, 0xFF, 0, 0, v}).long_back); };
    CHECK_EQ(old_lb(1), int(ring::Pos::Numbers));   // Lines is a Numbers view since the seven-stop ring
    CHECK_EQ(old_lb(2), int(ring::Pos::Numbers));
    CHECK_EQ(old_lb(3), int(ring::Pos::Graph));
    CHECK_EQ(old_lb(4), int(ring::Pos::Graph));     // Ripple is a Graphs view
    CHECK_EQ(old_lb(5), int(ring::Pos::Link));
    CHECK_EQ(old_lb(6), int(ring::Pos::Tools));
    CHECK_EQ(old_lb(7), int(ring::Pos::Tools));
    CHECK_EQ(old_lb(8), int(ring::Pos::Log));
    CHECK_EQ(old_lb(9), int(ring::Pos::K2));
    CHECK_EQ(old_lb(10), 0);
    // A flagged nine-page file: an old Lines or Ripple target lands on its merged page; the rest keep their page.
    const auto lb9 = [&](std::uint8_t v) { return old_lb(static_cast<std::uint8_t>(uiprefs::kRing9 | v)); };
    CHECK_EQ(lb9(1), int(ring::Pos::Numbers));
    CHECK_EQ(lb9(2), int(ring::Pos::Numbers));
    CHECK_EQ(lb9(3), int(ring::Pos::Graph));
    CHECK_EQ(lb9(4), int(ring::Pos::Graph));
    CHECK_EQ(lb9(5), int(ring::Pos::Link));
    CHECK_EQ(lb9(8), int(ring::Pos::K2));
    CHECK_EQ(old_lb(static_cast<std::uint8_t>(9 | (2 << 6))), int(ring::Pos::K2));   // the sweep bits do not disturb it
    Prefs k2{};
    k2.long_back = static_cast<std::uint8_t>(ring::Pos::K2);
    CHECK_EQ(uiprefs::encode_ext(k2)[8], uiprefs::kRing9 | 8);                        // today's numbering is flagged
    CHECK_EQ(int(uiprefs::decode(uiprefs::encode_ext(k2)).long_back), int(ring::Pos::K2));
    for (std::uint8_t d = 0; d < 4; d++) {                              // Step100, Step200, Phone, Step20
        for (std::uint8_t lb : {std::uint8_t{0}, std::uint8_t{ring::kCount - 1}}) {
            Prefs in{};
            in.sweep_depth = d;
            in.long_back = lb;
            CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(in)) == in, 1);
            CHECK_EQ(uiprefs::record_len(in), d == 1 && lb == 0 ? 8u : 9u);
        }
    }
    Prefs p{};
    p.sweep_depth = 3;
    CHECK_EQ(uiprefs::encode_ext(p)[8], 2 << 6);                        // 20 mV = (3 - 1)
    p.sweep_depth = 0;
    CHECK_EQ(uiprefs::encode_ext(p)[8], 3 << 6);                        // 100 mV = (0 - 1) & 3
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, p) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).sweep_depth, 0);
    CHECK_EQ(uiprefs::save(v.f, Prefs{}) == true, 1);                   // back to the default: the 8-byte file again
    CHECK_EQ(uiprefs::load(v.f).sweep_depth, 1);
}
// Settings > Huawei/Samsung tests: orientation bit 7, stored 1 = shown so every older file and the default read hidden.
void test_legacy_units_bit() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.legacy_units, 0);
    CHECK_EQ(uiprefs::encode(Prefs{}) == uiprefs::encode(Prefs{.legacy_units = false}), 1);   // hidden adds nothing to the file
    const std::array<std::uint8_t, 8> old{'K', '2', 'U', 'P', 0, 0xFF, 0, 0};
    CHECK_EQ(uiprefs::decode(old).legacy_units, 0);
    const std::array<std::uint8_t, 8> shown{'K', '2', 'U', 'P', 0, 0xFF, 0, 0x80};
    CHECK_EQ(uiprefs::encode(Prefs{.legacy_units = true}) == shown, 1);
    CHECK_EQ(uiprefs::decode(shown).legacy_units, 1);
    for (int rot = 0; rot < 4; rot++) {
        const Prefs in{.screenshot = false, .rotation_manual = true, .rotation = std::uint8_t(rot), .idle_wake = true, .home_hero = 2, .ct_level = 1,
                       .long_back = 3, .legacy_units = true};
        CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(in)) == in, 1);
    }
    CHECK_EQ(uiprefs::decode(uiprefs::encode(Prefs{.home_hero = 2, .legacy_units = true})).home_hero, 2);   // the hero bits stay put
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.legacy_units = true}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).legacy_units, 1);
    CHECK_EQ(uiprefs::save(v.f, Prefs{}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).legacy_units, 0);
    CHECK_EQ(uiprefs::legacy_units_shown, 1);   // the runtime flag defaults to shown; main() sets it from the prefs (hidden by default)
}
}  // namespace

// A 1.4.2-975/979 record (the Deep + Spec level, 2026-12-15): Deep stored as ct_level 2 with the spec_after bit, byte 8 bits 6..7
// written 0 (that firmware's retired Sweep step). It loads as Deep with Then PD Spec on and the 200 mV default step.
void test_deep_spec_record_of_975_loads() {
    using uiprefs::Prefs;
    const std::array<std::uint8_t, 11> rec = uiprefs::encode_ext(Prefs{.ct_level = 2, .spec_after = true});
    CHECK_EQ(int(rec[8] >> 6), 0);   // what 975 wrote there
    const Prefs p = uiprefs::decode(rec);
    CHECK_EQ(int(p.ct_level), 2);
    CHECK_EQ(p.spec_after, true);
    CHECK_EQ(int(p.sweep_depth), 1);   // ctsweep::Depth::Step200
}
// Charger test settings > Then PD Spec: byte 10 bit 4, so turning it on writes the 11-byte record; older firmware masks byte 10 to
// its low nibble (the third Home box) and older records read Off.
void test_spec_after_bit() {
    using uiprefs::Prefs;
    CHECK_EQ(Prefs{}.spec_after, false);
    CHECK_EQ(uiprefs::record_len(Prefs{.spec_after = true}), 11u);
    const auto r = uiprefs::encode_ext(Prefs{.spec_after = true});
    CHECK_EQ(r[10], uiprefs::kDefaultHomeBoxes[2] | 0x10);
    CHECK_EQ(uiprefs::decode(r).spec_after, true);
    CHECK_EQ(uiprefs::decode(r).home_boxes == uiprefs::kDefaultHomeBoxes, 1);   // the bit is not a box
    const Prefs both{.long_back = 3, .sweep_depth = 3, .home_boxes = {3, 4, 5}, .spec_after = true};
    CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(both)) == both, 1);
    CHECK_EQ(uiprefs::decode(uiprefs::encode_ext(Prefs{.home_boxes = {3, 4, 5}})).spec_after, false);
    const std::array<std::uint8_t, 8> old8{'K', '2', 'U', 'P', 0, 0xFF, 0, 0};
    CHECK_EQ(uiprefs::decode(old8).spec_after, false);
    const auto r9 = uiprefs::encode_ext(Prefs{.long_back = 2});
    CHECK_EQ(uiprefs::decode(std::span<const std::uint8_t>(r9.data(), 9)).spec_after, false);
    Vol v;
    CHECK_EQ(uiprefs::save(v.f, Prefs{.spec_after = true}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).spec_after, true);
    CHECK_EQ(uiprefs::save(v.f, Prefs{}) == true, 1);
    CHECK_EQ(uiprefs::load(v.f).spec_after, false);
}
int main() {
    test_deep_spec_record_of_975_loads();
    test_blank_is_default();
    test_save_and_reload();
    test_record_format();
    test_damage_falls_back();
    test_screenshot_switch();
    test_smoothing_preset();
    test_orientation_byte();
    test_idle_wake_bit();
    test_home_hero_bits();
    test_retired_theme_bits();
    test_ct_level_bits();
    test_long_back_byte();
    test_sweep_depth_bits();
    test_legacy_units_bit();
    test_spec_after_bit();
    return test_report("test_uiprefs");
}
