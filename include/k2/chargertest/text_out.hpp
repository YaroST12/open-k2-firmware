// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The report card's small text writer (card labels, list tags): one copy of each helper in the image.
#pragma once
#include <cstddef>
#include <cstdint>

#include "k2/core/dec_digits.hpp"
#include "k2/core/strpack.hpp"

namespace k2::report_card::detail {

// Writes into out[cap], always NUL-terminated after the last char; a char past cap - 1 is dropped.
struct Out {
    char* out;
    std::size_t cap;
    std::size_t n = 0;

    void ch(char c) {
        if (n + 1 < cap) out[n++] = c;
        if (cap) out[n] = 0;
    }
    void str(const char* s) {   // plain or K2_P
        n = strpack::append(out, n, strpack::text_room(cap), s);
        if (cap) out[n] = 0;
    }
    void u(std::uint32_t v) { char t[10]; unsigned k = k2::dec_digits(t, v); while (k) ch(t[--k]); }
    // v / div with the fraction (up to two digits) trimmed: 3000 mA -> 3, 3250 -> 3.25
    void frac(std::uint32_t v, std::uint32_t div) {
        u(v / div);
        std::uint32_t f = v % div * 100 / div;
        if (f == 0) return;
        ch('.'); ch(char('0' + f / 10));
        if (f % 10) ch(char('0' + f % 10));
    }
    void end() { out[n < cap ? n : cap - 1] = 0; }
    void milli(unsigned v, unsigned dec) {
        char whole[8];
        unsigned w = v / 1000, k = 0;
        do { whole[k++] = char('0' + w % 10); w /= 10; } while (w && k < sizeof whole);
        while (k) ch(whole[--k]);
        unsigned frac = v % 1000, scale = 100;
        char digits[3];
        unsigned nd = 0;
        for (unsigned i = 0; i < dec && i < 3; ++i, scale /= 10) digits[nd++] = char('0' + frac / scale % 10);
        while (nd && digits[nd - 1] == '0') --nd;
        if (nd) {
            ch('.');
            for (unsigned i = 0; i < nd; ++i) ch(digits[i]);
        }
    }
    void dv(unsigned d) { milli(d * 100u, 1); }
    void volts(unsigned d) { u(d / 10); if (d % 10) { ch('.'); u(d % 10); } ch('V'); }   // 100 mV units: "12V", "20.5V"
    void amps(unsigned ma) {
        const unsigned whole_a = ma / 1000, frac_ma = ma % 1000;
        if (whole_a >= 10) ch(char('0' + whole_a / 10));
        ch(char('0' + whole_a % 10));
        if (frac_ma > 0) {
            ch('.');
            ch(char('0' + frac_ma / 100));
            ch(char('0' + (frac_ma % 100) / 10));
        }
        ch('A');
    }
};

}  // namespace k2::report_card::detail
