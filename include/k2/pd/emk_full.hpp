// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// A full cable read (k2/pd/cable_full.hpp) kept as the answers of a saved clone: the Discover SVIDs, Discover Modes and
// SOP'' Discover Identity replies as k2::emk_quirk rows, so the saved cable, its QR code and its JSON carry what the cable
// said, and a spoof of it answers the same on SOP'. The order is SOP' SVIDs, SOP' modes, SOP'' identity, SOP'' SVIDs,
// SOP'' modes; a clone holds eight rows (emk_quirk::kMaxRows), so a cable that answered more keeps the first eight and the
// caller says how many were left out. SOP'' rows are stored and not yet answered by the spoof. Pure logic, host-tested.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/pd/cable_full.hpp"
#include "k2/pd/emk_quirk.hpp"

namespace k2::emk_full {

// The rows of `f` as a stored quirk block (emk_quirk's storage form) in `out`; returns its length, 0 when the read holds no
// answer or `out` is smaller than the block. `dropped`: the answers past the eighth.
std::size_t encode(const cable_full::Full& f, std::span<std::uint8_t> out, unsigned* dropped = nullptr);
// The same rows as a table (the live cable's QR code); returns the answers left out.
unsigned to_quirks(const cable_full::Full& f, emk_quirk::Quirks& out);
// What a clone's rows say as a full read: its ACK rows to Discover SVIDs, Discover Modes and SOP'' Discover Identity.
// valid is false when it has none.
cable_full::Full from_quirks(const emk_quirk::Quirks& q);
// Stored blocks (empty: no quirks). discovery_only: the block holds nothing but answers a full read gives (no flags, the
// default for other requests, ACK rows of discovery), so a fuller read may replace it. covers: every row of `small` is in
// `big`.
bool discovery_only(std::span<const std::uint8_t> block);
bool covers(std::span<const std::uint8_t> big, std::span<const std::uint8_t> small);

}  // namespace k2::emk_full
