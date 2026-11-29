// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The firmware half of the remote Settings command (k2/ui/settings_wire.hpp): reads every K2 Settings row and writes one
// through the same setters and store the K2's own Settings pages use (uiprefs, usbcfg, idle_hw, the Ui).
#pragma once
#include <cstdint>

#include "k2/ui/settings_wire.hpp"

namespace k2 {
class Ui;
}

namespace k2::settings {

// Bumped by every remote write: an open Settings or USB Link page re-reads the copies it took at enter().
inline std::uint8_t remote_epoch = 0;

enum class WriteErr : std::uint8_t { Ok, BadArg, NeedConfirm, Busy, Flash };

setwire::Values read(const Ui& ui);
// via_vendor: the request came over the WebUSB vendor pipe (else HID); confirm: the write's confirm flag.
// Busy while a run or a tool owns the ports (Ui::ports_busy), as the remote's other flash writes.
WriteErr write(Ui& ui, setwire::Id id, std::uint16_t v, bool confirm, bool via_vendor);

}  // namespace k2::settings
