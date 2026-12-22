// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/core/dbg_stream_hw.hpp"

#include <algorithm>
#include <new>
#include <optional>
#include <string_view>

#include "k2/drivers/adc.hpp"
#include "k2/pd/pdtrace.hpp"
#include "k2/drivers/power_monitor.hpp"
#include "k2/chargertest/run_events.hpp"
#include "k2/drivers/systick.hpp"
#include "k2/drivers/sysreset.hpp"
#include "k2/chargertest/session_store.hpp"
#include "k2/drivers/usb.hpp"
#include "k2/core/remote.hpp"
#include "k2/ui/ui.hpp"
#include "k2/core/version.hpp"

extern "C" std::uint32_t k2_stack_free_bytes();
extern "C" std::uint32_t k2_msp_free_bytes();

namespace k2::dbg_hw {
namespace {

// The module state in one object (one literal-pool base per function); zero-initialised and constinit, so it stays in .bss.
struct ModuleState {
    bool mux_inited = false;
    std::uint16_t boot_len = 0;
    Remote* remote = nullptr;
    Ui* ui = nullptr;
    alignas(dbg::Mux) std::uint8_t mux_raw[sizeof(dbg::Mux)]{};   // placement-constructed on first use
};
constinit ModuleState g_st;

dbg::Mux& mux() {
    if (!g_st.mux_inited) {
        new (g_st.mux_raw) dbg::Mux();
        g_st.mux_inited = true;
    }
    return *std::launder(reinterpret_cast<dbg::Mux*>(g_st.mux_raw));
}

std::uint16_t clamp16(std::int32_t v) { return static_cast<std::uint16_t>(std::clamp<std::int32_t>(v, 0, 0xFFFE)); }

// A stack object per service() pass: it holds no state, so it adds nothing to .data/.bss.
#ifdef __arm__
#define K2_DBG_OV
#else
#define K2_DBG_OV override
#endif
struct HwProbe final : dbg::Probe {
    std::uint32_t now_ms() K2_DBG_OV { return systick::millis(); }

    bool power(dbg::PowerSample& s) K2_DBG_OV {
        s.ms = systick::millis();
        const auto pm = power::read_raw();
        s.valid = pm.has_value();
        if (pm) {
            s.vbus = clamp16(pm->vbus_mv);
            s.ibus = static_cast<std::int16_t>(std::clamp<std::int32_t>(pm->current_ma, -32768, 32767));
        }
        if (const auto a = adc::read()) {   // nullopt while the UART owns CC1/CC2
            s.cc1 = clamp16(a->cc1_mv);
            s.cc2 = clamp16(a->cc2_mv);
            s.dp = clamp16(a->dp_mv);
            s.dm = clamp16(a->dm_mv);
        }
        return true;
    }

    void beat(dbg::BeatInfo& b) K2_DBG_OV {
        b.stack_free = static_cast<std::uint16_t>(std::min<std::uint32_t>(k2_stack_free_bytes(), 0xFFFF));
        b.msp_free = static_cast<std::uint16_t>(std::min<std::uint32_t>(k2_msp_free_bytes(), 0xFFFF));
        b.page = g_st.ui ? g_st.ui->page_index() : 0;
        b.usb_dropped = usb::stats_snapshot().log_dropped;
    }

    std::size_t boot_len() K2_DBG_OV { return g_st.boot_len; }
    void boot_read(std::size_t off, std::span<std::uint8_t> out) K2_DBG_OV {
        if (g_st.remote) g_st.remote->boot_text_read(static_cast<std::uint16_t>(off), out);
    }
    std::string_view hash() K2_DBG_OV { return kGitHash; }
    void boot(dbg::BootInfo& b) K2_DBG_OV {
        b.boots = session::boots();
        b.reset_flags = sysreset::reset_flags();
    }
};

#ifdef __arm__
std::uint32_t probe_now_ms() { return HwProbe{}.now_ms(); }
bool probe_power(dbg::PowerSample& s) { return HwProbe{}.power(s); }
void probe_beat(dbg::BeatInfo& b) { HwProbe{}.beat(b); }
std::size_t probe_boot_len() { return HwProbe{}.boot_len(); }
void probe_boot_read(std::size_t off, std::span<std::uint8_t> out) { HwProbe{}.boot_read(off, out); }
std::string_view probe_hash() { return HwProbe{}.hash(); }
void probe_boot(dbg::BootInfo& b) { HwProbe{}.boot(b); }
}  // namespace
}  // namespace k2::dbg_hw
namespace k2::dbg {
std::uint32_t Probe::now_ms() { return dbg_hw::probe_now_ms(); }
bool Probe::power(PowerSample& s) { return dbg_hw::probe_power(s); }
void Probe::beat(BeatInfo& b) { dbg_hw::probe_beat(b); }
std::size_t Probe::boot_len() { return dbg_hw::probe_boot_len(); }
void Probe::boot_read(std::size_t off, std::span<std::uint8_t> out) { dbg_hw::probe_boot_read(off, out); }
std::string_view Probe::hash() { return dbg_hw::probe_hash(); }
void Probe::boot(BootInfo& b) { dbg_hw::probe_boot(b); }
}  // namespace k2::dbg
namespace k2::dbg_hw {
namespace {
#endif

}  // namespace

void init(Remote& remote, Ui& ui) {
    g_st.remote = &remote;
    g_st.ui = &ui;
}

void start(std::uint8_t mask, std::uint16_t hz, bool history) {
    g_st.boot_len = g_st.remote ? g_st.remote->boot_text(true) : 0;
    mux().start(mask, hz, history, pdtrace::live_ring(), usb::log_bin_ring(), runev::live(), systick::millis());
}

dbg::Stats stop() {
    mux().stop();
    return mux().stats();
}

bool running() { return g_st.mux_inited && mux().running(); }
std::uint8_t stream_mask() { return g_st.mux_inited ? mux().mask() : 0; }
dbg::Stats stats() { return mux().stats(); }

unsigned service(std::size_t room, void (*write)(std::span<const std::uint8_t>)) {
    if (!g_st.mux_inited) return 0;
    HwProbe p;
    return mux().service(pdtrace::live_ring(), usb::log_bin_ring(), runev::live(), p, room,
                         [write](std::span<const std::uint8_t> f) { write(f); });
}

}  // namespace k2::dbg_hw
