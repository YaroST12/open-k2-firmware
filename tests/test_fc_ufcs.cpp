// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// UFCS trigger through fc::Engine against a fake UFCS source that behaves like a real one (reverse-engineered):
// every message that is not an ACK / NCK is acknowledged with its own message number, the source numbers its
// own messages, answers Get_Output_Capabilities with the Baseus FH22 charger's two output modes, answers a Request with
// Accept and, after a delay, Power_Ready (the output moves then), and takes Exit_UFCS_Mode as "back to 5 V".
// The failure knobs cover the lost-ACK, NCK, missing-answer, missing-Power_Ready and dead-source paths.
#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

#include "fc_fake.hpp"
#include "k2/chargertest/charger_test.hpp"   // kCutStepBudgetMs

using namespace k2::fc;
namespace uf = k2::ufcs;

static int g_checks = 0, g_failed = 0;
#define CHECK(c) do { g_checks++; if (!(c)) { g_failed++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

struct FakeUfcs : FakeCharger {
    // How the source behaves.
    bool handshake_ok = true;
    bool answers = true;               // false: never speaks (no ACK, nothing)
    bool reject = false;               // Refuse (busy) instead of Accept
    int busy_requests = 0;             // Refuse (busy) the next N Requests, then serve them
    int range_requests = 0;            // Refuse (out of range) the next N Requests
    bool no_caps = false;              // ACKs Get_Output_Capabilities but never sends the capabilities
    bool no_power_ready = false;       // Accept, but never Power_Ready
    int accept_copies = 1;             // the Accept goes out this many times back to back (its retries piled up in the UART ring)
    bool dead_after_ready = false;     // stops answering anything once Power_Ready was sent
    bool deaf_to_requests = false;     // never ACKs a Request
    bool loopback = false;             // D+/D- shorted (DCP): everything the sink transmits comes straight back to its receiver
    int false_passes = 0;              // the next N handshakes only look answered (the pair, still shorted, is pulled up): echo, no source
    int opens = 0;
    int drop_msgs = 0;                 // ignores (no ACK) the next N messages of the sink
    int drop_requests = 0;             // ignores the next N Request frames
    int nack_msgs = 0;                 // answers the next N messages with NCK
    int overshoot_mv = 0;              // extra volts delivered on a Request (misbehaving source)
    std::uint32_t ack_ms = 1, resp_ms = 5, power_ms = 100;   // the source's own timing
    std::uint32_t tx_ms = 0;           // what sending a frame takes of the sink's clock (a real 5-byte frame: ~0.5 ms, its log line more)
    int info = 0;                      // the questions: 0 ACKed and no answer, 1 answered, 2 refused (unsupported), 3 a Verify_Request only accepted
    bool a120m = false;                // Get_Device_Info upsets it as it did the Anker A120M (a120m_replay)
    std::vector<std::uint8_t> soft_reset_wire;
    std::uint32_t verify_ms = 300;     // Accept to Verify_Response
    // Baseus FH22 charger (hardware log): 3.40-5.50 V 1.00-3.00 A and 5.50-11.00 V 1.00-4.00 A, 50 mA steps.
    std::vector<std::uint8_t> caps = {0x18, 0x02, 0x26, 0x01, 0x54, 0x01, 0x2C, 0x64, 0x28, 0x04, 0x4C, 0x02, 0x26, 0x01, 0x90, 0x64};
    uf::Tuner st = [] { uf::Tuner t; t.addr = uf::kAddrSink; return t; }();   // the source addresses the sink

    // What the source saw.
    struct Seen { bool data; int cmd, id; std::uint32_t at; std::vector<std::uint8_t> payload; };
    struct Wire { std::uint32_t at; std::vector<std::uint8_t> bytes; };
    struct Req { int pos, mv, ma; };
    bool up = false, closed = false, accepted = false;
    std::uint32_t accept_at = 0, ready_at = 0;
    int pings = 0, getcaps = 0, exits = 0, soft_resets = 0, acks = 0, req_frames = 0;
    int id_errors = 0, ack_mismatch = 0;
    int sid = 0, exp = 0;                  // source's next message number, number it expects from the sink
    std::vector<int> owed;                 // numbers of the source's messages the sink has not acknowledged yet, oldest first
    std::vector<Seen> seen;                // every message of the sink that is not an ACK / NCK, retransmissions included
    std::vector<Wire> wire;                // every frame of the sink
    std::vector<Req> requests;             // Requests the source accepted
    struct Ev { std::uint32_t at; std::vector<std::uint8_t> b; };
    std::vector<Ev> evs;                   // frames in flight to the sink
    std::vector<std::uint8_t> rxq;
    std::vector<std::uint8_t> preload;                       // bytes already on the wire when the UART opens
    std::vector<std::pair<uf::Why, std::size_t>> drops;      // (reason, bytes dropped) as the engine reports them
    std::vector<std::pair<int, int>> frames_seen;            // (data?, cmd) of each decoded frame
    std::vector<std::string> retries;                        // phase named by each retransmit report
    void log_ufcs_drop(std::span<const std::uint8_t>, std::size_t used, uf::Why why) override { drops.push_back({why, used}); }
    void log_ufcs_frame(const uf::Frame& f) override { frames_seen.push_back({f.data ? 1 : 0, f.cmd}); }
    void log_ufcs_retry(const char* what, int, std::span<const std::uint8_t>) override { retries.push_back(what); }
    struct ExitLog { bool acked; std::uint32_t ms; int vbus; };
    std::vector<ExitLog> exit_logs;
    void log_ufcs_exit(bool acked, std::uint32_t ms, int vbus) override { exit_logs.push_back({acked, ms, vbus}); }
    std::vector<std::uint32_t> busy_logs;   // the wait each busy retry announced
    void log_ufcs_busy_retry(std::uint32_t ms) override { busy_logs.push_back(ms); }
    struct InfoLog { int ask; uf::Answer state; std::uint32_t at; };
    std::vector<InfoLog> info_logs;
    void log_ufcs_info(int a, const uf::Answers& q) override { info_logs.push_back({a, q.state[std::size_t(a)], now}); }
    std::vector<std::pair<int, std::uint32_t>> after_logs;   // (question, ms since it) of a link reset or loss behind one
    void log_ufcs_after(int a, std::uint32_t ms) override { after_logs.push_back({a, ms}); }
    // Every message the sink sent with this command, in order.
    std::vector<const Seen*> sent(bool data, int cmd) const {
        std::vector<const Seen*> v;
        for (const auto& s : seen)
            if (s.data == data && s.cmd == cmd) v.push_back(&s);
        return v;
    }
    void answer_question(const uf::Frame& f, std::uint32_t t) {
        static const std::uint8_t src[] = {0x00, 0x03, 75, 80, 0x01, 0xF4, 0x00, 0x00};
        static const std::uint8_t dev[] = {0x2C, 0x99, 0x00, 0x07, 0x01, 0x02, 0x03, 0x04};
        static const std::uint8_t cab[] = {0x12, 0x34, 0x00, 0x01, 0x00, 0xC8, 0x07, 0xD0, 0x01, 0xF4};
        static const std::uint8_t err[] = {0x00, 0x00, 0x00, 0x00};
        if (info == 2) return src_refuse(f.id, f.data, f.cmd, uf::kRefuseUnsupported, t);
        if (info == 0) return;
        if (f.data) {
            src_ctl(uf::kCtlAccept, t);
            if (f.cmd == uf::kDataVerifyRequest && info == 1) src_data(uf::kDataVerifyResponse, std::vector<std::uint8_t>(48, 0x5A), t + verify_ms);
            return;
        }
        if (f.cmd == uf::kCtlGetDeviceInfo && a120m) {
            static const std::uint8_t cut[] = {0xAA, 0x46, 0x09, 0x03, 0xAD};
            for (const std::uint32_t ms : {7u, 19u, 31u}) push(now + ms, cut, sizeof cut);
            src_ctl(uf::kCtlSoftReset, now + 53);
            soft_reset_wire = evs.back().b;
            sid = exp = 0;
            return;
        }
        if (f.cmd == uf::kCtlGetSourceInfo) src_data(uf::kDataSourceInfo, src, t);
        else if (f.cmd == uf::kCtlGetDeviceInfo) src_data(uf::kDataDeviceInfo, dev, t);
        else if (f.cmd == uf::kCtlGetCableInfo) src_data(uf::kDataCableInfo, cab, t);
        else src_data(uf::kDataErrorInfo, err, t);
    }

    bool powered() const { return ready_at != 0 && now >= ready_at; }

    // The source's UFCS mode: entered with the handshake, left when it ACKs Exit_UFCS_Mode. The data line held low (our bus
    // reset) while it is still in UFCS mode is a hardware reset: the source cuts VBUS for more than 1 s (reference 5.3).
    bool in_mode = false;
    std::uint32_t left_at = 0;         // when its ACK of Exit_UFCS_Mode went out; 0 = still in UFCS mode
    std::uint32_t dark_until = 0;
    int hw_resets = 0;
    bool in_ufcs_mode() const { return in_mode && (left_at == 0 || now < left_at); }
    void reset_bus() override {
        if (in_ufcs_mode()) { hw_resets++; dark_until = now + 1100; }
        in_mode = false;
        FakeCharger::reset_bus();
    }
    int vbus_mv() override {
        const int v = FakeCharger::vbus_mv();
        return v >= 0 && now < dark_until ? 360 : v;
    }

