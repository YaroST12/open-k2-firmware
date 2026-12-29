// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The D+/D- sniffer (src/fastcharge/dpsniff.cpp) against the real shared-RAM lease (src/drivers/mode_ram.cpp): an idle sniffer gives the
// region to a transition capture that asks, a live one keeps it (hardware 2026-12-29: after one SuperVOOC run every PD Spec capture was
// refused until a reboot). The register blocks, the lines and the clock are fakes; the transition capture is a tenant with its own yield.
#include <algorithm>
#include <array>
#include <vector>

#include "k2/drivers/regs.hpp"

namespace k2::dpsniff::reg {   // found before k2::reg by the unqualified reg:: in dpsniff.cpp
using k2::reg::Crm;
struct Nvic { std::uint32_t ISER[8], ICER[8]; };
inline k2::reg::Exti g_exti;
inline k2::reg::Afio g_afio;
inline k2::reg::Crm g_crm;
inline Nvic g_nvic;
inline auto& exti() { return g_exti; }
inline auto& afio() { return g_afio; }
inline auto& crm() { return g_crm; }
inline auto& nvic() { return g_nvic; }
}  // namespace k2::dpsniff::reg

#include "../src/drivers/mode_ram.cpp"
#include "../src/fastcharge/dpsniff.cpp"
#include "test_util.h"

using namespace k2;
using mode_ram::Tenant;

namespace {
std::uint32_t g_ms = 1000;
bool g_dp = false;
int g_kept = 0;
}  // namespace

namespace k2 {
namespace reg { bool host_pin(Port, std::uint8_t, HostPin, unsigned) { return g_dp; } }
namespace usb { void log_fmt(const char*, ...) {} }
namespace systick {
std::uint32_t millis() { return g_ms; }
std::uint32_t micros() { return g_ms * 1000; }
}  // namespace systick
namespace dpdm {
std::uint32_t cycles() { return g_ms * 240000; }
void idle() {}
void set_dp(Drive) {}
void set_dm(Drive) {}
void delay_us(std::uint32_t) {}
}  // namespace dpdm
namespace pdtrace {
std::size_t edges_store(std::span<const std::uint32_t> w, std::uint32_t, std::uint32_t) { ++g_kept; return w.size(); }
}  // namespace pdtrace
}  // namespace k2

