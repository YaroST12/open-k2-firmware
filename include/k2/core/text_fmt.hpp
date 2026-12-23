// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Format strings of StrBufBase::fmt<"...">(...): one call per text instead of one per piece (about 10 B a piece).
// The format is checked against the argument types at compile time and rewritten to one or two control bytes per
// argument, then packed like every other text (K2_P).
//   %u  unsigned decimal          %s  text: a C string or a string_view, plain or packed
//   %c  character                 %0 %1 %2 %3  thousandths with that many decimals (put_fixed)
//   %a0 .. %a3  the same of |v|   %x2 %x4 %x8  hex, zero padded          %%  a percent sign
//   %l  thousandths as a level, the decimals it has up to two, rounded: 5, 9.5, 3.25    %d  the same of tenths: 95 -> 9.5
//   %m  thousandths as they are, the decimals they have up to three: 5, 9.5, 3.25, 21.125
//   %w  milliwatts as whole watts, rounded        %r  a revision byte, one digit per nibble: 0x31 -> 3.1
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <type_traits>

#include "k2/core/strpack.hpp"

namespace k2::textfmt {

// The bytes the packed format carries for an argument; tab, CR and LF never occur in a one-line text.
inline constexpr char kU32 = '\t', kStr = '\r', kExt = '\n';   // kExt + one of: c v (string_view) 0-3 e-h (|v|) x y z (hex 4 2 8) l d w m r n (StrBuf::set: clear first)

void bad_format(const char *why);   // never defined: naming it stops the compile-time evaluation

template <class A>
consteval char kind() {
    if constexpr (std::is_same_v<A, char>) return 'c';
    else if constexpr (std::is_same_v<A, const char *> || std::is_same_v<A, char *> || std::is_same_v<A, strpack::detail::Ref>) return 's';
    else if constexpr (std::is_same_v<A, std::string_view>) return 'v';
    else if constexpr (std::is_integral_v<A> && sizeof(A) <= sizeof(std::size_t)) return 'u';
    else return 0;
}

// A string_view on its way through the variadic call: clang takes no class with constructors there.
struct Text { const char *p; std::size_t n; };

// What the call passes: a 64-bit count on the host is cut to the 32 bits the formatter reads, as put_u32() did.
template <class A>
constexpr auto arg(A a) {
    if constexpr (sizeof(A) > 4 && std::is_integral_v<A>) return static_cast<std::uint32_t>(a);
    else if constexpr (std::is_same_v<A, strpack::detail::Ref>) return strpack::detail::as_arg(a);
    else if constexpr (std::is_same_v<A, std::string_view>) return Text{a.data(), a.size()};
    else return a;
}

template <std::size_t N>
struct Conv {
    char s[2 * N]{};
    std::size_t n = 0;
};

// k2-plain-begin: compile-time messages, never in the image
template <bool Diag, std::size_t N, class... A>
consteval Conv<N> convert(const char (&f)[N]) {
    constexpr char kinds[] = {kind<A>()..., 0};
    Conv<N> o;
    std::size_t arg = 0;
    auto ext = [&](char k) { o.s[o.n++] = kExt; o.s[o.n++] = k; };
    auto want = [&](char k) { if (arg >= sizeof...(A) || kinds[arg++] != k) bad_format("argument type"); };
    for (std::size_t i = 0; i + 1 < N; i++) {
        if (f[i] < ' ' || f[i] > '~') bad_format("not printable ASCII");
        if (f[i] != '%') { o.s[o.n++] = f[i]; continue; }
        const char c = f[++i];
        if (c == '%') o.s[o.n++] = '%';
        else if (c == 'u') { want('u'); o.s[o.n++] = kU32; }
        else if (c == 'c') { want('c'); ext('c'); }
        else if (c == 'l' || c == 'd' || c == 'w' || c == 'm' || c == 'r') { want('u'); ext(c); }
        else if (Diag && (c == 'V' || c == 'Q' || c == 'A' || c == 'W')) { want('u'); ext(c); }
        else if (c == 's') {
            if (arg >= sizeof...(A)) bad_format("argument missing");
            const char k = kinds[arg++];
            if (k == 's') o.s[o.n++] = kStr;
            else if (k == 'v') ext('v');
            else bad_format("argument type");
        } else if (c >= '0' && c <= '3') { want('u'); ext(c); }
        else if (c == 'a' && f[i + 1] >= '0' && f[i + 1] <= '3') { want('u'); ext(static_cast<char>('e' + (f[++i] - '0'))); }
        else if (c == 'x' && (f[i + 1] == '2' || f[i + 1] == '4' || f[i + 1] == '8')) {
            want('u');
            const char w = f[++i];
            ext(w == '4' ? 'x' : w == '2' ? 'y' : 'z');
        } else bad_format("conversion");
    }
    if (arg != sizeof...(A)) bad_format("too many arguments");
    return o;
}
// k2-plain-end

template <bool Clear, strpack::detail::Lit F, class... A>
consteval auto coded() {
    constexpr auto o = convert<false, sizeof(F.s), A...>(F.s);
    constexpr std::size_t at = Clear ? 2 : 0;
    char out[at + o.n + 1]{};
    if (Clear) out[0] = kExt, out[1] = 'n';
    for (std::size_t i = 0; i < o.n; i++) out[at + i] = o.s[i];
    return strpack::detail::Lit<at + o.n + 1>(out);
}

// coded(), after one byte of the caller's own (a colour index): the reader takes it off first.
template <char Lead, strpack::detail::Lit F, class... A>
consteval auto led_coded() {
    constexpr auto o = convert<false, sizeof(F.s), A...>(F.s);
    char out[o.n + 2]{Lead};
    for (std::size_t i = 0; i < o.n; i++) out[1 + i] = o.s[i];
    return strpack::detail::Lit<o.n + 2>(out);
}

// The format of pd::diag::detail::Out: %u %s (C string) %c, and with the unit its form asks for %V volts, %Q volts to
// 0.01, %A amps, %W watts.
template <strpack::detail::Lit F, class... A>
consteval auto diag_coded() {
    constexpr auto o = convert<true, sizeof(F.s), A...>(F.s);
    char out[o.n + 1]{};
    for (std::size_t i = 0; i < o.n; i++) out[i] = o.s[i];
    return strpack::detail::Lit<o.n + 1>(out);
}

}  // namespace k2::textfmt
