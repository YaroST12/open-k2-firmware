// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/chargertest/resume_text.hpp"
#include <cstdio>
#include <string>
#include <string_view>
using namespace k2::resumetext;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

// The texts are K2_PSV-packed: compare and measure them decoded.
static std::string d(std::string_view s) {
    char b[64];
    return std::string(k2::strpack::unpack(s, b));
}

static In combo(unsigned m) {
    In in;
    in.self_now = m & 1; in.gate_ready = m & 2; in.rd_on = m & 4; in.wait_over = m & 8; in.behind_cable = m & 16; in.held = m & 32;
    return in;
}

int main() {
    // Every state fits its field (status 20, row 22, note 29, footer 27): the screenshot of 2026-11-07 cut
    // "Self-powered, VBUS lost" (23) to "Self-powered, VBUS l..." and the footer (37) at the edge.
    for (unsigned m = 0; m < 64; ++m) {
        const In in = combo(m);
        CHECK(!d(status(in)).empty() && d(status(in)).size() <= kStatusMax);
        CHECK(!d(row(in)).empty() && d(row(in)).size() <= kRowMax);
        CHECK(!d(note(in)).empty() && d(note(in)).size() <= kNoteMax);
        CHECK(!d(footer(in)).empty() && d(footer(in)).size() <= kFooterMax);
    }
    // "Self-powered" only when the K2 is self-supplied now.
    for (unsigned m = 0; m < 64; ++m) {
        const In in = combo(m);
        CHECK((d(status(in)).find("Self-powered") != std::string_view::npos) == in.self_now);
        for (const auto s : {d(row(in)), d(note(in)), d(footer(in))}) CHECK(s.find("Self-powered") == std::string_view::npos);
    }
    CHECK(d(status(In{})) == "Rebooted mid-run");
    // The row says what the resume waits for.
    In in;
    CHECK(d(row(in)) == "Waiting for stable 5V");
    in.rd_on = true;
    CHECK(d(row(in)) == "Rd on, charger pending");
    in.wait_over = true;
    CHECK(d(row(in)) == "Waiting for stable 5V");
    in.behind_cable = true;
    CHECK(d(row(in)) == "Needs a direct plug");
    in.held = true;
    CHECK(d(row(in)) == "Press OK to try again");
    in.gate_ready = true;
    CHECK(d(row(in)) == "VBUS 5V stable. Ready");
    std::printf("%d checks, %d failed\n", g_n, g_bad);
    return g_bad != 0;
}
