// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The power guard over the remote protocol (Cmd::Guard 0x5F, layout in k2/core/remote_proto.hpp): pure code over the Service.
#pragma once

#include <cstddef>
#include <cstdint>
#include <span>

namespace k2::guard {
class Service;
}

namespace k2::guard::wire {

enum Op : std::uint8_t { kStatus = 0, kFuseArm = 1, kFuseOff = 2, kFuseReset = 3, kLimitArm = 4, kLimitOff = 5, kSupplySet = 6, kSupplyOff = 7, kTrace = 8 };
enum Which : std::uint8_t { kFuse = 0, kLimit = 1, kSupply = 2 };
inline constexpr std::size_t kFuseBytes = 40, kLimitBytes = 52, kSupplyBytes = 56;
inline constexpr std::size_t kFuseCfgBytes = 16, kLimitCfgBytes = 20, kTracePoints = 8;

// The request length of each op (the op byte included); 0 for an unknown op. The dispatcher checks it before handle().
constexpr std::size_t req_len(std::uint8_t op) {
    switch (op) {
    case kStatus: case kTrace: return 2;                  // which; first point
    case kFuseArm: return 2 + kFuseCfgBytes;              // confirm cfg
    case kLimitArm: return 2 + kLimitCfgBytes;
    case kSupplySet: return 6;                            // confirm mv(2) ma(2)
    case kFuseOff: case kFuseReset: case kLimitOff: case kSupplyOff: return 1;
    default: return 0;
    }
}

// One request (length already checked) -> the reply payload in "out"; returns its size.
std::size_t handle(Service& s, std::span<const std::uint8_t> p, std::span<std::uint8_t> out);

}  // namespace k2::guard::wire
