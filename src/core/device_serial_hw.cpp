// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/device_serial.hpp"

#include <bit>

namespace k2::device_serial {

std::uint32_t value() {
    // AT32F403A reference manual, device electronic signature: UID[31:0], [63:32], [95:64] from 0x1FFFF7E8.
    const auto *uid = reinterpret_cast<const volatile std::uint32_t *>(0x1FFFF7E8);
    const std::array<std::uint32_t, 3> words{uid[0], uid[1], uid[2]};
    return from_uid(std::bit_cast<std::array<std::uint8_t, kUidBytes>>(words));
}

}  // namespace k2::device_serial
