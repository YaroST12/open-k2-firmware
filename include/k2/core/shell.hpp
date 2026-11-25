// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// USB serial debug shell (pure, host-tested): line editor, command registry and foreground programs. A host terminal
// on the CDC-ACM port types one command per line; the parser checks the grammar, the argument limits and the confirm
// rule, and only then calls the Backend, which is the firmware glue over the existing engines
// (src/core/shell_hw.cpp). Nothing here touches hardware. Echo mode (prompt, editing, history, Tab, programs) is the
// session default; `term raw` gives scripts the bare line protocol.
//
// Safety rules enforced here, same as the remote:
//  - anything that can move VBUS above 5 V (a trigger above 5000 mV, a raw D+/D- level of 0.6 V or
//    3.3 V, which together select a charger voltage) needs a trailing `confirm`;
//  - no target above kMaxMv (the INA226 36 V ceiling); the engine clamps to the real chip again.
#pragma once
#include <array>
#include <cstddef>
#include <cstdint>
#include <string_view>

#include "k2/drivers/dpdm.hpp"
#include "k2/fastcharge/fc_engine.hpp"
#include "k2/core/lab.hpp"
#include "k2/core/strpack.hpp"

namespace k2::shell {

inline constexpr int kMaxMv = 36000;
inline constexpr std::size_t kLineMax = 128;
inline constexpr std::size_t kHistBytes = 256;   // history ring: whole lines, NUL-separated, oldest dropped first

// A parsed `twin ...` line (k2/twin/wire.hpp has the same operations on the HID remote). `seq` is the library number 1..12;
// `all` = every twin; `name` points into the typed line (valid during the call only), at most kTwinNameMax characters.
// LearnInline: interrogate the device inline (twin_hw::inline_start; two Hard Resets, so `confirm` is set only when typed).
enum class TwinOp : std::uint8_t { List, Predict, Run, Status, Learn, LearnSniff, Delete, Rename, Cancel, LearnInline };
inline constexpr std::size_t kTwinNameMax = 24;
inline constexpr unsigned kTwinMax = 12;
struct TwinCmd {
    TwinOp op = TwinOp::List;
    std::uint8_t seq = 0;
    bool all = false;
    bool confirm = false;   // a run and a delete reach the backend only with it
    bool dry = false;       // learn: show what would be saved, save nothing
    bool spoof = false;     // learn inline: show the charger this cable identity for the run only
    std::uint8_t spoof_kind = 0;   // 0 = built-in index, 1 = saved library number (twin::wire::kInlineSpoofBuiltin / Saved)
    std::uint16_t spoof_id = 0;
    std::string_view name;
};

// Every action returns nullptr when done, else a short reason ("busy", "no monitor", ...).
struct Backend {
    virtual void write(std::string_view s) = 0;                // text to the terminal
    virtual void state() = 0;                                  // writes the one-line state itself
    virtual void log_stream(bool on) = 0;
    virtual const char* drive(bool dp, dpdm::Drive d) = 0;     // raw D+ (dp) or D- level
    virtual const char* cc_open(std::uint32_t ms) = 0;
    virtual const char* pd_silent(std::uint32_t seconds) = 0;
    virtual const char* pd_reset() = 0;
    virtual const char* pd_rescan() = 0;
    virtual const char* fc_trigger(fc::Proto p, int mv, bool confirm) = 0;
    virtual const char* fc_reset() = 0;
    // The one-call stop (k2/core/stop.hpp), the same path as the HID `stop` command and the lease expiry; prints its own report line.
    virtual const char* stop() = 0;
    // Passive D+/D- edge stream (k2/fastcharge/dpsniff.hpp): 0 stop, 1 stream, 2 synthetic source at `rate` edges/s (no pins).
    virtual const char* sniff(int mode, std::uint32_t rate) = 0;
    // PD black box stream (k2/core/trace_stream.hpp): 0 stop, 1 stream from now, 2 stream from the oldest ring record.
    virtual const char* trace(int mode) { (void)mode; return K2_P("trace not available"); }
    // Inline VOOC monitor (k2/fastcharge/dpsniff.hpp, passive): 0 off, 1 on (RAM switch), 2 keep; prints the summary itself.
    virtual const char* vooc_monitor(int mode) { (void)mode; return K2_P("vooc monitor not available"); }
    // Multiplexed live debug stream (k2/core/dbg_stream.hpp): `mask` 0 stops it, else the kinds to send as bits (1 log, 2 trace,
    // 4 power, 8 run); `power_hz` 0 = default; `history` starts from what the rings still hold instead of from now.
    virtual const char* stream(unsigned mask, unsigned power_hz, bool history) {
        (void)mask; (void)power_hz; (void)history;
        return K2_P("stream not available");
    }
    // Protocol lab command (k2/core/lab.hpp), already parsed and confirm-checked; prints its own result lines.
    virtual const char* lab(const lab::Cmd&) { return K2_P("lab not available"); }
    // Device twin command (k2/twin), already parsed and confirm-checked; prints its own result lines.
    virtual const char* twin(const TwinCmd&) { return K2_P("twin not available"); }
    // Black Box diagnosis (k2/pd/diag_live.hpp, read-only): prints the verdict, the findings and the healthy lines itself.
    virtual const char* diag() { return K2_P("diag not available"); }
    // Memory readout (k2/core/memstat.hpp, read-only, cached figures): prints one "label value" line per row itself.
    virtual const char* memory() { return K2_P("memory not available"); }
    // Math/FPU/architecture selftest and cycle benchmark (k2/core/math_selftest.hpp).
    virtual const char* selftest() { return K2_P("selftest not available"); }
    // D+/D- are locked (the guarded SuperVOOC trigger, k2/fastcharge/svooc_trig.hpp, drives D-): the reason, else nullptr.
    // While locked the parser refuses every command that drives or claims D+/D- or the sniffer (dp, dm, fc trigger,
    // fc vooc on|off, sniff, the lab commands of lab::drives_lines) before the backend sees it; stop and fc reset still pass.
    virtual const char* lines_locked() { return nullptr; }
    // `top`: one live line (V, A, W, CC1/CC2, fast-charge and PD words) written without CR/LF.
    virtual void top_line() {}
    // A stream, trace or sniff still sends frames: a streaming program ends when this goes false.
    virtual bool streaming() { return false; }

protected:
    ~Backend() = default;
};

struct Impl;

class Shell {
public:
    explicit Shell(Backend& b) : b_(b) {}