    // Frames the source sends.
    void push(std::uint32_t at, const std::uint8_t* p, std::size_t n) { evs.push_back({at, {p, p + n}}); }
    void push_ack(int id) {
        std::array<std::uint8_t, 8> b{};
        const auto n = uf::encode_control(b, uf::kCtlAck, std::uint8_t(id), st);
        push(now + ack_ms, b.data(), n);
    }
    void src_ctl(std::uint8_t cmd, std::uint32_t at) {
        std::array<std::uint8_t, 8> b{};
        const auto n = uf::encode_control(b, cmd, std::uint8_t(sid), st);
        owed.push_back(sid);
        sid = (sid + 1) & 15;
        push(at, b.data(), n);
    }
    void src_data(std::uint8_t cmd, std::span<const std::uint8_t> payload, std::uint32_t at) {
        std::array<std::uint8_t, uf::kFrameMax> b{};
        const auto n = uf::encode_data(b, cmd, payload, std::uint8_t(sid), st);
        owed.push_back(sid);
        sid = (sid + 1) & 15;
        push(at, b.data(), n);
    }
    void src_refuse(int refused_id, bool refused_data, int refused_cmd, std::uint8_t reason, std::uint32_t at) {
        std::array<std::uint8_t, 16> b{};
        const auto n = uf::encode_refuse(b, std::uint8_t(sid), std::uint8_t(refused_id), refused_data ? 1 : 0, std::uint8_t(refused_cmd), reason, st);
        owed.push_back(sid);
        sid = (sid + 1) & 15;
        push(at, b.data(), n);
    }
    void src_soft_reset() {   // the source resets its own counters as it sends
        src_ctl(uf::kCtlSoftReset, now + 1);
        sid = 0;
        exp = 0;
    }

    bool ufcs_open() override {
        if (!handshake_ok) return false;
        opens++;
        up = true;
        in_mode = opens > false_passes;
        left_at = 0;
        rxq.insert(rxq.end(), preload.begin(), preload.end());
        return true;
    }
    void ufcs_close() override { closed = true; up = false; }

    void request(const uf::Frame& f, std::uint32_t t) {
        std::uint64_t w = 0;
        for (auto b : f.payload) w = w << 8 | b;
        const Req r{int(w >> 60), int((w >> 16) & 0xFFFF) * 10, int(w & 0xFFFF) * 10};
        std::array<uf::Cap, uf::kMaxCaps> cs{};
        const auto n = uf::decode_caps(caps, cs);
        bool ok = false;
        for (std::size_t i = 0; i < n; i++) {
            const uf::Cap& c = cs[i];
            if (c.pos == r.pos && r.mv >= c.min_mv && r.mv <= c.max_mv && r.ma >= c.min_ma && r.ma <= c.max_ma &&
                r.mv % c.step_mv == 0 && r.ma % c.step_ma == 0)
                ok = true;
        }
        if (range_requests > 0) {
            range_requests--;
            src_refuse(f.id, true, f.cmd, uf::kRefuseRange, t);
            return;
        }
        if (busy_requests > 0 && ok) {
            busy_requests--;
            src_refuse(f.id, true, f.cmd, uf::kRefuseBusy, t);
            return;
        }
        if (reject || !ok) {
            src_refuse(f.id, true, f.cmd, reject ? uf::kRefuseBusy : uf::kRefuseRange, t);
            return;
        }
        requests.push_back(r);
        src_ctl(uf::kCtlAccept, t);
        for (int i = 1; i < accept_copies; i++) evs.push_back({t, evs.back().b});   // same bytes, same message number
        accepted = true;
        accept_at = t;
        vbus_pending = r.mv + overshoot_mv;
        apply_at = t + power_ms;
        if (!no_power_ready) {
            ready_at = t + power_ms;
            src_ctl(uf::kCtlPowerReady, ready_at);
        }
    }

    bool ufcs_send(std::span<const std::uint8_t> tx) override {
        if (!up) return false;
        uf::Frame f;
        std::size_t used = 0;
        if (uf::decode(tx, f, used) != uf::Parse::Ok) return false;
        now += tx_ms;
        wire.push_back({now, {tx.begin(), tx.end()}});
        if (loopback || opens <= false_passes) rxq.insert(rxq.end(), tx.begin(), tx.end());
        if (!f.data && f.cmd == uf::kCtlAck) {
            acks++;
            if (owed.empty() || owed.front() != f.id) ack_mismatch++;   // acknowledged in order, each once
            else owed.erase(owed.begin());
            return true;
        }
        if (!f.data && f.cmd == uf::kCtlNack) return true;
        seen.push_back({f.data, f.cmd, f.id, now, {f.payload.begin(), f.payload.end()}});
        if (!f.data && f.cmd == uf::kCtlPing) pings++;
        if (!f.data && f.cmd == uf::kCtlSoftReset) soft_resets++;
        if (!f.data && f.cmd == uf::kCtlExit) exits++;
        if (f.data && f.cmd == uf::kDataRequest) req_frames++;
        if (!f.data && f.cmd == uf::kCtlExit) { vbus_pending = 5000; apply_at = now + 10; ready_at = 0; }
        if (!answers || opens <= false_passes || (dead_after_ready && powered())) return true;
        if (drop_msgs > 0) { drop_msgs--; return true; }
        if (f.data && f.cmd == uf::kDataRequest) {
            if (deaf_to_requests) return true;
            if (drop_requests > 0) { drop_requests--; return true; }
        }
        if (nack_msgs > 0) {
            nack_msgs--;
            std::array<std::uint8_t, 8> b{};
            const auto n = uf::encode_control(b, uf::kCtlNack, f.id, st);
            push(now + ack_ms, b.data(), n);
            return true;
        }
        if (!f.data && f.cmd == uf::kCtlSoftReset) {   // both sides restart their counters
            push_ack(f.id);
            exp = 0;
            sid = 0;
            owed.clear();
            return true;
        }
        if (f.id == exp) exp = (exp + 1) & 15;
        else if (f.id == ((exp + 15) & 15)) { push_ack(f.id); return true; }   // a repeat: acknowledged again, not served again
        else { id_errors++; exp = (f.id + 1) & 15; }
        push_ack(f.id);
        if (!f.data && f.cmd == uf::kCtlExit) left_at = now + ack_ms;   // back to DCP and 5 V with its ACK
        const std::uint32_t t = now + ack_ms + resp_ms;
        if (!f.data && f.cmd == uf::kCtlGetOutputCap) {
            getcaps++;
            if (!no_caps) src_data(uf::kDataOutputCap, caps, t);
        } else if (f.data && f.cmd == uf::kDataRequest) {
            request(f, t);
        } else if (!f.data && f.cmd >= uf::kCtlGetSourceInfo && f.cmd <= uf::kCtlGetErrorInfo && f.cmd != uf::kCtlGetSinkInfo) {
            answer_question(f, t);
        } else if (f.data && (f.cmd == uf::kDataConfigWatchdog || f.cmd == uf::kDataVerifyRequest)) {
            answer_question(f, t);
        }
        return true;
    }
    std::size_t ufcs_recv(std::span<std::uint8_t> out) override {
        std::vector<Ev> due;
        for (std::size_t i = 0; i < evs.size();) {
            if (evs[i].at <= now) { due.push_back(std::move(evs[i])); evs.erase(evs.begin() + std::ptrdiff_t(i)); }
            else i++;
        }
        std::stable_sort(due.begin(), due.end(), [](const Ev& a, const Ev& b) { return a.at < b.at; });
        for (const auto& e : due) rxq.insert(rxq.end(), e.b.begin(), e.b.end());
        const std::size_t n = std::min(out.size(), rxq.size());
        for (std::size_t i = 0; i < n; i++) out[i] = rxq[i];
        rxq.erase(rxq.begin(), rxq.begin() + std::ptrdiff_t(n));
        return n;
    }
    // Run until `pred` holds or `ms` ran out; the ms it took.
    template <class P> std::uint32_t run_until(Engine& e, P pred, std::uint32_t ms) {
        std::uint32_t i = 0;
        for (; i < ms && !pred(); i++) run(e, 1);
        return i;
    }
};

static std::vector<std::uint8_t> ctl(std::uint8_t cmd, std::uint8_t id) {
    std::array<std::uint8_t, 8> b{};
    const auto n = uf::encode_control(b, cmd, id);
    return {b.begin(), b.begin() + std::ptrdiff_t(n)};
}

static void refusals() {
    FakeUfcs c;
    Engine e(c);
    c.ceiling = 0;
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::NoMonitor);
    c.ceiling = 36000;
    CHECK(e.start(Proto::Ufcs, 9000, false) == Fail::NeedConfirm);
    CHECK(e.start(Proto::Ufcs, 2000, true) == Fail::OverLimit);   // below the 3.3 V floor
    c.ceiling = 8000;
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::OverLimit);
    c.ceiling = 36000;
    c.inline_now = k2::link::Reason::PdContract;
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::Inline);
    CHECK(c.set_calls == 0 && c.resets == 0 && !c.up);   // refusals never touch the pins
}

