// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Host test for k2::selftest::run_math and shell `selftest` dispatch.
#include "k2/core/math_selftest.hpp"
#include "k2/core/shell.hpp"
#include "fake_lcd.h"
#include "test_util.h"

#include <cstdio>
#include <cstdlib>
#include <string>
#include <string_view>

namespace {

void collect(std::string_view text, void* ctx) {
    static_cast<std::string*>(ctx)->append(text);
}

struct TestBackend final : k2::shell::Backend {
    std::string out;
    bool selftest_called = false;

    void write(std::string_view s) override { out.append(s); }
    void state() override {}
    void log_stream(bool) override {}
    const char* drive(bool, k2::dpdm::Drive) override { return nullptr; }
    const char* cc_open(std::uint32_t) override { return nullptr; }
    const char* pd_silent(std::uint32_t) override { return nullptr; }
    const char* pd_reset() override { return nullptr; }
    const char* pd_rescan() override { return nullptr; }
    const char* fc_trigger(k2::fc::Proto, int, bool) override { return nullptr; }
    const char* fc_reset() override { return nullptr; }
    const char* stop() override { return nullptr; }
    const char* sniff(int, std::uint32_t) override { return nullptr; }
    const char* selftest() override {
        selftest_called = true;
        return k2::selftest::run_math(collect, &out) ? nullptr : "math selftest failed";
    }
};

// math_opt is built only where k2/core/math_opt.hpp exists (the bench-pre image predates it and reports [SKIP]).
#if __has_include("k2/core/math_opt.hpp")
#define K2_TEST_MATH_OPT 1
#else
#define K2_TEST_MATH_OPT 0
#endif

// The checks every build has, in report order (the on-device build adds tu_fifo and systick after rd_slow).
constexpr const char* kNames[] = {
    "adc_calc", "power_calc",
#if K2_TEST_MATH_OPT
    "math_opt",
#endif
    "one_euro", "blend565",
    "text_aa", "text_big", "gfx_fill", "mem_ops", "fmt_line", "pd_codec", "pd_sink",
    "qr_encode", "sweep_sum", "fc_classify", "ufcs_codec", "fc_proto", "result_rows", "rd_fast", "rd_slow", "buttons", "ws_fast", "ws_slow",
};

// The line of a check: "  [PASS] name ... sum=0xXXXXXXXX  cyc=N zw=Z". Returns the text after the tag, or "" when absent.
std::string line_of(const std::string& report, const char* name) {
    const std::string tag = std::string("] ") + name;
    const std::size_t at = report.find(tag);
    if (at == std::string::npos) return {};
    const std::size_t end = report.find_first_of("\r\n", at);
    return report.substr(at, end == std::string::npos ? std::string::npos : end - at);
}

std::string sum_of(const std::string& line) {
    const std::size_t at = line.find("sum=0x");
    return at == std::string::npos ? std::string() : line.substr(at + 6, 8);
}

}  // namespace

