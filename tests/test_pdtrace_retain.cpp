// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// The Black Box ring and capture slots over a reset (k2/pd/pdtrace.hpp Retained): a sealed warm reset keeps the slots that
// walk whole as captures of the previous boot and freezes the ring's tail into a Reboot capture; a power-on reset, a missing
// seal, a wrong magic or a wrong CRC clears both, whatever the memory holds.
#include <cstdint>
#include <cstring>

#include "k2/pd/pdtrace.hpp"
#include "test_util.h"

using namespace k2::pdtrace;

namespace {
constexpr std::size_t kPre = 150;
using Nv = Retained<600, 3, 200>;

void fill(Nv& nv, unsigned n, std::uint32_t ts = 1000) {
    for (unsigned i = 0; i < n; i++) {
        const std::uint8_t p[5] = {kMarkCaps, std::uint8_t(i), 0, 0, 0};
        nv.ring.push(Type::Mark, ts + i * 10, p);
    }
}
// Two finished captures over a used ring.
void populate(Nv& nv) {
    nv.ring.reset();
    nv.caps.reset();
    fill(nv, 20);
    CHECK_EQ(nv.caps.start(Trigger::Contract, 100, nv.ring, kPre), true);
    fill(nv, 5, 5000);
    CHECK_EQ(nv.caps.start(Trigger::HardReset, 200, nv.ring, kPre), true);
    nv.caps.tick(100000);   // both finished
    fill(nv, 10, 9000);
}
unsigned used(const Nv& nv) {
    unsigned n = 0;
    for (std::size_t i = 0; i < 3; i++) n += nv.caps.slot(i).seq != 0;
    return n;
}
bool cleared(const Nv& nv) { return used(nv) == 0 && nv.ring.head() == 0 && nv.ring.tail() == 0 && !nv.ring.frozen(); }
int slot_of(const Nv& nv, Trigger t) {
    for (std::size_t i = 0; i < 3; i++)
        if (nv.caps.slot(i).seq && nv.caps.slot(i).trigger == t) return int(i);
    return -1;
}

void test_kept() {
    static Nv nv;
    populate(nv);
    nv.seal();
    const RetainInfo r = nv.boot(true, kPre);
    CHECK_EQ(int(r.result), int(Retain::Kept));
    CHECK_EQ(r.kept, 2);
    CHECK_EQ(r.tail_bytes > 0 && r.tail_bytes <= kPre, true);
    CHECK_EQ(used(nv), 3u);
    const int rb = slot_of(nv, Trigger::Reboot);
    CHECK_EQ(rb >= 0, true);
    const auto& s = nv.caps.slot(std::size_t(rb));
    CHECK_EQ(s.len, r.tail_bytes);
    CHECK_EQ(s.stored && !s.filling, true);
    CHECK_EQ(s.seq, 3u);                                        // after the two kept ones, in their order
    CHECK_EQ(nv.caps.slot(std::size_t(slot_of(nv, Trigger::Contract))).seq, 1u);
    CHECK_EQ(nv.caps.slot(std::size_t(slot_of(nv, Trigger::HardReset))).seq, 2u);
    for (std::size_t i = 0; i < 3; i++) CHECK_EQ(nv.caps.slot(i).stored, true);
    CHECK_EQ(nv.ring.head(), 0u);                               // the ring starts over
    // The newest capture of this boot takes the oldest slot (the previous boot's Contract) and the next number.
    fill(nv, 3);
    CHECK_EQ(nv.caps.start(Trigger::Detach, 50, nv.ring, kPre), true);
    CHECK_EQ(slot_of(nv, Trigger::Contract), -1);
    CHECK_EQ(nv.caps.slot(std::size_t(slot_of(nv, Trigger::Detach))).seq, 4u);
    CHECK_EQ(nv.caps.slot(std::size_t(slot_of(nv, Trigger::Detach))).stored, false);
    // boot() dropped the seal: a reset that does not seal again keeps nothing.
    CHECK_EQ(int(nv.boot(true, kPre).result), int(Retain::Unsealed));
    CHECK_EQ(cleared(nv), true);
}

// All three slots full: the Reboot capture takes the oldest, and kept counts what is still listed besides it. Reboot after
// reboot replaces the previous Reboot capture, so repeated reboots never push the trigger captures out.
void test_full_and_repeated() {
    static Nv nv;
    populate(nv);
    fill(nv, 4, 20000);
    CHECK_EQ(nv.caps.start(Trigger::Detach, 300, nv.ring, kPre), true);
    nv.caps.tick(200000);
    fill(nv, 6, 30000);
    CHECK_EQ(used(nv), 3u);
    nv.seal();
    RetainInfo r = nv.boot(true, kPre);
    CHECK_EQ(int(r.result), int(Retain::Kept));
    CHECK_EQ(r.tail_bytes > 0, true);
    CHECK_EQ(r.kept, 2);                                        // Contract (oldest) gave its slot to the Reboot capture
    CHECK_EQ(slot_of(nv, Trigger::Contract), -1);
    for (int boot = 0; boot < 3; boot++) {
        fill(nv, 5, 40000 + std::uint32_t(boot) * 1000);
        nv.seal();
        r = nv.boot(true, kPre);
        CHECK_EQ(int(r.result), int(Retain::Kept));
        CHECK_EQ(r.kept, 2);
        CHECK_EQ(r.tail_bytes > 0, true);
        CHECK_EQ(slot_of(nv, Trigger::HardReset) >= 0 && slot_of(nv, Trigger::Detach) >= 0, true);
        CHECK_EQ(used(nv), 3u);
    }
    // a reboot with an empty ring adds nothing and counts every kept capture
    nv.seal();
    r = nv.boot(true, kPre);
    CHECK_EQ(r.tail_bytes, 0);
    CHECK_EQ(r.kept, 3);
}

// Retained memory holds anything until boot() ran (a dark leaves junk; a host replay or an early writer may push before it):
// every field must be a plain byte or integer there, so reading it is defined whatever the bytes are. Under the sanitizer a
// bool or enum with no fixed type here fails this test (clang UBSan "load of value 65, which is not a valid value for type
// 'bool'", world replay 2026-12-12).
void test_junk_before_boot() {
    static Nv nv;
    for (const std::uint8_t fill : {std::uint8_t(0x41), std::uint8_t(0xFF), std::uint8_t(0x02)}) {
        std::memset(static_cast<void*>(&nv), fill, sizeof nv);
        const std::uint8_t p[5] = {kMarkCaps, 0, 0, 0, 0};
        (void)nv.ring.frozen();
        (void)nv.ring.push(Type::Mark, 1, p);                      // an early record into a ring nobody reset
        unsigned flags = 0;
        for (std::size_t i = 0; i < 3; i++) {
            const auto& s = nv.caps.slot(i);
            flags += unsigned(s.filling) + unsigned(s.stored) + unsigned(s.keep);
        }
        (void)flags;
        nv.caps.feed(2, p);                                        // the capture path reads the slot flags too
        CHECK_EQ(int(nv.boot(false, kPre).result), int(Retain::Por));
        CHECK_EQ(cleared(nv), true);
    }
}

void test_cleared_starts() {
    static Nv nv;
    populate(nv);
    nv.seal();
    CHECK_EQ(int(nv.boot(false, kPre).result), int(Retain::Por));   // power-on: never trusted
    CHECK_EQ(cleared(nv), true);
    populate(nv);
    CHECK_EQ(int(nv.boot(true, kPre).result), int(Retain::Unsealed));   // a warm reset nobody sealed (pin, watchdog)
    CHECK_EQ(cleared(nv), true);
    populate(nv);
    nv.seal();
    nv.magic ^= 0x100;
    CHECK_EQ(int(nv.boot(true, kPre).result), int(Retain::BadHeader));
    CHECK_EQ(cleared(nv), true);
    populate(nv);
    nv.seal();
    const_cast<std::uint8_t&>(nv.caps.slot(1).buf[3]) ^= 0x40;   // one bit of a payload the walk would accept
    CHECK_EQ(int(nv.boot(true, kPre).result), int(Retain::BadCrc));
    CHECK_EQ(cleared(nv), true);
}

void test_garbage() {
    static Nv nv;
    for (unsigned seed = 1; seed < 40; seed++) {
        std::uint32_t x = seed * 2654435761u;
        auto* b = reinterpret_cast<std::uint8_t*>(&nv);
        for (std::size_t i = 0; i < sizeof nv; i++) { x = x * 1664525u + 1013904223u; b[i] = std::uint8_t(x >> 24); }
        const RetainInfo r = nv.boot(seed % 2 == 0, kPre);
        CHECK_EQ(r.result != Retain::Kept, true);
        CHECK_EQ(cleared(nv), true);
    }
}

void test_torn_parts() {
    static Nv nv;
    populate(nv);
    const int hr = slot_of(nv, Trigger::HardReset);
    const_cast<std::uint8_t&>(nv.caps.slot(std::size_t(hr)).buf[0]) = 3;   // a record length under the header: torn
    nv.seal();
    RetainInfo r = nv.boot(true, kPre);
    CHECK_EQ(int(r.result), int(Retain::Kept));
    CHECK_EQ(r.kept, 1);                                        // the torn one is dropped, the other kept
    CHECK_EQ(slot_of(nv, Trigger::HardReset), -1);
    CHECK_EQ(slot_of(nv, Trigger::Reboot) >= 0, true);
    // A ring that does not walk whole: the slots stay, no Reboot capture.
    populate(nv);
    nv.ring.push(Type::Mark, 1, std::span<const std::uint8_t>());   // a 6-byte record at the head ...
    const std::uint32_t at = nv.ring.head() - kHeader;
    reinterpret_cast<std::uint8_t*>(&nv.ring)[at % 600] = 200;      // ... whose length now runs past the head (buf_ leads the Ring)
    nv.seal();
    r = nv.boot(true, kPre);
    CHECK_EQ(int(r.result), int(Retain::Kept));
    CHECK_EQ(r.kept, 2);
    CHECK_EQ(r.tail_bytes, 0);
    CHECK_EQ(slot_of(nv, Trigger::Reboot), -1);
    // An empty ring: nothing to freeze.
    populate(nv);
    nv.ring.reset();
    nv.seal();
    r = nv.boot(true, kPre);
    CHECK_EQ(r.tail_bytes, 0);
    CHECK_EQ(used(nv), 2u);
}

// The firmware instance: seal(), a warm boot, the remote capture list's flags and RetainInfo.
void test_device_instance() {
    retain_boot(false);
    init();
    mark(kMarkCaps, 1, 2);
    seal();
    const RetainInfo r = retain_boot(true);
    CHECK_EQ(int(r.result), int(Retain::Kept));
    CHECK_EQ(r.tail_bytes > 0, true);
    int rb = -1;
    for (std::size_t k = 0; k < kCapSlots; k++)
        if (capture_info(k).trigger == Trigger::Reboot) rb = int(k);
    CHECK_EQ(rb >= 0, true);
    CHECK_EQ(capture_info(std::size_t(rb)).stored, true);
    std::uint8_t out[58] = {};
    const std::size_t n = remote(kOpCapList, 0, out);
    constexpr std::size_t list = 4 + kCapSlots * 7;
    CHECK_EQ(n, list + kCapSlots + 4);
    CHECK_EQ(out[4 + std::size_t(rb) * 7], 7);                    // trigger Reboot
    CHECK_EQ(out[list + std::size_t(rb)], 1);                     // from the previous boot
    CHECK_EQ(out[list + kCapSlots], std::uint8_t(Retain::Kept));
    CHECK_EQ(out[list + kCapSlots + 2] | out[list + kCapSlots + 3] << 8, int(r.tail_bytes));
    init();                                                         // a FUSB302 re-init keeps the captures
    CHECK_EQ(capture_info(std::size_t(rb)).trigger, Trigger::Reboot);
}
}  // namespace

int main() {
    test_kept();
    test_full_and_repeated();
    test_junk_before_boot();
    test_cleared_starts();
    test_garbage();
    test_torn_parts();
    test_device_instance();
    return test_report("test_pdtrace_retain");
}