// The whole negotiation as the Baseus FH22 charger log shows it: Ping (message 0), Get_Output_Capabilities (1),
// our ACK of the capabilities (their message 0), Request (2), our ACK of Accept (their 1) and of Power_Ready
// (their 2); then a Ping every 100 ms.
static void happy_path() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.getcaps == 1);
    CHECK(c.requests.size() == 1 && c.requests[0].pos == 2 && c.requests[0].mv == 9000 && c.requests[0].ma == 2000);
    CHECK(c.seen.size() >= 4);
    CHECK(c.seen[0].cmd == uf::kCtlPing && !c.seen[0].data && c.seen[0].id == 0);
    CHECK(c.seen[1].cmd == uf::kCtlGetOutputCap && !c.seen[1].data && c.seen[1].id == 1);
    CHECK(c.seen[2].cmd == uf::kDataRequest && c.seen[2].data && c.seen[2].id == 2);
    CHECK(c.seen[3].cmd == uf::kCtlPing && !c.seen[3].data && c.seen[3].id == 3);
    CHECK(!c.sent(false, uf::kCtlPing).empty() && c.sent(false, uf::kCtlPing).size() >= 2);
    CHECK(c.id_errors == 0 && c.ack_mismatch == 0 && c.soft_resets == 0);
    CHECK(c.acks == 3);                                            // Output_Capabilities, Accept, Power_Ready
    // the wire bytes of the Baseus FH22 charger log: Ping, Get_Output_Capabilities, our ACK of message 0, the Request header
    CHECK(c.wire.size() >= 4);
    CHECK((c.wire[0].bytes == std::vector<std::uint8_t>{0xAA, 0x20, 0x08, 0x00, 0x63}));
    CHECK((c.wire[1].bytes == std::vector<std::uint8_t>{0xAA, 0x22, 0x08, 0x06, 0xD6}));
    CHECK((c.wire[2].bytes == std::vector<std::uint8_t>{0xAA, 0x20, 0x08, 0x01, 0x4A}));
    CHECK(c.wire[3].bytes.size() == 14 && c.wire[3].bytes[1] == 0x24 && c.wire[3].bytes[2] == 0x09 && c.wire[3].bytes[3] == 0x02);
    CHECK(c.seen[2].at - c.wire[2].at >= uf::kMsgTransDelayMs);    // the Request follows our ACK by tMsgTransDelay
    CHECK(e.reached_mv() >= 8800 && e.reached_mv() <= 9200);
    // keep-alive: one Ping per 100 ms
    const int p0 = c.pings;
    c.run(e, 1000);
    CHECK(c.pings - p0 >= 9 && c.pings - p0 <= 11);
    CHECK(e.state() == State::Active);
    // a level above 5 V needs the confirmation, then 5 V is asked from the first output mode
    CHECK(e.set_target(10000, false) == Fail::NeedConfirm);
    CHECK(e.set_target(5000, false) == Fail::None);
    c.run(e, 800);
    CHECK(c.requests.size() == 2 && c.requests[1].pos == 1 && c.requests[1].mv == 5000 && c.requests[1].ma == 2000);
    CHECK(e.state() == State::Active);
    CHECK(c.id_errors == 0 && c.ack_mismatch == 0 && c.soft_resets == 0);
    // stop: Exit_UFCS_Mode (no Request), then, once the source has ACKed it, the bus reset and the UART released
    e.stop();
    CHECK(c.exits == 1 && c.seen.back().cmd == uf::kCtlExit);
    CHECK(c.requests.size() == 2);
    CHECK(e.state() == State::Idle);
    c.run(e, 10);
    CHECK(c.resets >= 1 && c.closed);
    CHECK(c.hw_resets == 0);
}

static void no_handshake() {
    FakeUfcs c;
    c.handshake_ok = false;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 200);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
    CHECK(c.resets >= 1);
}

// The handshake is stepped (k2/fastcharge/ufcs_hs.hpp): the engine asks for one step a poll, begin only on a session's first,
// waits in place while it is pending, and a stop or a new session cancels one still running.
struct SteppedUfcs final : FakeUfcs {
    int pending_polls = 60, begins = 0, steps = 0, cancels = 0, left = 0;
    k2::ufcs::HsStep ufcs_open_step(bool begin) override {
        ++steps;
        if (begin) { ++begins; left = pending_polls; }
        if (left > 0) { --left; return k2::ufcs::HsStep::Pending; }
        return ufcs_open() ? k2::ufcs::HsStep::Up : k2::ufcs::HsStep::Failed;
    }
    void ufcs_open_cancel() override { ++cancels; }
};
static void stepped_handshake() {
    {
        SteppedUfcs c;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 30);
        CHECK(e.state() == State::Negotiating);
        CHECK(c.begins == 1 && c.steps == 30);
        CHECK(c.wire.empty());                                    // nothing on the UART before the handshake is up
        c.run(e, 1500);
        CHECK(c.begins == 1 && c.steps == 61);
        CHECK(e.state() == State::Active);
        CHECK(c.cancels == 0);
    }
    {   // a stop while the handshake runs cancels it once; the next session begins a fresh one
        SteppedUfcs c;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 10);
        e.stop();
        CHECK(c.cancels == 1);
        CHECK(e.state() == State::Idle);
        c.run(e, 1000);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 1500);
        CHECK(c.begins == 2 && c.cancels == 1);
        CHECK(e.state() == State::Active);
    }
    {   // every attempt failed: no handshake, as the blocking open
        SteppedUfcs c; c.handshake_ok = false;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 200);
        CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
        CHECK(c.cancels == 0);
    }
}

static void no_answer() {
    FakeUfcs c;
    c.answers = false;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(c.resets >= 1);
    CHECK(c.pings >= 3);   // the opener (a Ping) was retried before giving up
    CHECK(c.getcaps == 0);
}

// Chicony W20-045N1B (2026-11-07): a DCP short that also lets the released pair rise passes the handshake, then
// USART2 TX on D- comes back on D+. The echo is our own transmission (receiver address = source), never a source:
// it is not acknowledged, not acted on, and the session ends as a handshake failure, not "no response".
static void loopback_is_no_handshake() {
    FakeUfcs c;
    c.answers = false;
    c.loopback = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
    CHECK(c.acks == 0);                         // no ACK to an echo
    CHECK(c.getcaps == 0);                      // an ACKed Ping would have moved on to Get_Output_Capabilities
    CHECK(c.pings >= 3 && c.pings <= 12);       // the opener kept its own pace
    CHECK(c.resets >= 1 && c.closed);
    CHECK(c.opens == uf::kHsAttempts);          // each false pass counts as an attempt
}

// A handshake that only looked answered is a failed attempt, not a session: the pair is still shorted and pulled up, so D+ rose once D-
// was released and our own Ping came back (Anker Nano Neo 65W, 2026-12-23: 3 of 7 handshakes, fin=11978 us; the passes 8977 to 11978 us).
// The K2 then pinged itself for 500 ms and gave up; it now runs the handshake again, three attempts in all.
static void false_handshake_is_tried_again() {
    for (int n = 0; n <= uf::kHsAttempts; n++) {
        FakeUfcs c;
        c.false_passes = n;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
        c.run(e, 1500);
        CHECK(c.opens == std::min(n + 1, uf::kHsAttempts));
        CHECK(c.hw_resets == 0);
        if (n < uf::kHsAttempts) {
            CHECK(e.state() == State::Active);
            CHECK(c.requests.size() == 1 && c.requests[0].mv == 9000);
            CHECK(c.ack_mismatch == 0 && c.id_errors == 0);
        } else {
            CHECK(e.state() == State::Failed && e.fail() == Fail::NoHandshake);
        }
        e.stop();
        c.run(e, 300);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);   // the attempts are counted per session
        c.false_passes = c.opens + 1;
        c.run(e, 2500);
        CHECK(e.state() == State::Active);
    }
}

// The echo and a real source together (a source behind a short is not expected, but the guard must not cost a real
// reply): echoes are skipped, the sink-addressed ACK and the answers are served, the session reaches the level.
static void echo_beside_a_real_source() {
    FakeUfcs c;
    c.loopback = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.getcaps == 1);
    CHECK(c.requests.size() == 1 && c.requests[0].mv == 9000);
    CHECK(c.acks == 3);                         // Output_Capabilities, Accept, Power_Ready: none for an echo
    CHECK(c.ack_mismatch == 0 && c.id_errors == 0);
}

// A frame addressed to the source or a cable is not ours to answer either, whatever it carries.
static void foreign_address_is_ignored() {
    FakeUfcs c;
    c.answers = false;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 5);
    uf::Tuner other;                            // default tuner addresses the source
    std::array<std::uint8_t, 8> b{};
    for (const auto addr : {uf::kAddrSource, uf::kAddrCable}) {
        other.addr = addr;
        const auto n = uf::encode_control(b, uf::kCtlGetOutputCap, 0, other);
        c.push(c.now + 1, b.data(), n);
    }
    c.run(e, 40);
    CHECK(c.acks == 0);
    CHECK(e.state() != State::Failed);
}

// A source may need a few hundred ms to start its UFCS side: the opener keeps coming for the whole
// listen window (a handful of retries fast, then at the keep-alive pace), then the attempt ends.
static void ping_listen_window() {
    FakeUfcs c;
    c.answers = false;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 400);
    CHECK(e.state() != State::Failed);                 // still listening at 400 ms
    CHECK(c.pings >= 5);
    c.run(e, 200);                                     // 600 ms: past the 500 ms window
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(c.pings <= 12);                              // not a 20 ms flood
    CHECK(!c.retries.empty() && c.retries[0] == "open");
    for (const auto& s : c.seen) CHECK(s.id == 0);     // retransmissions keep the message number
}

