// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The AHB (HCLK) divider table of the clock driver (k2/drivers/crm.hpp): which dividers exist, their register codes, the
// clocks derived from them. The switch itself runs on hardware.
#include "k2/drivers/crm.hpp"
#include "k2/drivers/systick.hpp"
#include "test_util.h"

#include <initializer_list>

using namespace k2::crm;

static void test_valid_dividers() {
    CHECK_EQ(hclk_div_valid(1), true);
    CHECK_EQ(hclk_div_valid(2), true);
    CHECK_EQ(hclk_div_valid(4), true);
    CHECK_EQ(hclk_div_valid(8), true);
    CHECK_EQ(hclk_div_valid(0), false);
    CHECK_EQ(hclk_div_valid(3), false);
    CHECK_EQ(hclk_div_valid(16), false);
    CHECK_EQ(hclk_div_valid(256), false);
}

static void test_register_codes() {
    CHECK_EQ(ahbdiv_code(1), 0u);
    CHECK_EQ(ahbdiv_code(2), 8u);          // 1000b = /2
    CHECK_EQ(ahbdiv_code(4), 9u);
    CHECK_EQ(ahbdiv_code(8), 10u);
}

static void test_derived_clocks() {
    CHECK_EQ(hclk_hz_for(1), 240'000'000u);
    CHECK_EQ(hclk_hz_for(4), 60'000'000u);
    CHECK_EQ(hclk_hz_for(2), 120'000'000u);
    CHECK_EQ(apb1_hz_for(1), 120'000'000u);   // /2 of HCLK
    CHECK_EQ(apb1_hz_for(2), 120'000'000u);   // half the core clock, the same buses: SPI3, USART2, the USB registers
    CHECK_EQ(apb1_hz_for(4), 60'000'000u);
    CHECK_EQ(apb1_hz_for(8), 30'000'000u);
    CHECK_EQ(timer_hz_for(1), 240'000'000u);  // a timer on a /2 bus runs at 2 x the bus = HCLK
    CHECK_EQ(timer_hz_for(8), 30'000'000u);
}

// The CFG fields a divider needs: the ADC runs at 15 MHz and no bus above 120 MHz at every one of them.
static void test_bus_cfg() {
    const std::uint32_t other = 0xA0370000u | 0xFFu;                 // PLL, clock select and AHB bits: untouched
    CHECK_EQ(bus_cfg(other | 0xFF00u, 1), other | 0xE400u);         // APB1 100b (/2), APB2 100b (/2), ADC 11b (/8): the boot value
    CHECK_EQ(bus_cfg(other | 0xE400u, 2), other | 0xC000u);         // buses /1, ADC /8
    CHECK_EQ(bus_cfg(other | 0xC000u, 4), other | 0x4000u);         // ADC 01b (/4)
    CHECK_EQ(bus_cfg(other | 0x4000u, 8), other);                    // ADC 00b (/2)
    for (const unsigned n : {1u, 2u, 4u, 8u}) {
        CHECK_EQ(apb1_hz_for(n) / adc_div_for(n), 15'000'000u);
        CHECK_EQ(apb1_hz_for(n) <= 120'000'000u, true);
        CHECK_EQ(timer_hz_for(n), apb1_hz_for(n) * (n == 1 ? 2u : 1u));   // the x2 rule: only on a divided bus
    }
}

// The nominal cycle counter goes on across a switch and counts 240 a microsecond at every divider.
static void test_cycle_scale() {
    using k2::systick::CycleScale;
    CycleScale s;
    CHECK_EQ(s.at(1000), 1000u);
    s.switch_to(2, 1000);                       // 240 -> 120 MHz at count 1000
    CHECK_EQ(s.at(1000), 1000u);                // no jump
    CHECK_EQ(s.at(1000 + 120), 1240u);          // 1 us later: 120 counts are 240 nominal cycles
    s.switch_to(4, 1120);
    CHECK_EQ(s.at(1120), 1240u);
    CHECK_EQ(s.at(1120 + 60), 1480u);
    s.switch_to(1, 1180);
    CHECK_EQ(s.at(1180), 1480u);
    CHECK_EQ(s.at(1180 + 240), 1720u);
    s.switch_to(2, 0xFFFFFF00u);                // the counter wraps: differences still hold
    CHECK_EQ(s.at(0x00000100u) - s.at(0xFFFFFF00u), 0x400u);
}

int main() {
    test_bus_cfg();
    test_cycle_scale();
    test_valid_dividers();
    test_register_codes();
    test_derived_clocks();
    return test_report("test_hclk_div");
}
