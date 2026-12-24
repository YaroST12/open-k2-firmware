// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Transparent constant string compression (BPE-157).
//
// K2_P("...") packs an ASCII string literal at compile time (consteval, optimal DP) against the global recursive
// byte-pair table in strpack_table.hpp and places the NUL-terminated bytes in linker section `k2_strpack`, returning
// a plain `const char*`. Sinks (gfx_text, fit_text, text_width, StrBuf::put, diag::Out::s) check `is_packed(s)` in
// 3 instructions via the section bounds `[__start_k2_strpack, __stop_k2_strpack)` and decode on the fly with zero
// type/struct/callsite overhead.
#pragma once
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>
#include <utility>

#include "k2/core/strpack_table.hpp"

namespace k2::strpack {

// Linker-provided bounds of the `k2_strpack` section (link.ld on ARM; GNU ld/lld auto-symbols on host).
extern "C" [[gnu::weak]] const char __start_k2_strpack[];
extern "C" [[gnu::weak]] const char __stop_k2_strpack[];

#ifndef __arm__
// Host builds only: a sink must get a packed string whole and a raw seam (usb::log, QR text) never one, so a misuse
// reports here (the default hook prints and aborts; tests may count instead). The device build has none of this.
using MisuseHook = void (*)(const char *what);
void set_misuse_hook(MisuseHook hook);
void check_whole(const char *s, std::size_t n);   // n = SIZE_MAX: a C string
void expect_plain(std::string_view s);
#endif

// A raw seam (QR text, a littlefs path) takes plain bytes only: host builds check it, the device build has no code.
#ifndef __arm__
#define K2_EXPECT_PLAIN(s) ::k2::strpack::expect_plain(s)
#else
#define K2_EXPECT_PLAIN(s) ((void)0)
#endif

inline bool in_section(const char *s) {
    if (!s || !__start_k2_strpack) return false;
    const auto a = reinterpret_cast<std::uintptr_t>(s);
    const auto lo = reinterpret_cast<std::uintptr_t>(__start_k2_strpack);
    const auto hi = reinterpret_cast<std::uintptr_t>(__stop_k2_strpack);
    return a - lo < hi - lo;
}

// A C string as a view; nullptr is the empty view (a `{}` argument picks a C-string overload as nullptr).
constexpr std::string_view sv_of(const char *s) { return s ? std::string_view(s) : std::string_view(); }

inline bool is_packed(const char *s) {
    if (!in_section(s)) return false;
#ifndef __arm__
    check_whole(s, SIZE_MAX);
#endif
    return true;
}

inline bool is_packed(std::string_view s) {
    if (s.empty() || !in_section(s.data())) return false;
#ifndef __arm__
    check_whole(s.data(), s.size());
#endif
    return true;
}

constexpr bool is_literal_byte(std::uint8_t b) {
    return static_cast<std::uint8_t>(b - 0x20u) < 0x5Fu || b == '\n' || b == '\t' || b == '\r';
}

constexpr bool is_esc_byte(std::uint8_t b) {
    return static_cast<std::uint8_t>(b - 0x7Fu) < 2u;
}

constexpr int byte_to_idx(std::uint8_t b) {
    return b >= 0x81u ? static_cast<int>(b - 0x81u) : (126 + static_cast<int>(b));
}

constexpr std::uint8_t idx_to_byte(int idx) {
    return idx < 127 ? static_cast<std::uint8_t>(0x81 + idx) : static_cast<std::uint8_t>(idx - 126);
}

// Streaming byte-by-byte BPE-155 + bucketed 2-byte dict decoder. Uses 16 bytes on ARM; zero heap or static RAM.
// constexpr so compile-time round-trip static_asserts and width checks run the exact same code.
class Reader {
public:
    [[gnu::noinline]] constexpr explicit Reader(const char *s) : p_(s) {   // one copy: ~30 sites
        if consteval {
            for (auto &x : stk_) x = 0;
        }
    }

