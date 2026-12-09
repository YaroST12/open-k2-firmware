// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The remote Settings command's firmware half: see k2/ui/settings_set.hpp. Each write takes the path the K2's own
// Settings page (or its USB Link, Autorotate, Home boxes, Display sub-page) takes for that row: same setter, same store.
#include "k2/ui/settings_set.hpp"

#include "k2/core/idle_hw.hpp"
#include "k2/core/log.hpp"
#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/ui/ui.hpp"
#include "k2/ui/uiprefs.hpp"

namespace k2::settings {
namespace {
using setwire::Id;
constexpr std::size_t at(Id id) { return static_cast<std::size_t>(id); }

// The rows the Settings page itself writes into /prefs.cfg (its OK handler), with the same live side effect.
bool write_pref(Ui& ui, Id id, std::uint16_t v) {
    uiprefs::Prefs p = uiprefs::stored();
    const bool on = v != 0;
    switch (id) {
    case Id::Smoothing:
        p.smoothing = smoothing::preset_from_index(v);
        power::set_smoothing(p.smoothing);
        break;
    case Id::WakePort:
        p.idle_wake = on;
        fusb302::set_idle_wake(on);
        break;
    case Id::TestLevel:
        p.ct_level = static_cast<std::uint8_t>(v);
        if (!ui.charger_test_busy()) ui.charger_test_set_level(p.ct_level);
        break;
    case Id::LegacyUnits:
        p.legacy_units = on;
        uiprefs::legacy_units_shown = on;
        ui.charger_test_legacy_changed();
        break;
    case Id::SpecAfter:   // stored whatever the level: it takes effect with a Deep run
        p.spec_after = on;
        break;
    default:   // Id::SweepRes
        p.sweep_depth = static_cast<std::uint8_t>(v);
        if (!ui.charger_test_busy()) ui.charger_test_set_sweep_depth(p.sweep_depth);
        break;
    }
    return uiprefs::set(p);
}
}  // namespace

setwire::Values read(const Ui& ui) {
    const uiprefs::Prefs p = uiprefs::stored();
    const idle::Config& c = idle_hw::config();
    setwire::Values s;
    s.usb_now = setwire::usb_flags(usbcfg::current);
    s.v[at(Id::UsbLink)] = setwire::usb_flags(usbcfg::stored());
    s.v[at(Id::Autorotate)] = static_cast<std::uint16_t>(ui.rotation_locked() ? 1u + ui.rotation() : 0u);
    s.v[at(Id::RotateButtons)] = ui.rotate_buttons() ? 1 : 0;
    const unsigned sm = static_cast<unsigned>(power::smoothing_preset());
    s.v[at(Id::Smoothing)] = static_cast<std::uint16_t>(sm < smoothing::kPresetCount ? sm : 0);
    s.v[at(Id::WakePort)] = fusb302::idle_wake() ? 1 : 0;
    s.v[at(Id::TestLevel)] = p.ct_level < charger_test::kLevelCount ? p.ct_level : 0;
    s.v[at(Id::LegacyUnits)] = uiprefs::legacy_units_shown ? 1 : 0;
    s.v[at(Id::SweepRes)] = p.sweep_depth < ctsweep::kDepthCount ? p.sweep_depth : 1;
    s.v[at(Id::LongBack)] = static_cast<std::uint16_t>(ring::sanitize_target(p.long_back));
    for (std::size_t i = 0; i < 3; i++) s.v[at(Id::HomeBox1) + i] = static_cast<std::uint16_t>(home::box_from(p.home_boxes[i]));
    s.v[at(Id::Brightness)] = c.brightness;
    s.v[at(Id::DimAfter)] = c.dim_after_s;
    s.v[at(Id::ScreenOff)] = c.off_after_s;
    s.v[at(Id::SpecAfter)] = setwire::present(Id::SpecAfter) && p.spec_after ? 1 : 0;
    return s;
}

WriteErr write(Ui& ui, Id id, std::uint16_t v, bool confirm, bool via_vendor) {
    if (!setwire::valid(id, v)) return WriteErr::BadArg;
    if (ui.ports_busy()) return WriteErr::Busy;
    bool ok = true;
    switch (id) {
    case Id::UsbLink: {   // the USB Link page's write: the next boot's mode (usbcfg::set), applied at the replug
        const usbcfg::Setting next = setwire::usb_from(v);
        if (setwire::drops_transport(next, via_vendor) && !confirm) return WriteErr::NeedConfirm;
        ok = usbcfg::set(next);
        break;
    }
    case Id::Autorotate:
        ui.configure_rotation(v == 0, v == 0 ? 0 : static_cast<std::uint8_t>(v - 1));
        break;
    case Id::RotateButtons:
        ui.set_rotate_buttons(v != 0);
        break;
    case Id::LongBack:
        ui.set_long_back(static_cast<std::uint8_t>(v));
        break;
    case Id::HomeBox1: case Id::HomeBox2: case Id::HomeBox3: {
        const uiprefs::Prefs p = uiprefs::stored();
        std::array<home::BoxKind, home::kBoxCount> boxes{};
        for (std::size_t i = 0; i < boxes.size(); i++) boxes[i] = home::box_from(p.home_boxes[i]);
        boxes[at(id) - at(Id::HomeBox1)] = static_cast<home::BoxKind>(v);
        ui.set_home_boxes(boxes);
        break;
    }
    case Id::Brightness: case Id::DimAfter: case Id::ScreenOff: {   // the Display page's write
        idle::Config c = idle_hw::config();
        if (id == Id::Brightness) c.brightness = static_cast<std::uint8_t>(v);
        else if (id == Id::DimAfter) c.dim_after_s = v;
        else c.off_after_s = v;
        idle_hw::set_config(c);
        break;
    }
    default:
        ok = write_pref(ui, id, v);
        break;
    }
    remote_epoch = static_cast<std::uint8_t>(remote_epoch + 1);
    K2LOG("[SET] remote row=%u value=%u ok=%d\n", unsigned(id), unsigned(v), ok ? 1 : 0);
    return ok ? WriteErr::Ok : WriteErr::Flash;
}

}  // namespace k2::settings
