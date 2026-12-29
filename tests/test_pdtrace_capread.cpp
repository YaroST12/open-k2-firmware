// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote capture read must terminate on any host offset: the host passes back an arbitrary offset, which can land
// mid-record on a zero byte. A record length byte below the header size (0 included) used to spin the record walk forever.
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <unistd.h>
#include "k2/pd/pdtrace.hpp"
using namespace k2;
static int fails = 0;
#define CHECK(c) do { if (!(c)) { std::printf("FAIL %s:%d %s\n", __FILE__, __LINE__, #c); fails++; } } while (0)

static void on_alarm(int) {
    std::printf("FAIL capture read hung (record walk did not terminate)\n");
    std::fflush(stdout);
    std::_Exit(1);
}

int main() {
    std::signal(SIGALRM, on_alarm);
    alarm(5);
    std::uint8_t out[58];
    {   // corrupt slot: a zero length byte at the read offset
        const std::uint8_t data[16] = {0, 1, 2, 3, 4, 5, 6, 7};
        CHECK(pdtrace::put_capture(pdtrace::Trigger::Contract, data, 0));
        CHECK(pdtrace::remote(pdtrace::kOpCapRead, 0, out) == pdtrace::kReadHeader);   // no whole record to return
    }
    pdtrace::retain_boot(false);
    pdtrace::init();
    pdtrace::mark(pdtrace::kMarkCaps, 0, 0);   // zero payload bytes for a mid-record offset to land on
    pdtrace::vbus_sample(0, 0);
    pdtrace::refusal(0, 0);                    // freezes a capture of the ring
    int slot = -1;
    for (unsigned k = 0; k < pdtrace::kCapSlots; k++)
        if (pdtrace::capture_info(k).trigger == pdtrace::Trigger::Refusal) slot = int(k);
    CHECK(slot >= 0);
    CHECK(pdtrace::remote(pdtrace::kOpCapRead, std::uint32_t(slot) << 16, out) > pdtrace::kReadHeader);
    for (unsigned k = 0; k <= pdtrace::kCapSlots; k++)   // every slot, every offset, one past the end too
        for (std::uint32_t off = 0; off < 64; off++) pdtrace::remote(pdtrace::kOpCapRead, (k << 16) | off, out);
    {   // the ring's own ops: freeze stops it and says so, status and clear report the oldest cursor and the head
        const auto u32 = [&](unsigned at) { return std::uint32_t(out[at] | out[at + 1] << 8 | out[at + 2] << 16 | std::uint32_t(out[at + 3]) << 24); };
        CHECK(pdtrace::remote(pdtrace::kOpFreeze, 1, out) == pdtrace::kReadHeader);
        CHECK(out[0] & pdtrace::kFlagFrozen);
        const std::uint32_t head = u32(5);
        CHECK(head > u32(1));                                  // something is in it
        pdtrace::mark(pdtrace::kMarkCaps, 1, 2);
        CHECK(pdtrace::remote(pdtrace::kOpFreeze, 1, out) && u32(5) == head);   // frozen: the mark is not taken
        CHECK(pdtrace::remote(pdtrace::kOpFreeze, 0, out) && out[0] == 0);
        pdtrace::mark(pdtrace::kMarkCaps, 1, 2);
        CHECK(pdtrace::remote(pdtrace::kOpFreeze, 0, out) && u32(5) > head);
        const std::uint32_t tail = u32(1);
        CHECK(pdtrace::remote(pdtrace::kOpRead, tail, out) > pdtrace::kReadHeader);
        CHECK(u32(1) > tail);                                  // the cursor of the next read
        CHECK(pdtrace::remote(pdtrace::kOpClear, 0, out) == pdtrace::kReadHeader && u32(1) == u32(5));   // empty
        CHECK(pdtrace::remote(pdtrace::kOpCapClear, 0, out) == pdtrace::kReadHeader);
        CHECK(pdtrace::capture_info(unsigned(slot)).trigger != pdtrace::Trigger::Refusal);
        CHECK(pdtrace::remote(pdtrace::kOpRead, 0, std::span(out).first(pdtrace::kReadHeader - 1)) == 0);
    }
    alarm(0);
    std::printf("test_pdtrace_capread: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
