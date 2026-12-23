// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/strpack.hpp"
#include "k2/ui/trunc.hpp"
#include "k2/ui/ui_calc.hpp"

#include <cstdio>
#include <cstring>
#include <string>

using namespace k2;

static int g_fail = 0;
static int g_misuse = 0;
#define CHECK(cond) do { if (!(cond)) { std::printf("FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); g_fail++; } } while (0)

int main() {
    // 1. Packed strings live inside k2_strpack and decode identically.
    const char *p1 = K2_P("Source_Capabilities not answered by the charger");
    const char *p2 = K2_P("No PD source on either port");
    const char *p3 = K2_P("Limit off. Charger refuses");
    const char *plain = "Plain ASCII string";
    const char *utf8 = "20.0V \xC2\xB1" "5%";

    CHECK(strpack::is_packed(p1));
    CHECK(strpack::is_packed(p2));
    CHECK(strpack::is_packed(p3));
    CHECK(!strpack::is_packed(plain));
    CHECK(!strpack::is_packed(utf8));
    CHECK(!strpack::is_packed(nullptr));

    // Packed size should actually be smaller than plain for typical prose.
    CHECK(std::strlen(p1) < std::strlen("Source_Capabilities not answered by the charger"));
    CHECK(std::strlen(p2) < std::strlen("No PD source on either port"));

    char buf[128];
    CHECK(strpack::decode(p1, buf, sizeof(buf)) == std::strlen("Source_Capabilities not answered by the charger"));
    CHECK(std::strcmp(buf, "Source_Capabilities not answered by the charger") == 0);
    CHECK(strpack::decode(p2, buf, sizeof(buf)) == std::strlen("No PD source on either port"));
    CHECK(std::strcmp(buf, "No PD source on either port") == 0);
    CHECK(strpack::decode(p3, buf, sizeof(buf)) == std::strlen("Limit off. Charger refuses"));
    CHECK(std::strcmp(buf, "Limit off. Charger refuses") == 0);

    // 2. Truncated decode buffer stays NUL-terminated and returns full length.
    char small[8];
    CHECK(strpack::decode(p2, small, sizeof(small)) == std::strlen("No PD source on either port"));
    CHECK(std::strcmp(small, "No PD s") == 0);

    // 3. StrBuf::put handles both packed and plain transparently.
    StrBuf<64> sb;
    sb.put(p2).put(" / ").put(p3);
    CHECK(sb.view() == "No PD source on either port / Limit off. Charger refuses");

    StrBuf<64> sb2;
    sb2.put(std::string_view(p1));
    CHECK(sb2.view() == "Source_Capabilities not answered by the charger");

    // 4. Compile-time width checks work on K2_P tables.
    static constexpr const char *kTbl[] = {
        K2_P("No PD source on either port"),
        K2_P("Power meter not found"),
        "Plain entry",
    };
    static_assert(all_fit_p(kTbl, 8, 27 * 8), "packed table should fit 27 cells");
    static_assert(!fits_px_p(8, K2_P("No PD source on either port"), 20 * 8), "too narrow must fail");

    // 5. K2_PSV returns a compile-time sized std::string_view matching K2_P, and assign_sv handles C strings + nullptr.
    static constexpr std::string_view kSv = K2_PSV("Source_Capabilities not answered by the charger");
    static_assert(!kSv.empty() && kSv.size() < 47);
    static_assert(fits_px_p(8, K2_PSV("No PD source on either port"), 27 * 8));
    CHECK(kSv.size() == std::strlen(p1));
    CHECK(strpack::is_packed(kSv));
    CHECK(strpack::decode(kSv.data(), buf, sizeof(buf)) == std::strlen("Source_Capabilities not answered by the charger"));

    std::string_view dst = "initial";
    strpack::assign_sv(dst, p2);
    CHECK(dst == std::string_view(p2));
    strpack::assign_sv(dst, nullptr);
    CHECK(dst.empty());
    CHECK(!sb.empty() && sb.size() == sb.view().size());

    // 5a. names<> and texts<>: a value's text, the fallback for a hole and past both ends, "" as a text; whole packed strings.
    {
        enum class E : std::uint8_t { A = 2, B, C = 5, D };
        const auto name = [](E e) {
            return strpack::names<"?", strpack::Of<E::C, "not tried">, strpack::Of<E::A, "power bank">, strpack::Of<E::B, "">,
                                  strpack::Of<E::D, "last">>(e);
        };
        const auto is = [&](const char *s, const char *want) {
            return strpack::is_packed(s) && strpack::decode(s, buf, sizeof(buf)) == std::strlen(want) && !std::strcmp(buf, want);
        };
        CHECK(is(name(E::A), "power bank") && is(name(E::B), "") && is(name(E::C), "not tried") && is(name(E::D), "last"));
        CHECK(!*name(E::B));
        for (const int v : {0, 1, 4, 7, 255}) CHECK(is(name(E(v)), "?"));
        static constexpr auto kList = strpack::texts<"charger", "", "cable">;
        static_assert(kList.size() == 3 && all_fit_p(kList, 8, 7 * 8) && !all_fit_p(kList, 8, 6 * 8));
        CHECK(is(kList[0], "charger") && is(kList[1], "") && is(kList[2], "cable"));
        const char *const want[] = {"charger", "", "cable", "", ""};
        for (volatile unsigned i = 0; i < 5; i = i + 1) CHECK(is(kList[unsigned(i)], want[i]));
    }

    // 5b. 2-byte escape dictionary round-trip across every bucket slot (both 0x7F and 0x80 prefixes).
    {
        unsigned seen_esc = 0;
        for (const char *s = p1; *s; ++s)
            if (strpack::is_esc_byte(static_cast<std::uint8_t>(*s))) seen_esc++;
        CHECK(seen_esc > 0);   // p1 ("Source_Capabilities not answered by the charger") uses dict entries
        for (unsigned slot = 0; slot < strpack::table::kDictEntries; ++slot) {
            char tok[3];
            tok[0] = static_cast<char>(slot < 255u ? 0x7Fu : 0x80u);
            tok[1] = static_cast<char>(slot < 255u ? slot + 1u : slot - 254u);
            tok[2] = '\0';
            char out[64];
            const std::size_t n = strpack::decode(tok, out, sizeof(out));
            CHECK(n > 2 && n <= 32);
            for (std::size_t k = 0; k < n; ++k)
                CHECK(strpack::is_literal_byte(static_cast<std::uint8_t>(out[k])));
        }
    }

    // 5b. append(): the bounded writers' loop. Plain and packed, C string and view, cut at the limit, no NUL written.
    {
        char b[8];
        const auto put = [&](std::size_t n, std::size_t limit, auto s) {
            std::memset(b, '#', sizeof b);
            const std::size_t e = strpack::append(b, n, limit, s);
            CHECK(e == sizeof b || b[e] == '#');
            return std::string(b, e);
        };
        CHECK(put(0, 8, "ab") == "ab");
        CHECK(put(2, 8, "ab") == "##ab");
        CHECK(put(6, 8, "abc") == "######ab");
        CHECK(put(8, 8, "abc") == "########");
        CHECK(put(0, 0, "abc").empty());
        CHECK(put(0, 8, "").empty());
        CHECK(put(0, 8, std::string_view("abcdef", 3)) == "abc");
        CHECK(put(0, 2, std::string_view("abcdef", 3)) == "ab");
        CHECK(put(0, 8, std::string_view()).empty());
        CHECK(put(0, 8, p1) == std::string("Source_Capabilities not answered by the charger").substr(0, 8));
        CHECK(put(5, 7, p1) == "#####" + std::string("Source_Capabilities not answered by the charger").substr(0, 2));
        CHECK(put(0, 8, std::string_view(p1)) == std::string("Source_Capabilities not answered by the charger").substr(0, 8));
        CHECK(strpack::text_room(0) == 0 && strpack::text_room(8) == 7);
    }

    // 6. Host guard: a sink gets a packed string whole, a raw seam (usb::log, QR text) never gets one.
    strpack::set_misuse_hook([](const char *) { g_misuse++; });
    CHECK(strpack::is_packed(std::string_view(p1)));
    CHECK(g_misuse == 0);
    (void)strpack::is_packed(std::string_view(p1, 2));   // cut: decodes the whole string anyway
    CHECK(g_misuse == 1);
    (void)strpack::is_packed(p1 + 1);                    // a pointer into the middle decodes garbage
    CHECK(g_misuse == 2);
    strpack::expect_plain("Plain ASCII string");
    CHECK(g_misuse == 2);
    strpack::expect_plain(p2);                           // packed pointer at a raw seam
    CHECK(g_misuse == 3);
    char copied[64];                                     // packed bytes copied out of the section
    std::strcpy(copied, p2);
    strpack::expect_plain(copied);
    CHECK(g_misuse == 4);

    if (g_fail) return 1;
    std::printf("test_strpack: PASS\n");
    return 0;
}