    constexpr int next() {
        if consteval {
            return step();
        } else {
            return next_rt();
        }
    }

    constexpr int step() {
        std::uint8_t b;
        if (sp_) {
            b = stk_[--sp_];
        } else if (sub_rem_) {
            b = *sub_++;
            --sub_rem_;
        } else {
            if consteval {
                if (!*p_) return -1;
            } else {
                if (!p_ || !*p_) return -1;
            }
            b = static_cast<std::uint8_t>(*p_++);
            if (is_esc_byte(b)) {
                const auto p = static_cast<std::uint8_t>(*p_++);
                if (!p) return -1;
                unsigned slot = (b == 0x7Fu) ? static_cast<unsigned>(p - 1u)
                                             : static_cast<unsigned>(p + 254u);
                unsigned off = 0;
                unsigned len = table::kMinDictLen;
                for (unsigned bi = 0; bi < table::kDictBuckets; ++bi, ++len) {
                    const unsigned cnt = table::kDict.count[bi];
                    if (slot < cnt) {
                        sub_ = table::kDict.pool + off + slot * len;
                        b = *sub_++;
                        sub_rem_ = static_cast<std::uint8_t>(len - 1u);
                        break;
                    }
                    slot -= cnt;
                    off += cnt * len;
                }
                if (len > table::kMaxDictLen) return -1;
            }
        }
        while (!is_literal_byte(b)) {
            const int idx = byte_to_idx(b);
            if (idx < 0 || idx >= table::kTableLen || (table::kPair[idx][0] == 0 && table::kPair[idx][1] == 0))
                return -1;
            stk_[sp_++] = table::kPair[idx][1];
            b = table::kPair[idx][0];
        }
        return b;
    }

private:
    int next_rt();