// The tuner changes what the engine puts on the wire: header bits, opener code, CRC span, retransmit
// interval and listen window. A silent source sees only the opener frames.
struct TunedSilent : FakeUfcs {
    uf::Tuner tn;
    std::vector<std::vector<std::uint8_t>> sent;
    std::vector<std::uint32_t> sent_ms;
    const uf::Tuner& ufcs_tuner() override { return tn; }
    bool ufcs_send(std::span<const std::uint8_t> tx) override {
        sent.emplace_back(tx.begin(), tx.end());
        sent_ms.push_back(now);
        return true;
    }
    void reply_ctl(std::uint8_t cmd, std::uint8_t id) {
        const auto b = ctl(cmd, id);
        rxq.insert(rxq.end(), b.begin(), b.end());
    }
};

static void tuner_shapes_the_opener() {
    TunedSilent c;
    c.tn.version = 2;
    c.tn.addr = 3;
    c.tn.opener = 1;
    c.tn.crc_sync = true;
    c.tn.retry_ms = 50;
    c.tn.listen_ms = 300;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 200);
    CHECK(!c.sent.empty());
    std::array<std::uint8_t, 8> want{};
    const auto n = uf::encode_control(want, 1, 0, c.tn);
    CHECK(n == 5 && c.sent[0].size() == 5 && std::equal(c.sent[0].begin(), c.sent[0].end(), want.begin()));
    CHECK(c.sent[0][1] == 0x60 && c.sent[0][2] == 0x10);   // receiver address 3, message number 0, version 2
    CHECK(c.sent.size() >= 3 && c.sent_ms[1] - c.sent_ms[0] == 50);   // the tuned retransmit interval
    CHECK(c.sent_ms[2] - c.sent_ms[1] == 50);
    CHECK(e.state() != State::Failed);                // 200 ms: still inside the 300 ms window
    c.run(e, 200);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);   // ended by the tuned window
    // A frame in the tuned format is decoded; the default format is not.
    TunedSilent d;
    d.tn.crc_sync = true;
    Engine f(d);
    CHECK(f.start(Proto::Ufcs, 5000, false) == Fail::None);
    d.reply_ctl(uf::kCtlAck, 0);   // default-format frame: wrong CRC under the tuner
    d.run(f, 20);
    CHECK(d.frames_seen.empty());
    std::array<std::uint8_t, 8> good{};
    const auto m = uf::encode_control(good, uf::kCtlAck, 0, d.tn);
    d.rxq.insert(d.rxq.end(), good.begin(), good.begin() + std::ptrdiff_t(m));
    d.run(f, 20);
    CHECK(d.frames_seen.size() == 1);
}

// Get_Output_Capabilities as the opener: its ACK is followed by the capabilities, no Ping first.
struct OpenerCaps : FakeUfcs {
    uf::Tuner tn;
    const uf::Tuner& ufcs_tuner() override { return tn; }
};

static void capabilities_opener() {
    OpenerCaps c;
    c.tn.opener = uf::kCtlGetOutputCap;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.getcaps == 1 && c.pings >= 1);
    CHECK(c.seen[0].cmd == uf::kCtlGetOutputCap && c.seen[0].id == 0);
    CHECK(c.seen[1].cmd == uf::kDataRequest && c.seen[1].id == 1);
    CHECK(c.id_errors == 0);
}

// A source that starts late still gets through: nothing before 300 ms, then it answers the next opener.
static void late_source_is_heard() {
    FakeUfcs c;
    c.answers = false;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 300);
    CHECK(e.state() != State::Failed);
    c.answers = true;
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.id_errors == 0);
}

// Bytes the receiver cannot use are dropped and reported with the reason, not silently lost.
static void drops_are_reported() {
    FakeUfcs c;
    // A frame with a corrupted CRC (the sync byte is dropped, then its 4 sync-less bytes and 3 bytes
    // of line noise as garbage), then the real thing arrives as usual.
    std::array<std::uint8_t, 8> bad{};
    const auto n = uf::encode_control(bad, uf::kCtlAck, 0);
    bad[n - 1] ^= 0x5A;
    c.preload.assign(bad.begin(), bad.begin() + std::ptrdiff_t(n));
    c.preload.insert(c.preload.end(), {0x00, 0xFF, 0x13});
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);                 // the garbage did not stop the session
    bool nosync = false, crc = false;
    for (const auto& d : c.drops) {
        if (d.first == uf::Why::NoSync && d.second == 7) nosync = true;
        if (d.first == uf::Why::Crc && d.second == 1) crc = true;
    }
    CHECK(nosync);
    CHECK(crc);
    CHECK(!c.frames_seen.empty());                     // decoded frames are reported too
    CHECK(c.frames_seen[0].first == 0 && c.frames_seen[0].second == uf::kCtlAck);   // the Ping's ACK
}

static void level_not_offered() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 30000, true) == Fail::None);   // above every entry (the Baseus FH22 charger stops at 11 V)
    c.run(e, 1000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    CHECK(c.requests.empty() && c.req_frames == 0);
    FakeUfcs d;
    Engine f(d);
    CHECK(f.start(Proto::Ufcs, 12000, true) == Fail::None);
    d.run(f, 1000);
    CHECK(f.state() == State::Failed && f.fail() == Fail::NoBand);
    CHECK(d.req_frames == 0);
}

// A Refuse (data message 9) to the Request ends the attempt.
static void rejected() {
    FakeUfcs c;
    c.reject = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    CHECK(c.req_frames == 2 && c.resets >= 1);         // busy every time: one retry, then the level is given up
    CHECK(!c.accepted);
}

// Accept is not the end: VBUS is judged only after Power_Ready (tPowerSupply), and not before.
static void accept_then_power_ready() {
    FakeUfcs c;
    c.power_ms = 300;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run_until(e, [&] { return c.accepted && c.now >= c.accept_at; }, 600);
    c.run(e, 10);
    CHECK(e.state() == State::Negotiating);
    c.run(e, 200);                                     // 210 ms after the Accept: the output has not moved yet
    CHECK(e.state() == State::Negotiating && e.reached_mv() < 6000);
    CHECK(c.pings == 1);                               // no keep-alive before Power_Ready
    c.run(e, 400);
    CHECK(e.state() == State::Active);
    CHECK(c.id_errors == 0 && c.ack_mismatch == 0);
    // a source close to the limit (540 ms) still passes
    FakeUfcs d;
    d.power_ms = 540;
    Engine f(d);
    CHECK(f.start(Proto::Ufcs, 9000, true) == Fail::None);
    d.run(f, 1800);
    CHECK(f.state() == State::Active);
}

// No Power_Ready after the Accept: a hardware reset, once tPowerSupply (550 ms) plus slack has passed.
static void missing_power_ready() {
    FakeUfcs c;
    c.no_power_ready = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    const auto t = c.run_until(e, [&] { return e.state() == State::Failed; }, 3000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoReady);
    CHECK(c.resets == 1 && c.closed);
    CHECK(c.accepted && c.now - c.accept_at >= uf::kPowerSupplyMs && c.now - c.accept_at <= uf::kPowerSupplyMs + 100);
    CHECK(t < 3000);
}

// The source stays quiet once running: ACKs go missing, the ping is retransmitted nMsgRetryCount times, a
// Soft_Reset (also unanswered) follows, then the bus is reset.
static void source_lost() {
    FakeUfcs c;
    c.dead_after_ready = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::SourceLost);
    CHECK(c.resets >= 1);
    CHECK(c.soft_resets == 1 + uf::kMsgRetryCount);    // one Soft_Reset, retransmitted like any message
    int last_ping_id = -1, same = 0;
    for (const auto& s : c.seen) {
        if (s.cmd != uf::kCtlPing || s.at < c.ready_at) continue;
        if (s.id == last_ping_id) same++;
        last_ping_id = s.id;
    }
    CHECK(same >= uf::kMsgRetryCount);                 // the unanswered ping went out again with its own number
}

static void overvoltage() {
    FakeUfcs c;
    c.overshoot_mv = 3000;   // the source delivers 12 V on a 9 V Request
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::Overvoltage);
}

// NCK: the sender retransmits at once, same message number.
static void nck_is_retransmitted() {
    FakeUfcs c;
    c.nack_msgs = 1;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 10);
    CHECK(c.pings == 2 && c.seen[0].id == 0 && c.seen[1].id == 0);
    CHECK(c.seen[1].at - c.seen[0].at <= 5);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.soft_resets == 0 && c.resets == 0 && c.id_errors == 0);
}

// A lost ACK: the message is repeated after tACKReceive with the same number, the source serves it once.
static void lost_ack_is_retransmitted() {
    FakeUfcs c;
    c.drop_msgs = 2;           // the opener goes unanswered twice
    c.drop_requests = 2;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Active);
    CHECK(c.soft_resets == 0 && c.resets == 0 && c.id_errors == 0);
    CHECK(c.pings >= 3);
    CHECK(c.seen[0].id == 0 && c.seen[1].id == 0 && c.seen[2].id == 0);
    CHECK(c.req_frames == 3 && c.requests.size() == 1);
    CHECK(c.seen[1].at - c.seen[0].at >= 20 && c.seen[1].at - c.seen[0].at <= 25);
}

// A Request that is never acknowledged: 3 retransmissions, a Soft_Reset (acknowledged), the capabilities again,
// the same failure, then the hardware reset.
static void request_never_acked() {
    FakeUfcs c;
    c.deaf_to_requests = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 3000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(c.resets >= 1);
    CHECK(c.soft_resets == 1);
    CHECK(c.req_frames == 2 * (1 + uf::kMsgRetryCount));
    CHECK(c.getcaps == 2);
    CHECK(c.id_errors == 0);
}

