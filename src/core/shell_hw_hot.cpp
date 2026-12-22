// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Hot main-loop poll for the debug shell (kept in the zero-wait flash window; cold handlers live in shell_hw.cpp).
#include "k2/core/shell_hw.hpp"
#include "shell_hw_detail.hpp"

#include <array>
#include <cstdint>
#include <span>

#include "k2/core/dbg_stream_hw.hpp"
#include "k2/core/hot.h"
#include "k2/core/idle_hw.hpp"
#include "k2/core/loop_guard.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/fastcharge/dpsniff.hpp"
#include "tusb.h"

namespace k2::shell_hw {

namespace {
// A named function, not a lambda: the function-pointer thunk of a lambda cannot be listed in tools/zw_hot.txt by a stable name.
void cdc_write_frame(std::span<const std::uint8_t> f) {
    tud_cdc_write(f.data(), static_cast<std::uint32_t>(f.size()));
}
}  // namespace

void poll() {
    using namespace detail;
    if (!g_st.remote) return;
    const bool up = session_up();
    if (!up) {
        if (g_st.session) session_end();
        return;
    }
    if (!g_st.session) {
        g_st.session = true;
#if K2_SHELL_CMDS
        put("open-k2 shell, 'help' lists the commands\r\n"); // k2-plain: hot file
#else
        put("open-k2 log port (commands: tools/k2sh.py)\r\n"); // k2-plain: hot file
#endif
    }
#if K2_SHELL_CMDS
    // A raw level above 5 V-class signalling is only safe under the monitor's ceiling: drop it if VBUS got there.
    if (g_st.raw_dp || g_st.raw_dm) {
        const auto pm = power::read();
        if (!pm || pm->vbus_mv > power::max_request_mv() || (!g_st.fc_started && pm->vbus_mv > kLabAbortMv) || loopguard::locked()) raw_to_hiz();
    }
    if (g_st.silent_until && static_cast<std::int32_t>(systick::millis() - g_st.silent_until) >= 0) silent_end();
    std::array<char, 32> buf;
    for (std::uint32_t n; (n = tud_cdc_read(buf.data(), buf.size())) > 0;) {
        idle_hw::request(true, systick::millis());   // typed input is a command: wake the screen, full clock for the lab timing
        for (std::uint32_t i = 0; i < n; i++) g_shell_ptr->feed(buf[i]);
    }
#elif K2_SELFTEST
    std::array<char, 32> buf;   // the perf gate's image: the one word `selftest` (shell_hw.cpp), no parser
    for (std::uint32_t n; (n = tud_cdc_read(buf.data(), buf.size())) > 0;) selftest_feed(buf.data(), n);
#else
    std::array<char, 32> buf;
    while (tud_cdc_read(buf.data(), buf.size()) > 0) {}   // no parser: typed bytes are dropped
#endif
    if (!usb::cdc_hold()) {
#if K2_LAB   // sniff is a lab word
        // Edge stream: whole frames while the FIFO has room, a few per call, never waiting.
        if (dpsniff::streaming()) {
            dpsniff::stream_service();
            std::array<std::uint8_t, edges::kFrameMax> f;
            for (int i = 0; i < 8 && tud_cdc_write_available() >= f.size(); i++) {
                const std::size_t n = dpsniff::stream_frame(f);
                if (n == 0) break;
                tud_cdc_write(f.data(), static_cast<std::uint32_t>(n));
            }
        }
#endif
        // Debug stream (k2/core/dbg_stream.hpp): whole frames while the FIFO has room, a bounded number per pass, never waiting.
        if (dbg_hw::running())
            dbg_hw::service(tud_cdc_write_available(), cdc_write_frame);
    }
    tud_cdc_write_flush();
}

}  // namespace k2::shell_hw
