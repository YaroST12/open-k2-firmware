// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The one-time move of the report cards from the card ring of older builds (k2/core/ringlog.hpp, records: type 1 = stamp +
// framed card + optional Deep block, type 2 = fp tombstone; the latest record of a fingerprint wins) into the packed store
// (k2/chargertest/report_card_store.hpp). Replays the ring like its old reader (64 highest stamps, a duplicate number goes to
// the current-format card, then the higher stamp, the other gets top + 1) and adopts every card, newest first; only the
// kMaxDeep newest keep their Deep block. Idempotent: a power cut anywhere is resumed by running it again (an adopted record
// with the same bytes is not written twice). The caller marks the move done (a marker file) only after Ok, then frees the
// ring. Host-tested in tests/test_report_card_store.cpp.
#pragma once
#include <cstddef>
#include <cstdint>
#include <span>

#include "k2/chargertest/report_card_store.hpp"
#include "k2/core/ringlog.hpp"

namespace k2::report_card {

inline constexpr std::uint8_t kRecCard = 1, kRecGone = 2;
inline constexpr const char* kMovedMarker = "/.rcmv";   // k2-plain: fs path

struct RingMove {
    unsigned cards = 0;    // cards adopted (or found already there)
    Err err = Err::Ok;
};
// `index`: >= kMoveIndex + 3 bytes the replay may use, any alignment (the device: the scratch arena past the store's work
// area).
inline constexpr std::size_t kMoveIndex = (kMaxCards + 1) * 16;
RingMove move_ring(const ringlog::Ring& ring, Store& to, std::span<std::uint8_t> index);

}  // namespace k2::report_card