// The source never sends the capabilities: Get_Output_Capabilities is asked again with a new number, 3 tries.
static void capabilities_never_come() {
    FakeUfcs c;
    c.no_caps = true;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoResponse);
    CHECK(c.getcaps == 3);
    CHECK(c.seen[1].id == 1 && c.seen[2].id == 2 && c.seen[3].id == 3);
    CHECK(c.resets >= 1 && c.soft_resets == 0);
}

// The silent ways the UFCS step can fail (no source, no capabilities, deaf to the Request, no Power_Ready, a refused handshake; not a reject, busy or out-of-range answer) end inside the clean window of a port that cuts VBUS every 7 s
// (fake clock: silent source 0.5 s, no capabilities 0.19 s, deaf to the Request 0.19 s, no Power_Ready 0.62 s; the real UFCS step took 1.2 s on
// the CUKTECH port).
static void silent_5v_steps_fit_the_cut_window() {
    constexpr std::uint32_t kBudgetMs = k2::charger_test::kCutStepBudgetMs;
    struct Case { int mv; void (*setup)(FakeUfcs&); };
    static const Case cases[] = {
        {5000, [](FakeUfcs& c) { c.answers = false; }},
        {9000, [](FakeUfcs& c) { c.answers = false; }},
        {5000, [](FakeUfcs& c) { c.no_caps = true; }},
        {9000, [](FakeUfcs& c) { c.no_caps = true; }},
        {9000, [](FakeUfcs& c) { c.deaf_to_requests = true; }},
        {9000, [](FakeUfcs& c) { c.no_power_ready = true; }},
        {5000, [](FakeUfcs& c) { c.handshake_ok = false; }},
    };
    for (const auto& k : cases) {
        FakeUfcs c;
        k.setup(c);
        Engine e(c);
        const std::uint32_t t0 = c.now;
        CHECK(e.start(Proto::Ufcs, k.mv, k.mv > 5000) == Fail::None);
        for (int n = 0; n < 20000 && e.state() == State::Negotiating; ++n) c.run(e, 1);
        CHECK(e.state() == State::Failed);
        CHECK(c.now - t0 <= kBudgetMs);
    }
}

// TOPADRE 65 W (2026-11-08): the main loop stalled ~65 ms in an LCD redraw right after the Request, the source sent its
// Accept four times (one per tACKReceive timeout) and all four sat in the UART ring. They are one message (same
// number): the Accept is honoured once and ACKed once; only a retry that arrives in a later read (our ACK may have
// been lost) gets another ACK (8.2.3.2: every message that is not an ACK / NCK is acknowledged).
static void identical_retries_in_one_read() {
    FakeUfcs c;
    c.accept_copies = 4;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run_until(e, [&] { return c.req_frames == 1; }, 1000);
    CHECK(c.req_frames == 1);
    c.now += 65;                                       // the stall: nobody polls the engine
    c.run(e, 1500);
    CHECK(e.state() == State::Active);                 // the Accept counted: Power_Ready was awaited and came
    CHECK(c.requests.size() == 1 && c.soft_resets == 0 && c.id_errors == 0);
    CHECK(c.acks == 3 && c.ack_mismatch == 0);         // Output_Capabilities, Accept (once), Power_Ready
    // the same Accept again in a later read: acknowledged again, nothing else happens
    std::array<std::uint8_t, 8> b{};
    const auto n = uf::encode_control(b, uf::kCtlAccept, 1, c.st);
    c.push(c.now + 1, b.data(), n);
    c.run(e, 20);
    CHECK(c.acks == 4);
    CHECK(e.state() == State::Active && c.soft_resets == 0);
}

// Polling the engine more than once per millisecond (the LCD idle hook does it during a redraw) changes nothing on
// the wire: same messages, same numbers, same count.
static void extra_polls_are_harmless() {
    FakeUfcs a, b;
    Engine ea(a), eb(b);
    CHECK(ea.start(Proto::Ufcs, 9000, true) == Fail::None);
    CHECK(eb.start(Proto::Ufcs, 9000, true) == Fail::None);
    a.run(ea, 1500);
    for (int i = 0; i < 1500; i++) {
        b.run(eb, 1);
        eb.service_ufcs();
        eb.poll();
        eb.service_ufcs();
    }
    CHECK(ea.state() == State::Active && eb.state() == State::Active);
    CHECK(a.wire.size() == b.wire.size());
    CHECK(a.acks == b.acks && a.seen.size() == b.seen.size());
    CHECK(b.id_errors == 0 && b.ack_mismatch == 0 && b.soft_resets == 0);
}

// Soft_Reset from the source in the Keep phase: it is acknowledged, the numbers restart at 0, the opening runs again
// (Ping, capabilities, the same Request) and the session is Active again.
static void soft_reset_from_source() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    const int p0 = c.pings;
    c.run_until(e, [&] { return c.pings > p0; }, 300);   // right after a Ping the next one is 100 ms away
    c.run(e, 5);
    const auto before = c.seen.size();
    const int acks0 = c.acks;
    c.src_soft_reset();
    c.run(e, 350);
    CHECK(e.state() == State::Active);
    CHECK(c.acks == acks0 + 4);                        // the Soft_Reset, then Output_Capabilities, Accept, Power_Ready
    CHECK(c.requests.size() == 2 && c.requests[1].mv == 9000);
    CHECK(c.seen.size() >= before + 3);
    CHECK(c.seen[before].cmd == uf::kCtlPing && c.seen[before].id == 0);   // numbering restarted
    CHECK(c.seen[before + 1].id == 1);
    CHECK(c.id_errors == 0 && c.resets == 0);
}

// The same on a clock that moves while the ACK goes out, as a real one does (Anker A120M, 2026-12-30: the session ended "no response"
// at once, its opener never sent, and the output was cut).
static void soft_reset_on_a_moving_clock() {
    FakeUfcs c;
    c.tx_ms = 1;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    c.src_soft_reset();
    c.run(e, 400);
    CHECK(e.state() == State::Active && e.fail() == Fail::None);
    CHECK(c.requests.size() == 2 && c.hw_resets == 0 && c.resets == 0);
}

// The source drops the pending Power_Ready and restarts the session: what a real source does with a Soft_Reset.
static void src_reset_session(FakeUfcs& c) {
    c.evs.clear();
    c.owed.clear();
    c.ready_at = 0;
    c.src_soft_reset();
}

// TOPADRE 65 W (2026-11-08): Request ACKed, Accept heard, then the source sent Soft_Reset instead of Power_Ready. The
// engine used to wait out the 600 ms Power_Ready timer and fail "voltage not reached". It starts over instead
// (Ping, Get_Output_Capabilities, the same Request) and reaches the level (reverse-engineered: a Soft_Reset restarts both counters).
static void soft_reset_in_power_wait() {
    FakeUfcs c;
    c.power_ms = 300;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 11000, true) == Fail::None);
    c.run_until(e, [&] { return c.accepted; }, 1000);
    c.run(e, 20);                                      // the Accept is read: the engine waits for Power_Ready
    CHECK(c.requests.size() == 1 && e.state() == State::Negotiating);
    const auto at = c.now;
    const auto seen0 = c.seen.size();
    src_reset_session(c);
    c.run(e, 2000);
    CHECK(e.state() == State::Active && e.fail() == Fail::None);
    CHECK(c.requests.size() == 2 && c.requests[1].pos == c.requests[0].pos && c.requests[1].mv == 11000);
    CHECK(c.getcaps == 2 && c.resets == 0 && c.soft_resets == 0);
    CHECK(c.id_errors == 0 && c.ack_mismatch == 0);
    CHECK(c.seen.size() > seen0 + 2);
    if (c.seen.size() <= seen0 + 2) return;
    CHECK(c.seen[seen0].cmd == uf::kCtlPing && c.seen[seen0].id == 0);          // numbering restarted, opener first
    CHECK(c.seen[seen0 + 1].cmd == uf::kCtlGetOutputCap && c.seen[seen0 + 1].id == 1);
    CHECK(c.seen[seen0 + 2].cmd == uf::kDataRequest && c.seen[seen0 + 2].at - at < 100);
    CHECK(e.reached_mv() >= 10800 && e.reached_mv() <= 11200);
}

