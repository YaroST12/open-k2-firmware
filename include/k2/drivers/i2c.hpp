// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Bit-banged I2C masters on GPIOB. Two buses, both plain register-level GPIO toggling:
//   Fusb: PB10 SCL / PB11 SDA, open drain with external pull-ups, clock stretching. Timed to the chip's 1 MHz fast-mode-plus
//         limits (i2c_timing.hpp, about 700 kHz in practice); the slow fallback is the old ~350 kHz.
//   Ina:  PB8  SCL / PB9  SDA, push-pull, SDA turned into a pull-up input to read; ~200 kHz.
// Register accesses are one transaction each: [S addr+W reg {data|Sr addr+R data}* P].
#pragma once
#include <cstdint>
#include <span>

namespace k2::i2c {

enum class Bus : std::uint8_t { Fusb = 0, Ina = 1 };

// Configure the two buses' own pins (FUSB302 SCL/SDA/INT_N, INA SCL/SDA), then recover both
// buses with 9 clock pulses and a STOP so a slave stuck mid-byte releases SDA.
void init();

// Cold bus recovery: 9 SCL pulses with SDA released, then a START-less STOP to free a slave stuck mid-byte.
void recover(Bus bus);

// Write `data` to consecutive registers starting at `reg`. False on any NACK. On the Fusb bus a NACK of the address or register
// byte is retried once (i2c_retry.hpp); a data byte NACK is not.
bool write(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<const std::uint8_t> data);

// Read `out.size()` bytes starting at `reg` (repeated start). False on NACK of the address
// or register byte (retried once on the Fusb bus, nothing was read yet); the last byte is NACKed as the protocol requires.
bool read(Bus bus, std::uint8_t dev, std::uint8_t reg, std::span<std::uint8_t> out);

// Address-only probe [S dev+W P]: true when `dev` (7-bit) ACKs its address. No data byte follows, so nothing is written.
bool probe(Bus bus, std::uint8_t dev);

// Random-address read of a device with an n-byte word address (a 24Cxx EEPROM): [S dev+W word... Sr dev+R out... P]. The word
// address bytes go out in the write phase that precedes the repeated start; there is no data byte and no way to send one.
// False on a NACK of the address or of a word byte.
bool read_word(Bus bus, std::uint8_t dev, std::span<const std::uint8_t> word, std::span<std::uint8_t> out);

// Bus errors since boot, per bus (saturating): NACKs of write() / read() (probe()'s expected NACKs are not counted), clock
// stretches that outlasted the wait (the slave held SCL low), and nack_fail: the NACKs whose one retry failed too (the operation
// was lost; nacks - nack_fail were saved by the retry or were data-phase NACKs that are not retried).
struct Stats { std::uint16_t nacks = 0, stretch_timeouts = 0, nack_fail = 0; };
Stats stats(Bus bus);

// The Fusb bit timing. Unchecked (the fast timing) from init() until the FUSB302 driver's boot check has run: it sets Fast, or
// Slow (the old timing) after a NAK or a read-back mismatch. The values go to the remote readout.
enum class FusbSpeed : std::uint8_t { Unchecked = 0, Fast = 1, Slow = 2 };
void set_fusb_speed(FusbSpeed s);
FusbSpeed fusb_speed();

inline bool write_reg(Bus bus, std::uint8_t dev, std::uint8_t reg, std::uint8_t val) {
    return write(bus, dev, reg, {&val, 1});
}
inline bool read_reg(Bus bus, std::uint8_t dev, std::uint8_t reg, std::uint8_t& val) {
    return read(bus, dev, reg, {&val, 1});
}

}  // namespace k2::i2c
