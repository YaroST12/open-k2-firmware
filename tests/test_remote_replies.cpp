// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Pins every remote reply byte for a sweep of request shapes: each command id 0..0x7F, each payload length 0..59, a set of
// byte patterns and a p[0] x p[1] grid at lengths 1..6, a fresh fake backend per request (idle, then busy). One FNV-1a hash of the replies per command, golden in
// tests/fixtures/remote_replies.txt (K2_WRITE_REPLIES=1 rewrites it; K2_DUMP_REPLIES=<cmd> prints that command's statuses).
// Guards refactors of the dispatcher's length / argument checks: the wire must not move by one byte.
#include "test_util.h"
#include "k2/core/remote_proto.hpp"
#include "k2/core/remote.hpp"
#include <array>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <memory>
#include <string>
#include <vector>

#include "fake_remote_backend.hpp"

namespace {

using Frame = std::array<uint8_t, kFrameSize>;

// The payload patterns tried at every length: fills, a first byte 0..12 / 0x7F over zeros and over 0xFF, a ramp.
std::vector<uint8_t> pattern(size_t k, size_t len) {
    std::vector<uint8_t> p(len, 0);
    static constexpr uint8_t kFill[] = {0x00, 0x01, 0x02, 0x03, 0x05, 0x08, 0xFF};
    constexpr size_t kFills = sizeof kFill;
    if (k < kFills) { std::fill(p.begin(), p.end(), kFill[k]); return p; }
    k -= kFills;
    if (k < 14) { if (len) p[0] = k == 13 ? 0x7F : uint8_t(k); return p; }
    k -= 14;
    if (k < 6) { std::fill(p.begin(), p.end(), 0xFF); if (len) p[0] = uint8_t(k); return p; }
    for (size_t i = 0; i < len; i++) p[i] = uint8_t(i + 1);
    return p;
}
constexpr size_t kPatterns = 7 + 14 + 6 + 1;

// The short-payload grid: p[0] x p[1] independently (the rest zero), so sub-ops and their bounds are reached.
constexpr uint8_t kP1[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 0x1E, 0x1F, 0x7F, 0xFF};
std::vector<uint8_t> grid(size_t k, size_t len) {
    std::vector<uint8_t> p(len, 0);
    const size_t a = k / sizeof kP1, b = k % sizeof kP1;
    p[0] = a <= 40 ? uint8_t(a) : uint8_t(0x7F + (a - 41));   // 0..40, 0x7F..0x82 (0x80 / 0x81 / 0x82 near the sign bit)
    if (len > 1) p[1] = kP1[b];
    return p;
}
constexpr size_t kGrid = 45 * sizeof kP1;

// Two backends: idle, and every busy / locked knob of the fake set, so a check that moves past a Busy answer shows.
std::unique_ptr<Fake> backend(bool busy) {
    auto b = std::make_unique<Fake>();
    if (busy) { b->locked = true; b->fs_busy_value = true; b->ports_busy_value = true; b->timing_busy_value = true; }
    return b;
}

uint32_t fnv(uint32_t h, uint8_t b) { return (h ^ b) * 16777619u; }

// Built with flags that change a command's answers in another host pass: pinned in the default pass only.
bool skipped(uint8_t cmd) {
    (void)cmd;
#if K2_OPPO_PROBE
    if (cmd == static_cast<uint8_t>(Cmd::OppoProbe)) return true;
#endif
#if K2_SPECROWS
    if (cmd == static_cast<uint8_t>(Cmd::ChargerTest)) return true;
#endif
    return false;
}

}  // namespace

int main() {
    std::map<unsigned, uint32_t> got;
    const char *dump = std::getenv("K2_DUMP_REPLIES");
    const long dump_cmd = dump ? std::strtol(dump, nullptr, 0) : -1;
    for (unsigned cmd = 0; cmd < 0x80; cmd++) {
        if (skipped(uint8_t(cmd))) continue;
        uint32_t h = 2166136261u;
        auto one = [&](const std::vector<uint8_t> &p, bool busy, size_t k) {
            const size_t len = p.size();
            {
                std::vector<uint8_t> req = {kReqMagic0, kReqMagic1, uint8_t(cmd), 0x5A, uint8_t(len)};
                req.insert(req.end(), p.begin(), p.end());
                req.resize(kFrameSize, 0);
                auto b = backend(busy);
                Frame rsp;
                rsp.fill(0xEE);
                const bool answered = handle_request(req, *b, rsp);
                h = fnv(h, answered ? 1 : 0);
                h = fnv(h, uint8_t(b->calls));   // how many backend calls the request made: a check moved past one shows
                for (uint8_t x : rsp) h = fnv(h, x);
                if (long(cmd) == dump_cmd)
                    std::printf("busy %d len %2zu pat %4zu: st %u len %u calls %d\n", busy, len, k, rsp[4], rsp[5], b->calls);
            }
        };
        for (int busy = 0; busy < 2; busy++) {
            for (size_t len = 0; len <= kMaxReqPayload; len++)
                for (size_t k = 0; k < kPatterns; k++) one(pattern(k, len), busy, k);
            for (size_t len = 1; len <= 6; len++)
                for (size_t k = 0; k < kGrid; k++) one(grid(k, len), busy, k);
        }
        got[cmd] = h;
    }
    const char *path = "tests/fixtures/remote_replies.txt";
    if (std::getenv("K2_WRITE_REPLIES")) {
        std::FILE *f = std::fopen(path, "w");
        CHECK_COND(f != nullptr);
        if (f) {
            std::fprintf(f, "# cmd hash: FNV-1a of every reply of tests/test_remote_replies.cpp's sweep (K2_WRITE_REPLIES=1 rewrites)\n");
            for (const auto &[c, h] : got) std::fprintf(f, "%02x %08x\n", c, h);
            std::fclose(f);
        }
        return test_report("test_remote_replies");
    }
    std::ifstream in(path);
    CHECK_COND(in.good());
    std::string line;
    size_t seen = 0;
    while (std::getline(in, line)) {
        if (line.empty() || line[0] == '#') continue;
        unsigned c = 0, h = 0;
        if (std::sscanf(line.c_str(), "%x %x", &c, &h) != 2) { CHECK_COND(false); continue; }
        if (skipped(uint8_t(c))) continue;
        seen++;
        const auto it = got.find(c);
        if (it == got.end() || it->second != h) {
            std::printf("cmd 0x%02x: replies changed (hash %08x, golden %08x); K2_DUMP_REPLIES=0x%02x lists them\n", c,
                        it == got.end() ? 0u : it->second, h, c);
            CHECK_COND(false);
        }
    }
    CHECK_EQ(seen, got.size());
    return test_report("test_remote_replies");
}