    // One received byte. Raw mode: edits the line (backspace), runs it on CR or LF, a CR LF pair is one end. Echo mode:
    // the line editor (cursor keys, history, Tab, Ctrl-C), or Ctrl-C only while a program runs.
    void feed(char c);
    // Run one complete line.
    void execute(std::string_view line);
    // A session opened (DTR): echo mode, the greeting and the prompt.
    void open();
    // The session ended: any program is dropped without output (the glue's session end stops the engines).
    void close();
    // Programs and the deferred prompt redraw; call while active().
    void poll(std::uint32_t now_ms);
    bool active() const { return prog_ != 0 || dirty_; }
    // The prompt and the typed line are on screen and the shell is not writing: foreign text must erase the line
    // first (CR ESC[K) and call redraw_later().
    bool prompt_visible() const { return echo_ && !in_ && prog_ == 0 && !dirty_; }   // erased once until the redraw
    void redraw_later() { dirty_ = true; }

private:
    friend struct Impl;
    void feed_raw(char c);
    void key(char c);
    void key_final(char c, unsigned n);
    void enter();
    void insert(std::string_view s);
    void erase(std::size_t from, std::size_t to);
    void move_to(std::size_t p);
    void refresh();
    void prompt();
    void history_add(std::string_view s);
    bool history_get(unsigned k, std::string_view& out) const;
    void history_step(bool up);
    void complete();
    void stop_program();

    Backend& b_;
    std::array<char, kLineMax> buf_;
    std::array<char, kHistBytes> hist_;
    std::uint16_t hist_len_ = 0;
    std::uint8_t hist_pos_ = 0;   // 0 = the typed line, k = k-th newest entry shown
    std::uint8_t len_ = 0;
    std::uint8_t cur_ = 0;
    bool overflow_ = false;
    bool last_cr_ = false;
    std::uint8_t esc_ = 0;   // VT100 key sequence: 0 none, 1 after ESC, 2 CSI, 3 SS3
    std::uint8_t esc_n_ = 0; // CSI numeric parameter
    bool echo_ = false;      // echo mode; open() turns it on, raw until then
    bool in_ = false;        // the shell itself is writing (feed, poll, open)
    bool dirty_ = false;     // foreign text erased the prompt line: redraw it from poll()
    std::uint8_t prog_ = 0;  // foreground program (Impl::Prog)
    bool first_ = false;     // the program's first poll is due
    bool sniff_ = false;     // the streaming program is the D+/D- sniffer
    std::uint8_t period_s_ = 1;
    std::uint32_t next_ms_ = 0;
};

}  // namespace k2::shell
