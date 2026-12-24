// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Motorola TurboPower (SVID 0x22B8) auth key declaration — PUBLIC DECLARATIONS ONLY.
// The key bytes live in the gitignored priv/moto_keys_priv.h and are never committed;
// tracked code references the secret only by variable name (k2::pd::moto::kSecret).
// A checkout without priv/ builds against zero stubs: read-only capacity detection still
// works, and active HMAC auth is skipped cleanly.
#pragma once

#include <cstddef>
#include <cstdint>

namespace k2::pd::moto {

inline constexpr std::size_t kSecretLen = 36;

// Plain ASCII challenge words (compatible with both arbitrary-u32 and 'a'..'z' adapters).
inline constexpr std::uint32_t kChallenge[4] = {0x00000061u, 0x00000062u, 0x00000063u, 0x00000064u};

#if __has_include("moto_keys_priv.h")
#include "moto_keys_priv.h"
inline constexpr bool kHasPrivKeys = true;
#elif __has_include("../../../priv/moto_keys_priv.h")
#include "../../../priv/moto_keys_priv.h"
inline constexpr bool kHasPrivKeys = true;
#else
inline constexpr bool kHasPrivKeys = false;
inline constexpr std::uint8_t kSecret[kSecretLen] = {};
#endif

}  // namespace k2::pd::moto