// A second Soft_Reset before the contract is up is not answered with a third try: the source keeps resetting, the
// engine stops and says so. Once Power_Ready came the budget is renewed (a reset in the Keep phase starts over again).
static void soft_reset_twice_is_bounded() {
    FakeUfcs c;
    c.power_ms = 300;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 11000, true) == Fail::None);
    c.run_until(e, [&] { return c.accepted; }, 1000);
    c.run(e, 20);
    src_reset_session(c);
    c.run_until(e, [&] { return c.requests.size() == 2; }, 1000);
    c.run(e, 20);                                      // second Accept read, Power_Ready pending again
    CHECK(e.state() == State::Negotiating);
    src_reset_session(c);
    c.run(e, 1000);
    CHECK(e.state() == State::Failed && e.fail() == Fail::SourceLost);
    CHECK(c.requests.size() == 2 && c.getcaps == 2 && c.id_errors == 0);
    CHECK(c.exits == 1 && c.hw_resets == 0 && !e.exiting());   // it still talks: left with the Exit, which does not cut its output

    FakeUfcs s;                                        // stop() inside that Exit's wait: Idle at once, the wait goes on
    s.power_ms = 300;
    Engine es(s);
    CHECK(es.start(Proto::Ufcs, 11000, true) == Fail::None);
    s.run_until(es, [&] { return s.accepted; }, 1000);
    s.run(es, 20);
    src_reset_session(s);
    s.run_until(es, [&] { return s.requests.size() == 2; }, 1000);
    s.run(es, 20);
    s.ack_ms = 50;
    src_reset_session(s);
    s.run_until(es, [&] { return es.state() == State::Failed; }, 100);
    CHECK(es.exiting() && s.exits == 1);
    es.stop();
    CHECK(es.state() == State::Idle && es.fail() == Fail::None && es.exiting());
    s.run(es, 100);
    CHECK(es.state() == State::Idle && !es.exiting() && s.exits == 1 && s.hw_resets == 0);

    FakeUfcs k;
    k.power_ms = 50;
    Engine ek(k);
    CHECK(ek.start(Proto::Ufcs, 11000, true) == Fail::None);
    k.run(ek, 1500);
    CHECK(ek.state() == State::Active);
    for (int i = 1; i <= 2; i++) {                     // Power_Ready has come: each reset starts over once
        k.src_soft_reset();
        k.run(ek, 1500);
        CHECK(ek.state() == State::Active && k.requests.size() == std::size_t(1 + i));
    }
    CHECK(k.id_errors == 0 && k.resets == 0);
}

// Messages the sink cannot serve are refused (Refuse, reason "unsupported"), after the ACK and tMsgTransDelay.
static void unsupported_requests_are_refused() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    const int src_id = c.sid;
    const auto before = c.seen.size();
    const auto wires = c.wire.size();
    c.src_ctl(uf::kCtlGetSinkInfo, c.now + 1);
    c.run(e, 50);
    CHECK(e.state() == State::Active);
    std::size_t refuse = 0;
    for (std::size_t i = before; i < c.seen.size(); i++)
        if (c.seen[i].data && c.seen[i].cmd == uf::kDataRefuse) refuse = i;
    CHECK(refuse != 0);
    if (refuse) {
        const auto& p = c.seen[refuse].payload;
        CHECK(p.size() == 4 && p[0] == src_id && p[1] == 0 && p[2] == uf::kCtlGetSinkInfo && p[3] == uf::kRefuseUnsupported);
        // our ACK first (the wire entry after the source's frame), the Refuse at least tMsgTransDelay later
        std::uint32_t ack_at = 0;
        for (std::size_t i = wires; i < c.wire.size(); i++)
            if (c.wire[i].bytes.size() == 5 && c.wire[i].bytes[3] == uf::kCtlAck) { ack_at = c.wire[i].at; break; }
        CHECK(ack_at != 0 && c.seen[refuse].at - ack_at >= uf::kMsgTransDelayMs);
    }
    CHECK(c.acks >= 4 && c.ack_mismatch == 0);         // and the source's ACK of the Refuse came back as expected
    CHECK(c.soft_resets == 0 && c.id_errors == 0);
    // Get_Cable_Info and a Verify_Request are refused too; a Ping from the source only gets its ACK
    const auto b2 = c.seen.size();
    c.src_ctl(uf::kCtlPing, c.now + 1);
    c.run(e, 40);
    for (std::size_t i = b2; i < c.seen.size(); i++) CHECK(!(c.seen[i].data && c.seen[i].cmd == uf::kDataRefuse));
}

// Exit_UFCS_Mode the polite way (reference 5.3: the source returns to DCP and 5 V, the sink checks within 200 ms): stop()
// sends it and keeps the UART, D- idle high, until the source's ACK; only then the bus reset takes the lines low. D- low at
// once, with the source still in UFCS mode, is a hardware reset (data line low >= 2 ms) and the source cuts VBUS for over a
// second (pattern ufcs-exit-cuts-vbus, inferred).
static void exit_waits_for_the_ack() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    const int pings = c.pings;
    e.stop();
    CHECK(e.state() == State::Idle);
    CHECK(c.exits == 1);
    CHECK(e.exiting() && !c.closed && c.resets == 0);   // D- still idle high
    const std::uint32_t took = c.run_until(e, [&] { return c.closed; }, 300);
    CHECK(c.closed && c.resets == 1 && !e.exiting());
    CHECK(took <= c.ack_ms + 5);                        // on the ACK, not at the 200 ms cap
    CHECK(c.hw_resets == 0);
    int low = 99999;
    for (int i = 0; i < 1500; i++) {
        c.run(e, 1);
        low = std::min(low, c.vbus_mv());
    }
    CHECK(low >= 4750);                                 // back to the default 5 V, never cut
    CHECK(c.exits == 1 && c.pings == pings);            // no Exit retransmit, no keep-alive while leaving
    CHECK(c.exit_logs.size() == 1 && c.exit_logs[0].acked && c.exit_logs[0].vbus >= 4750);
    CHECK(e.state() == State::Idle);
}

// A source that never ACKs the Exit: the lines are released at the 200 ms cap (that reset is the hardware reset the
// standard escalates to anyway).
static void exit_without_ack_is_capped() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run_until(e, [&] { return e.state() == State::Active; }, 1500);
    CHECK(e.state() == State::Active);
    c.answers = false;                                  // the source goes deaf
    e.stop();
    c.run(e, 150);
    CHECK(e.exiting() && !c.closed && c.resets == 0);
    c.run(e, 60);
    CHECK(!e.exiting() && c.closed && c.resets == 1);
    CHECK(e.state() == State::Idle);
    CHECK(c.exit_logs.size() == 1 && !c.exit_logs[0].acked && c.exit_logs[0].ms >= 200);
}

// A source that never spoke is past its own wait for our Ping: there is nothing to leave, the lines are let go at once. Before that it may
// still be in UFCS mode: the polite exit.
static void stop_of_an_unheard_session() {
    for (const bool late : {false, true}) {
        FakeUfcs c;
        c.answers = false;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, true) == Fail::None);
        c.run_until(e, [&] { return c.opens == 1 && !c.wire.empty(); }, 1500);
        c.run(e, late ? 160 : 60);
        CHECK(e.state() == State::Negotiating && !e.ufcs_heard());
        e.stop();
        CHECK(e.exiting() == !late);
        CHECK(c.resets == (late ? 1 : 0));
    }
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.ufcs_heard());
}

// start() while the exit runs ends it first (lines released, the reset stamped for the re-detection hold) and opens the new
// session; a repeated stop() (stop_all, a charger test's release) keeps waiting for the ACK, stop_now() ends the wait at once.
static void start_or_stop_during_exit() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    e.stop();
    CHECK(e.exiting());
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    CHECK(!e.exiting() && c.closed && c.resets == 1 && e.state() == State::Negotiating);

    FakeUfcs d;
    Engine f(d);
    CHECK(f.start(Proto::Ufcs, 9000, true) == Fail::None);
    d.run(f, 1500);
    f.stop();
    f.stop();
    CHECK(f.exiting() && !d.closed && d.resets == 0 && d.exits == 1);
    d.run(f, 10);
    CHECK(!f.exiting() && d.closed && d.resets == 1 && d.hw_resets == 0);

    FakeUfcs g;
    Engine h(g);
    CHECK(h.start(Proto::Ufcs, 9000, true) == Fail::None);
    g.run(h, 1500);
    h.stop();
    h.stop_now();
    CHECK(!h.exiting() && g.closed && g.resets == 1 && g.exits == 1);
}

// stop_now() (the scanner's guards: inline, overvoltage, no monitor) releases the lines at once, no Exit.
static void stop_now_skips_the_exit() {
    FakeUfcs c;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    e.stop_now();
    CHECK(c.exits == 0 && c.closed && c.resets == 1 && !e.exiting() && e.state() == State::Idle);
}

// Refuse 0x03 "busy" (table 24: temporarily unable to respond): the Request goes out once more after kUfcsBusyRetryMs (the
// standard names no wait), logged; a second busy gives the level up.
static void busy_request_is_retried_once() {
    FakeUfcs c;
    c.busy_requests = 1;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.req_frames == 2 && c.requests.size() == 1 && c.requests[0].mv == 9000);
    std::vector<std::uint32_t> at;
    for (const auto& s : c.seen) if (s.data && s.cmd == uf::kDataRequest) at.push_back(s.at);
    CHECK(at.size() == 2 && at[1] - at[0] >= 100 && at[1] - at[0] <= 130);
    CHECK(c.busy_logs.size() == 1 && c.busy_logs[0] == 100);
    CHECK(c.id_errors == 0 && c.ack_mismatch == 0 && c.soft_resets == 0);
}

// Any other reason (out of range) is final at once: no second Request, no busy log.
static void range_refusal_is_not_retried() {
    FakeUfcs c;
    c.range_requests = 1;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    CHECK(c.req_frames == 1 && c.busy_logs.empty() && !c.accepted);
}

// Every question goes out kQuietMs or more behind the last ACK of ours.
static constexpr std::uint32_t kQuietMs = 20;
static void questions_keep_the_pace(const FakeUfcs& c) {
    std::uint32_t ack = 0;
    for (const auto& w : c.wire) {
        uf::Frame f;
        std::size_t used = 0;
        CHECK(uf::decode(w.bytes, f, used) == uf::Parse::Ok);
        if (!f.data && f.cmd == uf::kCtlAck) ack = w.at;
        if (f.data ? f.cmd == uf::kDataConfigWatchdog || f.cmd == uf::kDataVerifyRequest : f.cmd >= uf::kCtlGetSourceInfo && f.cmd <= uf::kCtlGetErrorInfo)
            CHECK(w.at - ack >= kQuietMs);
    }
}