int main() {
    std::string report;
    k2::selftest::Summary sum{};
    const unsigned px_before = g_lcd_pixels;
    const bool ok = k2::selftest::run_math(collect, &report, &sum);
    // K2_SELFTEST_REPORT=1 prints the report: how the goldens in math_selftest.cpp are harvested after a check changes.
    if (std::getenv("K2_SELFTEST_REPORT")) std::fputs(report.c_str(), stdout);
    CHECK_COND(ok);
    CHECK_COND(sum.total >= std::size(kNames));
    CHECK_EQ(sum.passed, sum.total);
    char pass_line[48];
    std::snprintf(pass_line, sizeof pass_line, "PASS %u/%u checks", unsigned(sum.passed), unsigned(sum.total));
    CHECK_COND(report.find(pass_line) != std::string::npos);
    CHECK_COND(report.find("[FAIL]") == std::string::npos);
    CHECK_COND(report.find("[PASS] adc_calc") != std::string::npos);
    CHECK_COND(report.find("[PASS] blend565") != std::string::npos);

    // Every check is reported, with a sum, a cycle count and its zero-wait count zw=in/n (n >= 1: a check that names no
    // function reports its own body).
    for (const char* name : kNames) {
        const std::string line = line_of(report, name);
        CHECK_COND(!line.empty());
        CHECK_COND(line.find("sum=0x") != std::string::npos);
        CHECK_COND(line.find("cyc=") != std::string::npos);
        const std::size_t at = line.rfind(" zw=");
        CHECK_COND(at != std::string::npos);
        unsigned in = 99, n = 0;
        CHECK_COND(at != std::string::npos && std::sscanf(line.c_str() + at, " zw=%u/%u", &in, &n) == 2);
        CHECK_COND(n >= 1 && in <= n);
        CHECK_COND(line.find("PASS") == std::string::npos);   // the tag is before the matched "] name"
    }
    for (const char* name : kNames) CHECK_COND(report.find(std::string("[PASS] ") + name) != std::string::npos);

    // Golden sums of the deterministic checks (the same constants as the table in math_selftest.cpp, kept here on purpose so a
    // change to either side is a visible decision). The float check one_euro is judged by tolerance instead: its sum is not
    // compared (its range is asserted inside the check).
    struct Gold {
        const char* name;
        const char* sum;
    };
    static constexpr Gold kGold[] = {
        {"adc_calc", "1706B4F5"},  {"power_calc", "B2F07723"},
#if K2_TEST_MATH_OPT
        {"math_opt", "EBB71BCE"},
#endif
        {"blend565", "2B0E04E3"}, {"text_aa", "B8B65FCE"},    {"text_big", "19E1B5F5"},
        {"gfx_fill", "041E7430"},    {"mem_ops", "8B0882C5"},  {"fmt_line", "0F171019"},   {"pd_codec", "D2F661A5"},
        {"pd_sink", "94898A62"},     {"ws_fast", "7B1CE946"}, {"ws_slow", "7B1CE946"},
        {"qr_encode", "E5CB2E43"},   {"sweep_sum", "0BE6ED52"},  {"fc_classify", "9000DB2E"},
        {"ufcs_codec", "CDFA2E27"},  {"fc_proto", "E9AB8120"}, {"result_rows", "05E003CD"}, {"rd_fast", "D589A245"},    {"rd_slow", "D589A245"},
        {"buttons", "8DED5CE2"},
    };
    for (const Gold& g : kGold) CHECK_COND(sum_of(line_of(report, g.name)) == g.sum);
    CHECK_COND(report.find("want=") == std::string::npos);
    // The header carries the placement switch and the firmware version (tools/gate.py perf step reads fw=).
    CHECK_COND(report.find(" hot=") != std::string::npos);
    CHECK_COND(report.find(" fw=host):") != std::string::npos);
#if K2_TEST_MATH_OPT
    CHECK_COND(report.find("[SKIP]") == std::string::npos);
#else
    CHECK_COND(report.find("[SKIP] math_opt") != std::string::npos);   // reported, counted in neither passed nor total
    CHECK_COND(report.find("(1 skipped)") != std::string::npos);
#endif

    // The data-read canary reads the same table from two places in flash: identical results.
    {
        const std::string fast = sum_of(line_of(report, "rd_fast")), slow = sum_of(line_of(report, "rd_slow"));
        CHECK_COND(fast.size() == 8);
        CHECK_COND(fast == slow);
    }
    // The placement canary runs the same loop twice, from two places in flash: identical results.
    const std::string fast = sum_of(line_of(report, "ws_fast")), slow = sum_of(line_of(report, "ws_slow"));
    CHECK_COND(fast.size() == 8);
    CHECK_COND(fast == slow);

    // No panel traffic and no sink left behind: the drawing checks go to a RAM sink and put the previous one back.
    CHECK_EQ(g_lcd_pixels, px_before);
    CHECK_COND(k2::lcd::get_sink() == nullptr);
    {
        static const k2::lcd::Sink kOther{[](std::uint16_t, std::uint16_t, std::uint16_t, std::uint16_t) {},
                                          [](const std::uint16_t*, std::uint32_t) {}, [](std::uint16_t, std::uint32_t) {}};
        k2::lcd::set_sink(&kOther);
        std::string again;
        CHECK_COND(k2::selftest::run_math(collect, &again, nullptr));
        CHECK_COND(k2::lcd::get_sink() == &kOther);
        k2::lcd::set_sink(nullptr);
        CHECK_EQ(g_lcd_pixels, px_before);
        // Deterministic: the host reads no cycle counter, so a second run prints the same report byte for byte.
        CHECK_COND(again == report);
    }

    TestBackend b;
    k2::shell::Shell sh(b);
    sh.execute("selftest");
    CHECK_COND(b.selftest_called);
    CHECK_COND(b.out.find(pass_line) != std::string::npos);
    CHECK_COND(b.out.find("err:") == std::string::npos);

    b.out.clear();
    sh.execute("selftest extra");
    CHECK_COND(b.out.find("err: usage: selftest") != std::string::npos);

    return test_report("test_math_selftest");
}
