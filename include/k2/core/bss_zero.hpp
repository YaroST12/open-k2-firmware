// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Zero-initialization elision for ARM .bss singletons: k2_reset_main() zeroes _sbss.._ebss before
// static constructors run, so boot-once .bss objects do not need redundant zero stores or memsets
// in _sub_I_65535_0.0. Host builds keep explicit initialization for stack/heap test instances.
#pragma once

#ifdef __arm__
#define K2_BSS_ZERO
#define K2_BSS_INIT(val)
// For trivially-destructible, exact all-bits-zero-default sub-objects embedded in .bss globals or
// StackArena pages (memset(0) runs before placement-new under -flifetime-dse=1).
#define K2_BSS_OBJ(Type, name) union { Type name; }
#else
#define K2_BSS_ZERO = {}
#define K2_BSS_INIT(val) = val
#define K2_BSS_OBJ(Type, name) Type name
#endif

#ifndef __arm__
#include <cstddef>
#endif

namespace k2 {
// First line of the constructor of a large struct: one memset of the whole object on ARM, which makes the zero stores of the
// member defaults before it dead (each cost 4 B or a memset call). Every member default must then be zero: a value that is not is
// set after it in the constructor's body. The host keeps the defaults as written, so tests/test_bss_obj_zero.cpp sees a wrong one.
#ifdef __arm__
template <class T>
[[gnu::always_inline]] constexpr void zero_all(T *obj) {
    if !consteval { __builtin_memset(static_cast<void *>(obj), 0, sizeof(T)); }
}
#else
inline void (*g_zero_all_probe)(const void *obj, std::size_t size) = nullptr;   // the test's
template <class T>
constexpr void zero_all(T *obj) {
    if !consteval {
        if (g_zero_all_probe) g_zero_all_probe(obj, sizeof(T));
    }
}
#endif
}  // namespace k2