// The four information questions, only when asked for: once each, in order, answered / refused / silent told apart, and
// nothing else of the session changes.
static constexpr int kQuestions[] = {uf::kCtlGetSourceInfo, uf::kCtlGetDeviceInfo, uf::kCtlGetCableInfo, uf::kCtlGetErrorInfo};
static void questions_once(int mode, uf::Answer want) {
    FakeUfcs c;
    c.info = mode;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 1000);
    CHECK(e.state() == State::Active && c.info_logs.empty());
    for (const int q : kQuestions) CHECK(c.sent(false, q).empty());
    CHECK(e.ufcs_questions(uf::kAsksInfo));
    c.run(e, 1000);
    questions_keep_the_pace(c);
    CHECK(c.sent(true, uf::kDataConfigWatchdog).empty() && c.sent(true, uf::kDataVerifyRequest).empty());
    std::uint32_t last = 0;
    for (int i = 0; i < 4; i++) {
        const auto v = c.sent(false, kQuestions[i]);
        CHECK(v.size() == 1);
        if (v.empty()) continue;
        CHECK(v[0]->at > last && v[0]->at >= c.sent(true, uf::kDataRequest)[0]->at);
        last = v[0]->at;
        CHECK(e.caps().msgs.state[std::size_t(i)] == want);
    }
    CHECK(c.info_logs.size() == 4);
    CHECK(c.retries.empty() && c.soft_resets == 0 && c.id_errors == 0 && c.ack_mismatch == 0 && c.after_logs.empty());
    const auto p = c.sent(false, uf::kCtlPing);
    for (std::size_t i = 2; i < p.size(); i++) CHECK(p[i]->at - p[i - 1]->at >= uf::kKeepaliveMs && p[i]->at - p[i - 1]->at <= uf::kKeepaliveMs + 2);
    if (mode == 1) {
        const auto& q = e.caps().msgs;
        CHECK(q.payload(uf::kAskSource).size() == 8 && q.payload(uf::kAskCable).size() == 10 && q.payload(uf::kAskError).size() == 4);
        uf::DeviceInfo d;
        CHECK(uf::decode_device_info(q.payload(uf::kAskDevice), d) && d.vid == 0x2C99 && d.sw == 0x0304);
        CHECK(c.info_logs.back().at - c.sent(false, kQuestions[0])[0]->at < 150);
    }
    if (mode == 2) CHECK(e.caps().msgs.reason[uf::kAskError] == uf::kRefuseUnsupported);
    if (mode == 0 && c.info_logs.size() == 4)
        for (int i = 0; i < 4; i++) CHECK(c.info_logs[std::size_t(i)].at - c.sent(false, kQuestions[i])[0]->at <= uf::kResponseWaitMs + 1);
    // once a session: a retarget asks nothing again, and a new session nothing by itself
    CHECK(e.set_target(5000, false) == Fail::None);
    c.run(e, 800);
    CHECK(c.sent(false, uf::kCtlGetSourceInfo).size() == 1);
    e.stop();
    c.run(e, 800);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 2000);
    CHECK(e.state() == State::Active && c.sent(false, uf::kCtlGetSourceInfo).size() == 1 && e.caps().msgs.state[0] == uf::Answer::NotAsked);
}

// Up to the first question of a session on the fake's clock.
static void up_to_first_question(FakeUfcs& c, Engine& e) {
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 800);
    CHECK(e.ufcs_questions(uf::kAsksInfo));
    c.run_until(e, [&] { return !c.sent(false, uf::kCtlGetSourceInfo).empty(); }, 2000);
}

// A Request is never held back by a question in the air, and a refusal of the question that comes late is not the level's.
static void question_never_delays_a_request() {
    FakeUfcs c;
    Engine e(c);
    up_to_first_question(c, e);
    CHECK(e.state() == State::Active);
    const int q_id = c.sent(false, uf::kCtlGetSourceInfo)[0]->id;
    const std::uint32_t at = c.now;
    CHECK(e.set_target(5000, false) == Fail::None);
    c.src_refuse(q_id, false, uf::kCtlGetSourceInfo, uf::kRefuseUnsupported, c.now + 2);
    c.run(e, 800);
    CHECK(c.sent(true, uf::kDataRequest).size() == 2 && c.sent(true, uf::kDataRequest)[1]->at - at <= 1);
    CHECK(e.state() == State::Active && c.requests.size() == 2);
    CHECK(e.caps().msgs.state[uf::kAskSource] == uf::Answer::Refused);
}

static void question_never_delays_the_exit() {
    FakeUfcs c;
    Engine e(c);
    up_to_first_question(c, e);
    const std::uint32_t at = c.now;
    e.stop();
    CHECK(c.exits == 1 && c.sent(false, uf::kCtlExit)[0]->at == at);
    c.run(e, 10);
    CHECK(!e.exiting() && c.resets >= 1 && c.hw_resets == 0 && c.id_errors == 0);
    CHECK(c.sent(false, uf::kCtlGetDeviceInfo).empty());
}

// A source that resets behind a question: named in the log, and nothing more is asked of it.
static void source_reset_behind_a_question() {
    FakeUfcs c;
    Engine e(c);
    up_to_first_question(c, e);
    c.src_soft_reset();
    c.run(e, 1500);
    CHECK(e.state() == State::Active);
    CHECK(c.after_logs.size() == 1 && c.after_logs[0].first == uf::kAskSource && c.after_logs[0].second <= 5);
    CHECK(c.sent(false, uf::kCtlGetSourceInfo).size() == 1 && c.sent(false, uf::kCtlGetDeviceInfo).empty());
    CHECK(e.caps().msgs.state[uf::kAskDevice] == uf::Answer::NotAsked);
}

// A source that goes dead on a question: the session is lost as it would be, and the log says what preceded it.
static void source_lost_behind_a_question() {
    FakeUfcs c;
    Engine e(c);
    up_to_first_question(c, e);
    c.answers = false;
    c.run(e, 1500);
    CHECK(e.state() == State::Failed && e.fail() == Fail::SourceLost);
    CHECK(c.after_logs.size() == 1);
}

// stop(n), the end of a test's unit: n questions, then the Exit. Bounded, Idle only behind the Exit, one Exit.
static void last_questions(int n, int mode, uf::Answer dog, uf::Answer verify, std::uint32_t lo, std::uint32_t hi) {
    FakeUfcs c;
    c.info = mode;
    Engine e(c);
    CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
    c.run(e, 800);
    CHECK(e.state() == State::Active && c.info_logs.empty());
    const std::uint32_t at = c.now;
    e.stop(n);
    CHECK(e.exiting() && c.exits == 0);
    c.run_until(e, [&] { return !e.exiting(); }, 3000);
    CHECK(e.state() == State::Idle && c.exits == 1 && c.hw_resets == 0 && c.soft_resets == 0 && c.id_errors == 0 && c.retries.empty());
    CHECK(c.now - at >= lo && c.now - at <= hi);
    std::printf("last %d questions, mode %d: %u ms\n", n, mode, unsigned(c.now - at));
    questions_keep_the_pace(c);
    for (const int q : kQuestions) CHECK(c.sent(false, q).size() == 1);
    CHECK(e.caps().msgs.state[uf::kAskWatchdog] == dog && e.caps().msgs.state[uf::kAskVerify] == verify);
    const auto w = c.sent(true, uf::kDataConfigWatchdog), v = c.sent(true, uf::kDataVerifyRequest);
    CHECK(w.size() == (n == uf::kAsks ? 1u : 0u) && v.size() == w.size());
    if (w.size() == 1) CHECK((w[0]->payload == std::vector<std::uint8_t>{0x03, 0xE8}));
    if (v.size() == 1) CHECK(v[0]->payload.size() == 17);
    CHECK(c.after_logs.empty());
}

// Behind stop(n): above 5 V the Exit goes at once (0); a second stop() does not wait (1); a source that resets (2), dies (3), resets twice
// (4) or never leaves a gap (5) ends it Idle, not Failed, and only a dead one meets the bus reset while it may still be in UFCS mode.
static void last_questions_let_go() {
    for (const int how : {0, 1, 2, 3, 4, 5}) {
        FakeUfcs c;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, how == 0 ? 9000 : 5000, true) == Fail::None);
        c.run(e, 800);
        CHECK(e.state() == State::Active);
        const std::uint32_t at = c.now;
        e.stop(uf::kAsks);
        if (how == 0) { CHECK(c.exits == 1); continue; }
        c.run_until(e, [&] { return !c.sent(false, uf::kCtlGetDeviceInfo).empty(); }, 300);
        const auto questions = c.sent(false, uf::kCtlGetCableInfo).size();
        if (how == 1) { e.stop(); CHECK(c.exits == 1); }
        if (how == 2 || how == 4) c.src_soft_reset();
        if (how == 4) { c.run(e, 5); c.src_soft_reset(); }
        if (how == 3) c.answers = false;
        if (how == 5) for (std::uint32_t t = 5; t < 4000; t += 10) c.src_ctl(uf::kCtlPing, c.now + t);
        c.run_until(e, [&] { return !e.exiting(); }, 3500);
        CHECK(e.state() == State::Idle && e.fail() == Fail::None && !e.exiting() && c.now - at < (how == 5 ? 2600u : 1000u));
        CHECK(c.after_logs.size() == (how == 1 || how == 5 ? 0u : 1u));
        CHECK(c.exits == (how == 3 ? 0 : 1) && c.hw_resets == (how == 3 ? 1 : 0));
        if (how != 5) CHECK(c.sent(false, uf::kCtlGetCableInfo).size() == questions);
        if (how == 2 || how == 4) CHECK(c.sent(false, uf::kCtlExit)[0]->id == 0 && c.id_errors == 0);
    }
}

