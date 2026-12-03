// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// k2::pd::fusberr: what the FUSB302's error bits say, as pure code over register values (host-tested in
// tests/test_fusb_err.cpp). The driver passes every INTERRUPT, INTERRUPTA and STATUS1 value it reads through a Tracker;
// the interrupt registers clear on read, so a bit is counted by whichever read sees it first. The chip latches these bits
// whatever the MASK registers say (MASKA keeps TXSENT and RETRYFAIL masked, yet transmit() reads both), so counting needs no
// unmasked source and INT_N keeps its edges for received packets.
#pragma once
#include <cstdint>

namespace k2::pd {

// Why the chip's VCONN switch was cut. Appended values only: the remote sends the byte.
enum class VconnFault : std::uint8_t { None = 0, Ocp = 1, OverTemp = 2 };

namespace fusberr {

inline constexpr std::uint8_t kIntCollision = 1u << 1;   // INTERRUPT: a TX found activity on CC and was not sent
inline constexpr std::uint8_t kIntAlert = 1u << 3;       // INTERRUPT: TX_FULL or RX_FULL
inline constexpr std::uint8_t kIntaRetryFail = 1u << 4;  // INTERRUPTA: every auto retry went without a GoodCRC
inline constexpr std::uint8_t kIntaOcpTemp = 1u << 7;    // INTERRUPTA: VCONN switch overcurrent or chip overtemperature
inline constexpr std::uint8_t kSt1Ocp = 1u << 0;         // STATUS1: overcurrent or short on the VCONN switch
inline constexpr std::uint8_t kSt1OvrTemp = 1u << 1;     // STATUS1: die temperature too high
inline constexpr std::uint8_t kSt1RxFull = 1u << 4;      // STATUS1: RX FIFO full

// OCPreg: OCP_RANGE (bit 3) picks 800 mA or 80 mA full scale, OCP_CUR (bits 2:0) n+1 eighths of it. 0x0D = 600 mA nominal.
// The datasheet only characterises the 800 mA setting (trip 600..1000 mA, +-25 %); the same spread at 600 mA still trips no
// lower than ~450 mA, over twice the 1 W (200 mA at 5 V) a VCONN source owes a cable, while a passive e-marker draws a few mA.
// 80 mA full scale could trip on an active cable; 800 mA lets a short draw up to 1 A before the switch opens.
inline constexpr std::uint8_t kOcpReg = 0x0D;
constexpr unsigned ocp_ma(std::uint8_t reg) { return ((reg & 8u) ? 800u : 80u) * ((reg & 7u) + 1u) / 8u; }

struct Counters {
    std::uint16_t collisions = 0;   // I_COLLISION
    std::uint16_t alerts = 0;       // I_ALERT
    std::uint16_t rx_full = 0;      // STATUS1 RX_FULL rising edges
    std::uint16_t retry_fail = 0;   // I_RETRYFAIL
    std::uint16_t tx_timeout = 0;   // transmit() ended with neither TXSENT nor RETRYFAIL (nor a GoodCRC in the RX FIFO)
    std::uint8_t vconn_ocp = 0;     // VCONN trips, by cause (saturating)
    std::uint8_t vconn_ovrtemp = 0;
    std::uint8_t bus_recover = 0;   // I2C bus recoveries after a NACK streak (saturating)
};

constexpr void bump(std::uint16_t& c) { if (c != 0xFFFFu) c++; }
constexpr void bump(std::uint8_t& c) { if (c != 0xFFu) c++; }

struct Tracker {
    Counters n{};
    bool rx_full_prev = false;
    constexpr void interrupt(std::uint8_t i) {
        if (i & kIntCollision) bump(n.collisions);
        if (i & kIntAlert) bump(n.alerts);
    }
    constexpr void interrupta(std::uint8_t ia) { if (ia & kIntaRetryFail) bump(n.retry_fail); }
    constexpr void status1(std::uint8_t s) {
        const bool full = (s & kSt1RxFull) != 0;
        if (full && !rx_full_prev) bump(n.rx_full);
        rx_full_prev = full;
    }
    constexpr void tx_timeout() { bump(n.tx_timeout); }
    constexpr void bus_recover() { bump(n.bus_recover); }
    constexpr void trip(VconnFault f) {
        if (f == VconnFault::Ocp) bump(n.vconn_ocp);
        else if (f == VconnFault::OverTemp) bump(n.vconn_ovrtemp);
    }
};

// The trip decision while the chip's VCONN switch is closed: STATUS1 OVRTEMP names an overtemperature; STATUS1 OCP, or the
// latched I_OCP_TEMP with neither status bit (the switch already opened, so the overcurrent has gone), an overcurrent.
// The switch is blind for its 1.5 ms soft start, so the inrush of a cable's capacitance never trips it.
constexpr VconnFault vconn_fault(bool vconn_on, bool ocp_temp_irq, std::uint8_t status1) {
    if (!vconn_on) return VconnFault::None;
    if (status1 & kSt1OvrTemp) return VconnFault::OverTemp;
    if ((status1 & kSt1Ocp) || ocp_temp_irq) return VconnFault::Ocp;
    return VconnFault::None;
}

}  // namespace fusberr
}  // namespace k2::pd