    const char *p_;
    const std::uint8_t *sub_ = nullptr;
    std::uint8_t stk_[table::kMaxStack];
    std::uint8_t sp_ = 0;
    std::uint8_t sub_rem_ = 0;
};
#ifdef __arm__
static_assert(sizeof(Reader) == 16, "strpack::Reader must stay <= 16 bytes on ARM (tight PSP slack)");
#endif

// Decode a packed string into `out[0..cap-1]` (always NUL-terminated when cap > 0). Returns full decoded length.
std::size_t decode(const char *s, char *out, std::size_t cap);

// Out-of-line helpers to keep sinks minimal.
std::string_view unpack_rt(std::string_view s, char *buf, std::size_t cap);
int cells_rt(const char *s);
[[gnu::noinline]] void assign_sv(std::string_view &dst, const char *s);

// Convenience: if `s` is packed, decode into `buf` and return a view of `buf`; otherwise return `s` unchanged.
template <std::size_t N>
inline std::string_view unpack(std::string_view s, char (&buf)[N]) {
    return unpack_rt(s, buf, N);
}
std::string_view unpack_rt(const char *s, char *buf, std::size_t cap);   // the length is taken inside, not per call site
template <std::size_t N>
inline std::string_view unpack(const char *s, char (&buf)[N]) {
    return unpack_rt(s, buf, N);
}

// Feeds each decoded char of `s` (packed or plain) to `f`: the bufferless sink for byte copiers.
template <class F>
inline void for_chars(std::string_view s, F &&f) {
    if (is_packed(s)) {
        Reader r(s.data());
        for (int c; (c = r.next()) >= 0;) f(static_cast<char>(c));
    } else {
        for (const char c : s) f(c);
    }
}

// for_chars over a NUL-terminated string: no string_view, so no strlen at the call site (under -Oz each one inlined its own).
template <class F>
inline void for_cstr(const char *s, F &&f) {
    if (is_packed(s)) {
        Reader r(s);
        for (int c; (c = r.next()) >= 0;) f(static_cast<char>(c));
    } else {
        for (; *s; ++s) f(*s);
    }
}

// The bounded text writers' one loop: copies the chars of `s` (packed or plain) to buf[n], buf[n + 1], ... while the index is below
// `limit`, and returns the next index. Writes no NUL.
std::size_t append(char *buf, std::size_t n, std::size_t limit, std::string_view s);
std::size_t append(char *buf, std::size_t n, std::size_t limit, const char *s);   // NUL-terminated
// The limit of a buffer of `size` bytes that keeps the last one for a NUL.
constexpr std::size_t text_room(std::size_t size) { return size ? size - 1 : 0; }

// Decoded cell count (UTF-8 code points) of a BPE-packed or plain ASCII string (constexpr for static_assert width checks).
constexpr int cells_packed(const char *s) {
    if consteval {
    } else {
        if (!s) return 0;
    }
    Reader r(s);
    int n = 0;
    for (int b; (b = r.next()) >= 0;) n += (b & 0xC0) != 0x80;
    return n;
}

namespace detail {

// Compile-time expanded byte strings of every BPE-1 rule and 2-byte dict entry, for optimal-DP encoding.
struct ExpTable {
    static constexpr int kMaxRuleBytes = 32;
    static constexpr int kTotalRules = table::kTableLen + table::kDictEntries;
    std::uint8_t bytes[kTotalRules ? kTotalRules : 1][kMaxRuleBytes]{};
    std::uint8_t len[kTotalRules ? kTotalRules : 1]{};
    std::uint8_t stk[table::kTableLen ? table::kTableLen : 1]{};
    std::int16_t head[128]{};   // first rule index starting with ASCII byte c, or -1
    std::int16_t next[kTotalRules ? kTotalRules : 1]{};   // next rule index with the same first byte, or -1
};

consteval ExpTable build_exp_table() {
    ExpTable t{};
    for (int i = 0; i < 128; i++) t.head[i] = -1;
    for (int i = 0; i < ExpTable::kTotalRules; i++) t.next[i] = -1;
    // Populate BPE-1 rules in multiple passes so topological order is guaranteed regardless of index order.
    bool progress = true;
    while (progress) {
        progress = false;
        for (int i = 0; i < table::kTableLen; i++) {
            if (t.len[i] != 0) continue;
            const std::uint8_t a = table::kPair[i][0];
            const std::uint8_t b = table::kPair[i][1];
            if (a == 0 && b == 0) continue;
            auto ready = [&](std::uint8_t x) -> bool {
                if (is_literal_byte(x)) return true;
                const int j = byte_to_idx(x);
                return j >= 0 && j < table::kTableLen && t.len[j] > 0;
            };
            if (!ready(a) || !ready(b)) continue;
            int out = 0;
            std::uint8_t sa = 0, sb = 0;
            auto append = [&](std::uint8_t x, std::uint8_t &sx) {
                if (is_literal_byte(x)) {
                    if (out < ExpTable::kMaxRuleBytes) t.bytes[i][out++] = x;
                    sx = 0;
                } else {
                    const int j = byte_to_idx(x);
                    sx = t.stk[j];
                    for (int k = 0; k < t.len[j] && out < ExpTable::kMaxRuleBytes; k++)
                        t.bytes[i][out++] = t.bytes[j][k];
                }
            };
            append(a, sa);
            append(b, sb);
            t.len[i] = static_cast<std::uint8_t>(out);
            const std::uint8_t need = static_cast<std::uint8_t>((sa + 1u > sb) ? (sa + 1u) : sb);
            t.stk[i] = need;
            if (out >= 2 && need <= table::kMaxStack && t.bytes[i][0] < 128) {
                t.next[i] = t.head[t.bytes[i][0]];
                t.head[t.bytes[i][0]] = static_cast<std::int16_t>(i);
            }
            progress = true;
        }
    }
    // Expand length-bucketed 2-byte dictionary entries.
    unsigned off = 0;
    int slot = 0;
    for (unsigned bi = 0; bi < table::kDictBuckets; ++bi) {
        const unsigned L = table::kMinDictLen + bi;
        const unsigned cnt = table::kDict.count[bi];
        for (unsigned e = 0; e < cnt; ++e, ++slot, off += L) {
            const int r = table::kTableLen + slot;
            int out = 0;
            bool ok = true;
            for (unsigned p = 0; p < L; ++p) {
                const std::uint8_t x = table::kDict.pool[off + p];
                if (is_literal_byte(x)) {
                    if (out < ExpTable::kMaxRuleBytes) t.bytes[r][out++] = x;
                    else ok = false;
                } else {
                    const int j = byte_to_idx(x);
                    if (j < 0 || j >= table::kTableLen || t.len[j] == 0) { ok = false; break; }
                    for (int k = 0; k < t.len[j]; ++k) {
                        if (out < ExpTable::kMaxRuleBytes) t.bytes[r][out++] = t.bytes[j][k];
                        else ok = false;
                    }
                }
            }
            if (ok && out > 2 && t.bytes[r][0] < 128) {
                t.len[r] = static_cast<std::uint8_t>(out);
                t.next[r] = t.head[t.bytes[r][0]];
                t.head[t.bytes[r][0]] = static_cast<std::int16_t>(r);
            }
        }
    }
    return t;
}

inline constexpr ExpTable kExp = build_exp_table();

template <std::size_t N>
struct Lit {
    char s[N]{};
    static constexpr std::size_t len = N - 1;
    consteval Lit(const char (&in)[N]) {
        for (std::size_t i = 0; i < N; i++) s[i] = in[i];
    }
};

template <std::size_t N>
struct Encoded {
    char data[N + 1]{};
    std::size_t len = 0;
};

template <std::size_t N>
consteval Encoded<N> encode_dp(const Lit<N> &lit) {
    constexpr std::size_t n = N - 1;
    std::array<std::uint16_t, n + 1> best{};
    std::array<std::int16_t, n + 1> pick_tok{};
    std::array<std::uint8_t, n + 1> pick_adv{};
    best[n] = 0;
    for (std::size_t i = n; i-- > 0;) {
        const auto c0 = static_cast<std::uint8_t>(lit.s[i]);
        best[i] = static_cast<std::uint16_t>(best[i + 1] + 1);
        pick_tok[i] = -1;
        pick_adv[i] = 1;
        for (int r = c0 < 128 ? kExp.head[c0] : -1; r >= 0; r = kExp.next[r]) {
            const std::uint8_t rl = kExp.len[r];
            if (i + rl > n) continue;
            const std::uint8_t cost = (r < table::kTableLen) ? 1u : 2u;
            if (best[i + rl] + cost >= best[i]) continue;
            bool match = true;
            for (std::uint8_t k = 1; k < rl; k++) {
                if (static_cast<std::uint8_t>(lit.s[i + k]) != kExp.bytes[r][k]) {
                    match = false;
                    break;
                }
            }
            if (match) {
                best[i] = static_cast<std::uint16_t>(best[i + rl] + cost);
                pick_tok[i] = static_cast<std::int16_t>(r);
                pick_adv[i] = rl;
            }
        }
    }
    Encoded<N> out{};
    std::size_t pos = 0;
    for (std::size_t i = 0; i < n;) {
        const int r = pick_tok[i];
        if (r < 0) {
            out.data[pos++] = lit.s[i];
        } else if (r < table::kTableLen) {
            out.data[pos++] = static_cast<char>(idx_to_byte(r));
        } else {
            const unsigned slot = static_cast<unsigned>(r - table::kTableLen);
            if (slot < 255u) {
                out.data[pos++] = static_cast<char>(0x7Fu);
                out.data[pos++] = static_cast<char>(slot + 1u);
            } else {
                out.data[pos++] = static_cast<char>(0x80u);
                out.data[pos++] = static_cast<char>(slot - 254u);
            }
        }
        i += pick_adv[i];
    }
    out.data[pos] = '\0';
    out.len = pos;
    return out;
}

template <Lit S>
consteval auto pack_exact() {
    constexpr auto enc = encode_dp(S);
    std::array<char, enc.len + 1> out{};
    for (std::size_t i = 0; i <= enc.len; i++) out[i] = enc.data[i];
    return out;
}

template <Lit S>
consteval bool verify_roundtrip(const char *packed) {
    Reader r(packed);
    for (std::size_t i = 0; i < S.len; i++) {
        if (r.next() != static_cast<std::uint8_t>(S.s[i])) return false;
    }
    return r.next() < 0;
}

namespace {
template <Lit S>
struct Store {
#ifdef __arm__
    // SHF_MERGE|SHF_STRINGS lets GNU ld tail-merge suffix-shared packed strings inside .k2_strpack.
    // gnu::aligned(1) suppresses ARM DATA_ALIGNMENT promotion to 4 B (so suffixes merge at any byte offset).
    // Kept off on host so check_whole() still catches pointers into the middle of a packed string.
    [[gnu::section("k2_strpack,\"aMS\",%progbits,1@"), gnu::aligned(1)]] static constexpr auto bytes = pack_exact<S>();
#else
    [[gnu::section("k2_strpack")]] static constexpr auto bytes = pack_exact<S>();
#endif
    static_assert(verify_roundtrip<S>(bytes.data()), "K2_P round-trip mismatch (non-ASCII literal?)");
};
}  // namespace

// A packed literal passed by value to a function that decodes it: on ARM the low half of its address, one movw instead of a
// literal-pool load and its word (2 B less a call). The section is far below 64 KB, so the low half finds the string.
struct Ref {
#ifdef __arm__
    std::uint32_t lo;
    const char *get() const {
        const auto base = reinterpret_cast<std::uintptr_t>(__start_k2_strpack);
        return __start_k2_strpack + static_cast<std::uint16_t>(lo - base);
    }
#else
    const char *p;
    const char *get() const { return p; }
#endif
};
template <class Text>
[[gnu::always_inline]] inline Ref ref() {
#ifdef __arm__
    Ref r;
    asm("movw %0, #:lower16:%c1" : "=r"(r.lo) : "i"(Text::bytes.data()));
    return r;
#else
    return {Text::bytes.data()};
#endif
}
template <Lit S>
[[gnu::always_inline]] inline Ref ref() { return ref<Store<S>>(); }

// A Ref through a "%s" that also takes a real pointer: no string lives below 64 KB on ARM.
inline const char *as_arg(Ref r) {
#ifdef __arm__
    return reinterpret_cast<const char *>(r.lo);
#else
    return r.p;
#endif
}
inline const char *from_arg(const char *p) {
#ifdef __arm__
    const auto a = reinterpret_cast<std::uintptr_t>(p);
    return a < 0x10000u ? Ref{a}.get() : p;
#else
    return p;
#endif
}

// names<>: the count, then the texts of the values lo..hi in one packed run, NUL after each, then the fallback. No pointer per text.
// The host puts a NUL after the count: check_whole() reads the byte before a text.
#ifdef __arm__
inline constexpr std::size_t kRunHead = 1;
#else
inline constexpr std::size_t kRunHead = 2;
#endif
template <Lit S>
inline constexpr auto kPacked = pack_exact<S>();
template <Lit Else, class... N>
struct Run {
    static constexpr int lo = std::min({N::v...}), hi = std::max({N::v...});
    static constexpr unsigned n = static_cast<unsigned>(hi - lo) + 1;
    static_assert(n <= 2 * sizeof...(N) + 8, "names<>: a sparse list, use a switch");
    static_assert(n < 256, "names<>: the count is one byte");
    template <class F>
    static constexpr void each(F &&f) {   // f(packed bytes with their NUL), in order
        for (int v = lo; v <= hi; v++) {
            static_cast<void>(((N::v == v && (f(kPacked<N::s>), true)) || ...) || (f(kPacked<Else>), true));
        }
        f(kPacked<Else>);
    }
    static constexpr std::size_t size = [] { std::size_t k = kRunHead; each([&k](const auto &a) { k += a.size(); }); return k; }();
    static consteval std::array<char, size> make() {
        std::array<char, size> out{};
        out[0] = static_cast<char>(n);
        std::size_t k = kRunHead;
        each([&](const auto &a) { for (const char c : a) out[k++] = c; });
        return out;
    }
};
namespace {
template <Lit Else, class... N>
struct RunStore {
#ifdef __arm__
    [[gnu::section("k2_strpack.run"), gnu::aligned(1)]] static constexpr auto bytes = Run<Else, N...>::make();
#else
    [[gnu::section("k2_strpack")]] static constexpr auto bytes = Run<Else, N...>::make();
#endif
};
}  // namespace
[[gnu::noinline]] constexpr const char *nth(unsigned i, const char *run) {   // text i of a run, past the count the last
    const unsigned n = static_cast<std::uint8_t>(*run);
    const char *s = run + kRunHead;
    for (i = i < n ? i : n; i; i--)
        while (*s++) {}
    return s;
}
const char *nth_ref(unsigned i, Ref run);   // the index first: it is where the caller got it

template <Lit S>
constexpr std::string_view packed_sv() noexcept {
    return {Store<S>::bytes.data(), Store<S>::bytes.size() - 1};
}

}  // namespace detail

// A value's text: names<"?", Of<Err::Ok, "ok">, Of<Err::Full, "library full">>(e). The first argument is for every other
// value. Same result as a switch that returns K2_P texts, without the pointer (4 B) per case.
template <auto V, detail::Lit S>
struct Of {
    static constexpr int v = static_cast<int>(V);
    static constexpr detail::Lit s = S;
};
template <detail::Lit Else, class... N>
constexpr const char *names(auto value) {
    using R = detail::Run<Else, N...>;
    using Text = detail::RunStore<Else, N...>;
    const unsigned i = static_cast<unsigned>(static_cast<int>(value) - R::lo);
    if consteval { return detail::nth(i, Text::bytes.data()); }
    return detail::nth_ref(i, detail::ref<Text>());
}
// A fixed list of texts, indexed like an array: constexpr auto kNotes = texts<"one", "two">; kNotes[i]. An index past the end
// gives "".
template <class Seq, detail::Lit... S>
struct TextList;
template <int... I, detail::Lit... S>
struct TextList<std::integer_sequence<int, I...>, S...> {
    static constexpr std::size_t size() { return sizeof...(S); }
    constexpr const char *operator[](auto i) const {
        if (__builtin_constant_p(i) && static_cast<unsigned>(i) < size())
            return detail::RunStore<"", Of<I, S>...>::bytes.data() + kAt[static_cast<unsigned>(i)];
        return names<"", Of<I, S>...>(i);
    }

private:
    static constexpr auto kAt = [] {   // where each text starts: for a constant index only, so never stored
        std::array<std::uint16_t, sizeof...(S)> at{};
        std::size_t k = detail::kRunHead, n = 0;
        ((at[n++] = static_cast<std::uint16_t>(k), k += detail::kPacked<S>.size()), ...);
        return at;
    }();
};
template <detail::Lit... S>
inline constexpr TextList<std::make_integer_sequence<int, sizeof...(S)>, S...> texts{};
}  // namespace k2::strpack

// Pack an ASCII string literal into section `k2_strpack`, returning a plain `const char*`.
#define K2_P(lit) (::k2::strpack::detail::Store<::k2::strpack::detail::Lit(lit)>::bytes.data())
// The same text by its 16-bit reference, for a function that takes a strpack::detail::Ref and for a "%s" of fmt<>.
#define K2_R(lit) (::k2::strpack::detail::ref<::k2::strpack::detail::Lit(lit)>())
// Same, returning a compile-time sized `std::string_view` with zero runtime `strlen`.
#define K2_PSV(lit) (::k2::strpack::detail::packed_sv<::k2::strpack::detail::Lit(lit)>())