// A session that ends with a question in the air closes it as cut: by a stop, a guard or stop_now(). A source
// that dies on one has not answered it.
static void a_question_in_the_air_is_cut() {
    for (const int how : {0, 1, 2, 3}) {
        FakeUfcs c;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 800);
        CHECK(e.ufcs_questions(uf::kAsksInfo));
        c.run_until(e, [&] { return !c.sent(false, uf::kCtlGetDeviceInfo).empty(); }, 300);
        CHECK(e.caps().msgs.state[uf::kAskDevice] == uf::Answer::Pending);
        if (how == 0) e.stop();
        if (how == 1) c.ceiling = 4000;   // a guard
        if (how == 2) e.stop_now();
        if (how == 3) c.answers = false;
        c.run(e, 1000);
        CHECK(e.state() != State::Active && !e.exiting());
        CHECK(e.caps().msgs.state[uf::kAskDevice] == (how == 3 ? uf::Answer::Silent : uf::Answer::Cut));
        CHECK(e.caps().msgs.state[uf::kAskCable] == uf::Answer::NotAsked);
        CHECK(c.info_logs.back().ask == uf::kAskDevice && c.info_logs.size() == 2);   // the web reads again on that line
    }
}

// The shell's read: the live session asks in its gaps and holds its level; no session, no question.
static void questions_in_a_live_session() {
    FakeUfcs c;
    c.info = 1;
    Engine e(c);
    CHECK(!e.ufcs_questions(uf::kAsks));
    CHECK(e.start(Proto::Ufcs, 9000, true) == Fail::None);
    c.run(e, 800);
    CHECK(e.ufcs_questions(uf::kAsks));
    c.run(e, 1200);
    CHECK(e.state() == State::Active && !e.exiting() && c.exits == 0);
    CHECK(e.caps().msgs.state[uf::kAskWatchdog] == uf::Answer::Accepted && e.caps().msgs.state[uf::kAskVerify] == uf::Answer::Answered);
    CHECK(c.requests.size() == 1);
}

// Anker A120M, 2026-12-30: behind Get_Device_Info it sent the message before (id 3, data command 3) three more times as five bytes
// with a good CRC and no length, 7, 19 and 31 ms after the question, then a Soft_Reset (id 4) at 53 ms. The run lost its UFCS rows and
// VBUS for 1.4 s. The same bytes at the same times: at a test's end the session closes Idle with one Exit, a held one takes its level
// up again, and VBUS stays.
static void a120m_replay() {
    for (const bool held : {false, true}) {
        FakeUfcs c;
        c.info = 1;
        c.a120m = true;
        c.tx_ms = 1;
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, false) == Fail::None);
        c.run(e, 800);
        CHECK(e.state() == State::Active);
        if (held) CHECK(e.ufcs_questions(uf::kAsksInfo)); else e.stop(uf::kAsksInfo);
        int low = 5000;
        for (int i = 0; i < 1500; i++) { c.run(e, 1); low = std::min(low, c.vbus_mv()); }
        CHECK(c.soft_reset_wire == (std::vector<std::uint8_t>{0xAA, 0x48, 0x08, 0x04, 0x77}));   // the numbers are the measured ones
        CHECK(std::count(c.drops.begin(), c.drops.end(), std::pair{uf::Why::Length, std::size_t(1)}) == 3);
        CHECK(c.after_logs.size() == 1 && c.after_logs[0].first == uf::kAskDevice);
        CHECK(e.fail() == Fail::None && !e.exiting() && c.hw_resets == 0 && low > 4900);
        CHECK(e.state() == (held ? State::Active : State::Idle) && c.exits == (held ? 0 : 1) && c.requests.size() == (held ? 2u : 1u));
        CHECK(c.sent(false, uf::kCtlGetDeviceInfo).size() == 1 && c.sent(false, uf::kCtlGetCableInfo).empty());
    }
}

// Anker A120M, 2026-12-31, run 21 of a night: its capabilities, the K2's Request for 5 V, its Accept 6 ms behind its ACK, the K2's ACK, then
// nothing for the whole wait. The K2's frames are the recorded ones, and the same session with a Power_Ready goes out byte for byte alike. The
// end is the K2's bus reset with the source still in UFCS mode: its hardware reset, so that is what takes VBUS away.
static void no_power_ready_replay() {
    const std::vector<std::vector<std::uint8_t>> k2 = {{0xAA, 0x20, 0x08, 0x00, 0x63}, {0xAA, 0x22, 0x08, 0x06, 0xD6}, {0xAA, 0x20, 0x08, 0x01, 0x4A},
        {0xAA, 0x24, 0x09, 0x02, 0x08, 0x10, 0x00, 0x00, 0x00, 0x01, 0xF4, 0x00, 0xC8, 0xC3}, {0xAA, 0x22, 0x08, 0x01, 0x09}};
    for (const bool silent : {true, false}) {
        FakeUfcs c;
        c.no_power_ready = silent;
        c.caps = {0x18, 0x04, 0x4C, 0x01, 0xF4, 0x01, 0x2C, 0x64};
        c.ack_ms = 3;
        c.resp_ms = 6;
        c.power_ms = 16;                               // the median of the night's good rows
        Engine e(c);
        CHECK(e.start(Proto::Ufcs, 5000, true) == Fail::None);
        c.run_until(e, [&] { return e.state() != State::Negotiating; }, 3000);
        CHECK(c.wire.size() >= k2.size());
        for (std::size_t i = 0; i < k2.size() && i < c.wire.size(); i++) CHECK(c.wire[i].bytes == k2[i]);
        if (silent) {
            CHECK(c.wire.size() == k2.size() && c.hw_resets == 1);
            CHECK(e.state() == State::Failed && e.fail() == Fail::NoReady);
            CHECK(c.now - c.accept_at >= uf::kPowerWaitMs && c.now - c.accept_at <= uf::kPowerWaitMs + 5);
        } else {
            CHECK(e.state() == State::Active && c.hw_resets == 0);
        }
    }
}

// A level the source refuses behind the questions is its answer to the Request, no loss: nothing is blamed on a question.
static void refused_level_is_not_blamed_on_a_question() {
    FakeUfcs c;
    Engine e(c);
    up_to_first_question(c, e);
    c.range_requests = 1;
    CHECK(e.set_target(5000, false) == Fail::None);
    c.run(e, 800);
    CHECK(e.state() == State::Failed && e.fail() == Fail::NoBand);
    CHECK(c.after_logs.empty());
}

int main() {
    refusals();
    happy_path();
    no_handshake();
    stepped_handshake();
    no_answer();
    loopback_is_no_handshake();
    false_handshake_is_tried_again();
    echo_beside_a_real_source();
    foreign_address_is_ignored();
    ping_listen_window();
    tuner_shapes_the_opener();
    capabilities_opener();
    late_source_is_heard(); stop_of_an_unheard_session();
    drops_are_reported();
    level_not_offered();
    rejected();
    accept_then_power_ready();
    missing_power_ready();
    source_lost();
    overvoltage();
    nck_is_retransmitted();
    lost_ack_is_retransmitted();
    request_never_acked();
    capabilities_never_come();
    silent_5v_steps_fit_the_cut_window();
    identical_retries_in_one_read();
    extra_polls_are_harmless();
    soft_reset_from_source();
    soft_reset_on_a_moving_clock();
    soft_reset_in_power_wait();
    soft_reset_twice_is_bounded();
    unsupported_requests_are_refused();
    exit_waits_for_the_ack();
    exit_without_ack_is_capped();
    start_or_stop_during_exit();
    stop_now_skips_the_exit();
    busy_request_is_retried_once();
    range_refusal_is_not_retried();
    questions_once(1, uf::Answer::Answered);
    questions_once(2, uf::Answer::Refused);
    questions_once(0, uf::Answer::Silent);
    question_never_delays_a_request();
    question_never_delays_the_exit();
    source_reset_behind_a_question();
    source_lost_behind_a_question();
    refused_level_is_not_blamed_on_a_question();
    const auto na = uf::Answer::NotAsked;
    last_questions(uf::kAsksInfo, 1, na, na, 100, 200);
    last_questions(uf::kAsksInfo, 2, na, na, 80, 200);
    last_questions(uf::kAsksInfo, 0, na, na, 240, 480);
    last_questions(uf::kAsks, 1, uf::Answer::Accepted, uf::Answer::Answered, 440, 600);
    last_questions(uf::kAsks, 2, uf::Answer::Refused, uf::Answer::Refused, 120, 260);
    last_questions(uf::kAsks, 0, uf::Answer::Silent, uf::Answer::Silent, 360, 700);
    last_questions(uf::kAsks, 3, uf::Answer::Accepted, uf::Answer::Accepted, 1200, 1700);
    last_questions_let_go();
    a_question_in_the_air_is_cut();
    questions_in_a_live_session();
    a120m_replay();
    no_power_ready_replay();
    std::printf("test_fc_ufcs: %d checks, %d failed\n", g_checks, g_failed);
    return g_failed ? 1 : 0;
}