namespace {

// The transition capture's side of the lease (src/pd/transcap.cpp arm / yield_unkept / hold_release).
bool g_trans_held = false, g_trans_keep = false;
void trans_disarm() {
    if (g_trans_held) mode_ram::release(Tenant::Trans);
    g_trans_held = false;
}
bool trans_yield() {
    if (!g_trans_keep) trans_disarm();
    return !g_trans_held;
}
bool trans_arm() {
    if (g_trans_held) return true;
    if (!mode_ram::claim(Tenant::Trans)) return false;
    for (const std::uint32_t w : dpsniff::g_buf) if (w) { CHECK_COND(!"the region is not zeroed"); break; }
    mode_ram::set_yield(trans_yield);
    return g_trans_held = true;
}
void edges(int n) {
    for (int i = 0; i < n; ++i) { ++g_ms; g_dp = !g_dp; dpsniff::isr_body(); }
}
std::size_t readable() {
    std::array<std::uint8_t, 240> out{};
    std::size_t used = 0, total = 0;
    const std::size_t n = dpsniff::read_record(0, out, used, total);
    CHECK_EQ(n != 0, total != 0);
    return total;
}
void expect_released() {
    const dpsniff::Status s = dpsniff::status();
    CHECK_EQ(int(s.state), int(dpsniff::State::Idle));
    CHECK_EQ(int(s.reason), int(edges::End::Released));
    CHECK_EQ(int(s.edges), 0);
    CHECK_EQ(int(s.total), 0);
    CHECK_EQ(int(readable()), 0);
}

void a_finished_recording_is_readable_until_the_ram_is_asked_for() {
    CHECK_EQ(int(dpsniff::arm()), int(dpsniff::ArmResult::Ok));
    edges(20);
    CHECK_EQ(trans_arm(), false);   // live: kept, and the recording goes on
    CHECK_EQ(dpsniff::armed(), true);
    edges(20);
    dpsniff::cancel();
    CHECK_EQ(int(dpsniff::status().edges), 40);
    CHECK_EQ(int(readable()), 40);
    CHECK_COND(mode_ram::owner() == Tenant::Sniff);   // nobody asked
    CHECK_EQ(trans_arm(), true);
    CHECK_COND(mode_ram::owner() == Tenant::Trans);
    expect_released();
    CHECK_EQ(dpsniff::status().stored, true);         // the Black Box slot is its own copy
    // An edge that still comes in writes nothing into the new tenant's region.
    edges(5);
    CHECK_COND(std::all_of(std::begin(dpsniff::g_buf), std::end(dpsniff::g_buf), [](std::uint32_t w) { return w == 0; }));
}

void the_other_way_round_as_before() {
    CHECK_EQ(g_trans_held, true);
    g_trans_keep = true;    // waits for its write: it keeps the region
    CHECK_EQ(int(dpsniff::arm()), int(dpsniff::ArmResult::NoRam));
    CHECK_EQ(mode_ram::claimable(Tenant::Sniff), false);
    g_trans_keep = false;
    CHECK_EQ(mode_ram::claimable(Tenant::Sniff), true);   // the SuperVOOC trigger's question makes the capture yield
    CHECK_EQ(g_trans_held, false);
    CHECK_EQ(int(dpsniff::arm()), int(dpsniff::ArmResult::Ok));
    edges(3);
    dpsniff::cancel();
    CHECK_EQ(int(readable()), 3);
    CHECK_EQ(trans_arm(), true);    // and back: each owner registers its own yield
    CHECK_EQ(int(dpsniff::arm()), int(dpsniff::ArmResult::Ok));
    dpsniff::cancel();
}

void a_stream_keeps_the_region_while_it_runs() {
    for (const bool synth : {false, true}) {
        CHECK_EQ(int(synth ? dpsniff::arm_synth(1000) : dpsniff::arm_stream()), int(dpsniff::ArmResult::Ok));
        CHECK_EQ(trans_arm(), false);
        CHECK_EQ(dpsniff::streaming(), true);
        dpsniff::cancel();
        CHECK_EQ(int(readable()), 0);   // the ring wrote over the last recording
        CHECK_EQ(trans_arm(), true);
        trans_disarm();
    }
}

void hook(std::uint32_t) {}
void the_trigger_keeps_the_region_until_its_run_is_over() {
    const std::uint32_t gen0 = dpsniff::hook_buf_gen();
    CHECK_EQ(int(dpsniff::hook_claim()), int(dpsniff::ArmResult::Ok));
    CHECK_EQ(trans_arm(), false);           // claimed, not listening yet
    std::uint32_t gen = 0;
    const auto tail = dpsniff::hook_tail(gen);
    dpsniff::hook_listen(&hook);
    edges(10);
    CHECK_EQ(trans_arm(), false);
    dpsniff::hook_mute();
    CHECK_EQ(trans_arm(), false);
    dpsniff::hook_end();
    std::fill(tail.begin(), tail.end(), std::uint8_t(0xA5));   // the exit watch still writes the wire kept in the tail
    CHECK_EQ(trans_arm(), false);
    CHECK_EQ(gen, dpsniff::hook_buf_gen());
    CHECK_EQ(int(readable()), 10);
    dpsniff::hook_tail_free();
    CHECK_EQ(gen, dpsniff::hook_buf_gen()); // still readable: nobody asked
    CHECK_EQ(trans_arm(), true);
    CHECK_COND(gen != dpsniff::hook_buf_gen() && gen0 != dpsniff::hook_buf_gen());   // the wire's log in the tail is gone, and its owner sees it
    expect_released();
    trans_disarm();
}

void the_monitor_needs_no_region() {
    CHECK_EQ(int(dpsniff::arm()), int(dpsniff::ArmResult::Ok));
    edges(4);
    dpsniff::cancel();
    dpsniff::monitor_enable(true);
    dpsniff::monitor_poll(true, true);
    CHECK_EQ(dpsniff::monitoring(), true);
    CHECK_EQ(trans_arm(), true);
    edges(50);
    CHECK_COND(std::all_of(std::begin(dpsniff::g_buf), std::end(dpsniff::g_buf), [](std::uint32_t w) { return w == 0; }));
    CHECK_EQ(dpsniff::monitoring(), true);
    dpsniff::monitor_yield();
    trans_disarm();
}

}  // namespace

int main() {
    a_finished_recording_is_readable_until_the_ram_is_asked_for();
    the_other_way_round_as_before();
    a_stream_keeps_the_region_while_it_runs();
    the_trigger_keeps_the_region_until_its_run_is_over();
    the_monitor_needs_no_region();
    return test_report("test_dpsniff");
}
