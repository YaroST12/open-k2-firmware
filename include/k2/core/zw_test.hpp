// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Zero-wait window write test (K2_ZWTEST=1 study builds only, via EXTRA_CFLAGS with K2_SELFTEST=1): programs, erases and
// reads back a reserved 2 KB page inside the window from RAM code, times each step, and probes the SRAM past 96 KB with
// fault-proof reads. The selftest command runs it first. docs/agents/research/hw-memory.md has the results.
#pragma once
#include <string_view>

namespace k2::zwtest {

using Emit = void (*)(std::string_view line, void* ctx);
#if defined(K2_ZWTEST) && K2_ZWTEST
void run(Emit emit, void* ctx);
#else
inline void run(Emit, void*) {}
#endif

}  // namespace k2::zwtest
