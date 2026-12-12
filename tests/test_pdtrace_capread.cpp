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
    alarm(0);
    std::printf("test_pdtrace_capread: %s\n", fails ? "FAILED" : "ok");
    return fails ? 1 : 0;
}
