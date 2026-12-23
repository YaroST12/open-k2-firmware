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

namespace k2 {
// Clears the object under construction in one memset and gives its first member its zero value. For the mem-initialiser of the
// first member of a large struct (`Big() : first(cleared<First>(this)) {}`): the zero stores of the members after it then go (each
// cost 4 B or a memset call), the values that are not zero stay.
// Set those in the constructor's body: as a member default in the middle they split the clear.
template <class First, class T>
constexpr First cleared(T *obj) {
    if !consteval { __builtin_memset(static_cast<void *>(obj), 0, sizeof(T)); }
    return First{};
}
}  // namespace k2
