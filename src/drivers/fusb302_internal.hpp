// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Internal state and helpers shared between fusb302.cpp (hot: the active loop) and fusb302_cold.cpp (cold setup/probes).
#pragma once

#include <array>
#include <cstdint>
#include <new>
#include <span>

#include "k2/drivers/fusb302.hpp"
#include "k2/drivers/i2c_retry.hpp"
#include "k2/pd/caps_log_gate.hpp"
#include "k2/pd/emk_ra.hpp"
#include "k2/pd/emk_attached.hpp"
#include "k2/pd/emk_retry.hpp"
#include "k2/pd/emk_scan.hpp"
#include "k2/pd/fusb_err.hpp"
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_ccscan.hpp"
#include "k2/pd/pd_engine.hpp"
#include "k2/pd/pd_identify.hpp"
#include "k2/pd/pd_interrogate.hpp"
#include "k2/pd/pd_limiter.hpp"
#include "k2/pd/pd_link.hpp"
#include "k2/pd/pd_listen.hpp"
#include "k2/pd/pd_passive.hpp"
#include "k2/pd/pd_phy.hpp"
#include "k2/pd/pd_probe.hpp"
#include "k2/pd/pd_rdseek.hpp"
#include "k2/pd/pd_reread.hpp"
#include "k2/pd/pd_rxstamp.hpp"
#include "k2/pd/pd_scanpace.hpp"
#include "k2/pd/pd_sink.hpp"
#include "k2/pd/pd_vconn.hpp"

namespace k2::fusb302::detail {

namespace phy = pd::phy;
using phy::Reg;
inline constexpr std::uint8_t kAddr = 0x22;   // the chip's I2C address

inline constexpr std::uint8_t kIntHardRst = 1u << 0;
inline constexpr std::uint8_t kIntGcrcSent = 0x01;   // INTERRUPTB: the chip sent a GoodCRC (Auto-CRC)
inline constexpr std::uint8_t kIntTxSent = 1u << 2;
inline constexpr std::uint8_t kIntRetryFail = 1u << 4;
inline constexpr std::uint8_t kRxEmpty = 1u << 5;
inline constexpr std::uint8_t kActivity = 1u << 6;   // STATUS0: a message is on CC
inline constexpr std::uint8_t kCrcChk = 1u << 4;   // STATUS0: the last packet's CRC was good (cleared when the next packet's SOP starts)
inline constexpr std::uint32_t kRxWaitMs = 4;      // a frame whose CRC_CHK stays clear this long is read anyway (a bad one, dropped by its CRC)
inline constexpr std::uint8_t kComp = 1u << 5;
inline constexpr std::uint32_t kCcOpenSlackMs = 500;   // a detach gap's own expiry sits this far past the caller's gap, so the caller's end comes first
inline constexpr unsigned kBootNotes = 24;
inline constexpr std::uint32_t kBootNoteSpanMs = 3000;
inline constexpr std::array<std::uint16_t, kBootReadbacks> kReadbackAtMs = {50, 600, 3000};
inline constexpr std::uint32_t kRereadLingerMs = 30000;

inline constexpr std::uint32_t kCcRecheckMinMs = 40;
std::uint8_t cc_mask();
void set_cc_mask(std::uint8_t m);
void set_boot_pin(std::uint8_t pin);

pd::RdSeek& rdseek();
pd::Sink& sink();
pd::Identify& ident();
pd::Probe& probe();
pd::Reread& reread();
pd::Interrogate& iq();
#if K2_PDLIMIT
pd::Limiter& lim();
#endif
bool ident_running();
bool probe_running();
bool reread_running();
bool iq_running();

// The lab listen attach (fusb302_cold.cpp): the poll tick that ends the window, and the hook the other Rd owners call.
void listen_tick();
void listen_lost();

void boot_note(std::uint8_t kind, std::uint8_t val);
// The cable-alone retry (fusb302_cold.cpp): its pass from service(), and the end it takes when anyone else touches the chip.
void retry_service();
void rescan_run(bool wait);
[[gnu::noinline]] void retry_preempt(const void* by);
bool wr(Reg r, std::uint8_t v);
bool rd(Reg r, std::uint8_t& v);
bool rd_int(std::uint8_t& v);
bool rd_ia(std::uint8_t& v);
bool rd_st1(std::uint8_t& v);
bool vconn_switch_on();
void vconn_trip(pd::VconnFault f);
void bus_check();
void bus_nack_recover();
void bus_fast_again();   // the slow timing a NACK recovery chose has read clean for long enough
bool fifo_read(std::span<std::uint8_t> out);
// The first frame of the RX FIFO. Wait: still arriving (CRC_CHK clear), left in place; Bad: dropped (token or CRC) and the FIFO flushed.
enum class Rx : std::uint8_t { Empty, Wait, Fail, Bad, Ok };
Rx rx_take(std::array<std::uint8_t, 3>& pre, std::array<std::uint8_t, 36>& body);
bool fifo_write_tx(std::uint16_t header, std::span<const std::uint8_t> objs, std::span<const std::uint8_t> stream);
void flush_fifos();
void clear_irqs();
void cc_switches(bool vconn, std::uint8_t mask = 3);
void pc13_write(bool high);   // PC13 (Ra / VCONN) with the detach gap's override
// A detach gap: the CC path (PC13, PC14, PC15) is open for `ms` at most, nothing closes it, no scan runs. false = refused (a pinned or
// self-powered Rd, a load inline, a loop host: the caller keeps its Rd-only behaviour). cc_open_close gives it back (idempotent): Ra on the
// connector first, then the chip's switches; the Rd is the caller's write after it.
bool cc_open_begin(std::uint32_t ms);
void cc_open_close(bool expired);
// The cable reading across the K2's own re-attaches (pd::EmarkKeep, g_st.emark_keep): a reading, the K2's own Rd-off, a session's end
// and start. Each logs a keep or a drop once.
void emark_keep_take(const pd::CableLimits& c, bool attached);
void emark_keep_k2_off();
void emark_keep_detach();
void emark_keep_attach(bool seek_move);
pd::Sop sop_from_token(std::uint8_t token);
std::uint8_t ctl1();
void write_sw1();
void flush_rx();
void configure_passive();
void apply_rd();
std::uint8_t idle_rd();
bool inline_now();
bool downstream_now();
bool far_sink_heard();   // far_sink_seen(), or another sink's GoodCRC to the source's list (State::far_ack)
void rebase_far_sink();
void apply_cc_choice(const pd::CcChoice& c, bool pinned, std::uint8_t rd_both, bool seek_move = false);
unsigned cc_scan_step();
void detect_cc_orientation();
void cc_window_recheck();
void ra_wire_poll();   // ra-on-the-cable-cc, the CC2 orientation (cold; sink_cc() calls it only with the Ra mode on)
void log_pdo(int n, const pd::Pdo& p);
void log_epr_info(pd::EprInfo s);
void log_ext(unsigned type);
void log_source_msg(std::uint16_t header, std::span<const std::uint8_t> payload);   // Source_Info, Alert
void log_asks(unsigned asked);   // the attach questions of a finished probe / re-read that brought nothing
void alert_policy();             // whether an Alert's Get_Status may go now (pd::Sink::set_alert_ask)
void log_vdm(std::uint16_t header, std::span<const std::uint8_t> payload);
void log_cable(const pd::Emarker& e);
void log_trigger(const pd::Choice& c, pd::Err e);
void log_boot_notes();
void iq_report();
#if K2_PDLIMIT
void lim_report();
#endif
pd::RereadLink reread_link();
void reread_housekeeping(std::uint32_t now);
void ident_wait_refuse();
void ident_result_gate(std::uint32_t now);
void ident_service(std::uint32_t now);
void handle_frame_entry(pd::Sop sop, std::uint16_t header, std::span<const std::uint8_t> payload, bool wire);
bool transmit_msg(const pd::TxMsg& m);
bool set_rd_for_run(bool on, bool keep_scan);
// True (and logged) while `pd detach` holds the port: a lone read may not present the Rd or drive the CC lines.
[[gnu::noinline]] bool cmd_detach_refuses();
// The run or `pd attach` that ends `pd detach`: the path back, then the line that shows the source's Rp (else the one held before).
void cmd_detach_end();
// poll(), while `pd detach` holds: the path is closed for listening behind a far sink, and open again once it has left.
[[gnu::noinline]] void cmd_detach_listen();
bool cc_net_mv(std::uint16_t& cc1, std::uint16_t& cc2);
void vconn_mark();
void vconn_force_off(pd::VconnWhy why);
void trace_sink();
void reset_contract_linger();
void detach_reset(std::uint8_t status0);
bool idle_owner_free();
pd::Err request_inner(const pd::Choice& c, bool over_load);
pd::Err answer_prepared(std::uint32_t now);   // the prepare's caps are in: the offer by what it is, not by where it was

// A frame transmit() read out of the RX FIFO while looking for its GoodCRC that was not that GoodCRC. service() delivers
// it before it reads the FIFO again, so the order holds; flush_rx() drops it with the FIFO.
struct HeldRx {
    bool valid = false;
    std::array<std::uint8_t, 3> pre{};    // token, PD header
    std::array<std::uint8_t, 36> body{};  // data objects + 4 CRC bytes
};

// A millivolt level whose "unknown" (-1) is the all-zero pattern: stored inverted, so State stays zero-initialised (.bss).
class UnknownMv {
public:
    constexpr std::int32_t get() const { return ~inv_; }
    constexpr void set(std::int32_t mv) { inv_ = ~mv; }

private:
    std::int32_t inv_ = 0;
};

// The scan's snapshot of the chip before VCONN goes up; the restore writes it back.
struct ScanPre {
    std::uint8_t power = 0, sw0 = 0, sw1 = 0;
};

// The cable-alone read retry between its passes (k2/pd/emk_retry.hpp); its lock is State::retry_lock.
struct EmkRetry {
    emk_retry::Phase phase{};
    emk_retry::Cursor cur{};
    ScanPre pre{};
    bool tx_was_allowed = false;
    bool pb15 = false;
    bool tx_seen = false;
    bool acked = false;
    std::uint8_t id = 0;            // MessageID of the next query: a repeat with the same id reads as a retransmission
    std::uint16_t tries = 0;
    std::uint32_t t = 0;            // the phase's start
    std::uint32_t poll_t = 0;
    std::uint32_t visit_t = 0;      // the orientation's VCONN went up
    std::uint32_t owner_t = 0;      // the owner's last cable_retry_poll()
    std::uint32_t acks0 = 0;
    // The stepped one-shot scan (k2/pd/emk_scan.hpp) and the attached miss's CC cycle hold the same lock: `owner` says whose.
    enum class Owner : std::uint8_t { Retry, Scan, Gap, Probe, Rescan } owner{};
    emk_scan::Phase sphase{};
    emk_scan::Cursor scur{};
    emk_attached::Plan plan{};
    bool full = false;              // the cable session (SVIDs, modes) follows an answer
    bool found = false;
    bool sniffed = false;           // a wake-sniff heard the source's own SOP' exchange: no session
    std::uint8_t rp_cc = 0;         // the wake-sniff's line
    bool rp_seen = false;
    std::uint8_t fallback = 0;      // the fallback row a re-ask may supersede (log)
    std::uint16_t gap_ms = 0;       // the CC cycle's length
    bool wait = false;              // a stepped read another chip user took: restarts once the link is quiet (lock Off meanwhile)
    std::uint8_t restarts = 0;
    std::uint8_t op = 0;            // the rescan's place in pd::rescan_plan
    emk_scan::Cut cut{};
    std::uint32_t wait_t = 0, taker = 0;   // when it was taken, and by whom (return address)
    // The found cable's session in steps (phases SessFlush / SessWait): the full read's cursor and the request in flight.
    cable_full::Cursor fcur{};
    std::uint16_t xhdr = 0;
    bool xsent = false, xfailed = false, sess_done = false;
    // The stepped pull-down probe (owner Probe, k2/pd/ra_probe.hpp): its result, the phase and sample in progress, the phase's
    // start and the last VBUS monitor look (micros), and whether the alone miss's verdict lands at its end.
    // Raw storage: Result's non-zero defaults would move the whole constinit State to .data (placement-constructed at the start).
    alignas(raprobe::Result) std::uint8_t res_raw[sizeof(raprobe::Result)]{};
    raprobe::Result& res() { return *std::launder(reinterpret_cast<raprobe::Result*>(res_raw)); }
    VbusFn vbus = nullptr;
    std::uint8_t pphase = 0, psample = 0;   // pphase raprobe::kPhases: the presence pulse's tail (nothing driven)
    bool settling = false, verdict = false, tail = false;
    std::uint32_t p_t0 = 0, p_checked = 0;
};

// The file-scope state of fusb302.cpp / fusb302_cold.cpp in one object: each function reaches every member from one
// literal-pool base instead of one pool word per global. Every member is zero-initialised and g_st is constinit, so it
// stays in .bss with no constructor (one non-zero initialiser moves the whole object to .data).
// Order by use: a load or store is 2 bytes instead of 4 for a byte below offset 32, a half-word below 64 and a word below
// 128, so the members the code names most come first.
inline constexpr std::uint8_t kHoldSrNack = 1, kHoldGscNack = 2, kHoldOther = 4;   // State::hold_tx: Soft_Reset / Get_Source_Cap with no GoodCRC, anything else
struct State {
    std::uint8_t active_cc{};
    std::uint8_t pin_rd = 0;
    bool is_inline = false;
    bool ra = false;
    emk_retry::Lock retry_lock{};   // the cable-alone read retry owns the chip (read by wr/rd: near offset 0)
    emk_attached::ReadInfo read_info{};
    bool rd_start = false;
    bool run_owner = false;
    bool cmd_detached = false;   // `pd detach`: the path stays open (no expiry, no close) until a run or `pd attach` takes the Rd
    bool legacy_only = false;
    std::uint8_t cc_mask_x = 0;   // stored XOR 3 so .bss zero means PC14|PC15 closed outside VCONN scans
    bool reread_owns_rd = false;
    bool reread_made_contract = false;
    bool vconn_applied = false;
    pd::VconnFault vconn_fault = pd::VconnFault::None;   // the last VCONN trip since the reader cleared it (a cable read clears it as it starts)
    bool ident_owns_rd = false;
    bool ident_wait = false;
    std::uint8_t force_cc = 0;
    bool tx_allowed = false;
    bool cable_read = false;
    bool crc_on = false;
    bool new_source = false;
    bool cc_open = false;
    bool rd_op = false;
    bool rd_inherited = false;
    bool pd_traffic = false;
    bool ra_run = false;
    bool ra_port = false;       // that Ra is the port's cable (ra_port_own)
    raclass::PullDown pull_down{};
    bool caps_acked = false;
    pd::EmarkKeep emark_keep{};   // the last reading, kept across the K2's own re-attaches (physical_cable reads it in the gap)
    pd::CapsSession session{};
    std::uint32_t caps_count = 0;
    UnknownMv vbus_mv{}, cc_sink_mv{};   // the latest VBUS and the CC line closest to 1.5 V (sink_vbus / sink_cc); -1 = unknown
    SopPrimeHook sop_prime_hook = nullptr;
    std::uint32_t last_rx_ms{};
    std::uint32_t fresh_rx_ms{};   // pd_fresh_ms()
    std::uint32_t attach_at_ms = 0;
    std::uint32_t ident_session = 0;
    EmkRetry retry{};
    std::uint8_t device_id{};
    std::uint8_t float_cc{};   // detect_cc_orientation(): lines (bit0 CC1, bit1 CC2) high with no Rd and empty under our Rd probe
    std::uint8_t float_n{};    // scans in a row that read float_cc so: a floating net does every time, a toggling port does not
    // A run with no line known keeps our Rd on one line (idle_rd), never both: run_line (2 = CC2, else CC1) is the last attach's or
    // the scan's choice, run_line_ms since when, run_line_sig moved there by an open Rp; scan_high: lines the scan read at VCONN level.
    std::uint8_t run_line{}, scan_high{};
    bool run_line_sig{};
    // INTERRUPTA clears on read, and clear_irqs() / transmit() read it for other reasons. A Hard Reset from the source that
    // they happen to catch is kept here for service() (Baseus 140W, Black Box 2026-11-04: it fell in the read after the caps,
    // was lost, and the Request that followed went out on a link the source had already torn down).
    bool hr_latched = false;
    bool pd_seen_attach = false;
    bool src_seen_attach = false;   // ... a message of a source (its own, or to the cable plug)
    bool inline_load = false;       // the far sink draws now (set_inline)
    volatile bool irq = false;
    std::uint8_t bc_max = 0;
    bool lab_pin = false;
    bool start_requested = false;
    bool wake_attach = false;
    raguard::WaitKind wait_kind = raguard::WaitKind::Unknown;
    // The unattached scan between two of its steps (cc_scan_step): 0 = none in flight, the ms it waits and since when (the
    // low half of millis()), the STATUS0 held over the MDAC settle and the lines found floating so far.
    std::uint8_t scan_step{}, scan_wait{}, scan_status0{}, scan_floating{};
    bool ident_alone = false;
    bool ident_was_running = false;
    bool ident_result_valid = false;
    bool ident_alone_hold = false;
    bool crc_wanted = false;
    bool attach_sniff_done = false;
    bool attach_sniff_forced = false;
    bool hr_sniff = false;
    bool sniff_hold = false;           // an attach sniff held Auto-CRC off on the last tick
    bool rx_pre_ack = false;           // whole frames sat in the RX FIFO when the sniff turned Auto-CRC on: none got our GoodCRC
    bool reset_out = false;            // our Soft_Reset got its GoodCRC and that has not been read: what is read before it is void
    bool gcrc_sent = false;            // the chip sent a GoodCRC (I_GCRCSENT) since the sniff turned Auto-CRC on
    bool cable_this_attach = false;
    std::uint8_t boot_pin_rd = 0;
    bool hr_tool_armed = false;
    bool handed_back = false;          // the hand-back's reset went out: downstream until a real detach (handback_silence)
    std::uint32_t handed_at = 0;
    bool scanned_valid = false;
    bool physical_valid = false;   // physical_cable holds a wire ACK of physical_session (else that session reads as unknown)
    bool probe_log_pending{};
    bool reread_log_pending{};
    bool reread_wire = false;   // the run in flight is the survey's wire run on a contract it did not make
    bool reread_auto = false;   // that wire run is the attach's auto read, not a Refresh's (`pd detach` ends it)
    std::uint16_t scan_at{};
    bool pin_moved = false;
    std::uint32_t other_try_until{};   // try_other_line_once(): the window is open until then (0 = no try left)
    std::uint32_t run_line_ms{};
    bool run_left_contract = false;   // pd::run_left_hold: the 5 V contract on the link is a finished run's leftover
    bool vconn_give = false;
    bool vconn_tripped = false;           // a trip the VCONN_Swap role has not acted on yet
    emkra::Refuse ra_refused = emkra::Refuse::None;
    bool cable_asked = false;   // SOP' from the source reached the armed identity on this attach
    std::uint8_t wire = 0;   // ra-on-the-cable-cc: the one-wire cable's CC line found under this arming (fusb302::ra_one_wire)
    std::uint8_t msg_id{};             // bits 2:0 the next id; bit 3: the last send failed (transmit())
    std::uint16_t failed_header{};     // that send's header
    bool getcap_force = false;
    bool getcap_armed = false;
    std::uint8_t initial_pin_rd = 0;
    bool ra_early = false;
#if K2_PDLIMIT
    bool lim_inited = false;
    bool lim_on = false;   // the PD limiter is armed, has a stop to report or its list is still the sink's: the hot paths feed it then
#endif
    std::uint8_t cmd_line = 0;   // the CC line when `pd detach` came (cmd_detached): where the Rd goes back if no Rp shows
    bool mark_read = false;
    std::uint8_t far_caps = 0;   // the last SOP frame heard was a source's list: its MessageID + 1 (0 = something else, or a send of ours since)
    bool far_ack = false;        // that list got a GoodCRC from a sink that is not the K2, on this attach (far_sink_heard)
    pd::IqPhase iq_phase{};
    pd::IqStep iq_step{};
    bool iq_inited = false;
    bool seek_passive = false;
    std::uint8_t sw0 = 0;          // the last SWITCHES0 written: whether the K2 itself pulls a CC line down (PDWN1/PDWN2)
    bool down_prev = false;
    std::uint8_t status0_x = 0;   // poll(): the last STATUS0 sent to the black box, stored XOR 0xFF (starts as "none")
    bool rdseek_inited = false, sink_inited = false, ident_inited = false, probe_inited = false, reread_inited = false;
#if K2_HOST_REPORT
    LoopHost* lh = nullptr;   // the loop probe's Host report: the host port the K2 interrogates
    bool lh_dfp = false;
    bool lh_idle = false;
#else
    static constexpr LoopHost* lh = nullptr;
    static constexpr bool lh_dfp = false;
#endif
    bool vconn_log_pending = false;
    bool rx_nonempty = false;
    bool sw1_dfp = false;           // the role last written to SWITCHES1
    // Set by every transmit(): the last TX ended without TXSENT or RETRYFAIL and no GoodCRC of ours turned up in the RX FIFO
    // either. That is ambiguous, the message may have been delivered, so a caller that waits for an answer anyway (the
    // re-read) treats it as sent.
    bool tx_timed_out = false;
    bool tx_nack = false;           // the last TX ended in RETRYFAIL: it went out and nobody acknowledged it (no timeout, no collision)
    std::uint8_t hold_tx = 0;       // what the sink sent since unit_hold(): kHoldSrNack, kHoldGscNack, kHoldOther
    bool boot_notes_logged = false;        // poll(): the boot notes went to the log once the 3 s readback closed them
    bool rx_wait_on = false;        // rx_take(): a frame with CRC_CHK still clear is waiting, since rx_wait_ms
    std::uint8_t scan_id = 0;
    std::uint8_t ident_num_svids = 0;       // MessageID of the next e-marker re-ask; the cable session continues after it
    bool cable_open = false;
#if K2_PDLIMIT
    // PD limiter state the log has caught up with ([LIM] lines are written when the status moves).
    pd::LimState lim_logged = pd::LimState::Off;
    std::uint8_t lim_logged_inj = 0, lim_logged_ref = 0;
#endif
    std::uint8_t cable_id = 0, cable_id2 = 0;   // MessageID counters, one per cable plug (SOP', SOP'')
    bool drp_seen = false;          // the port toggled as a dual-role one since it was last empty or a steady Rp (set_wait_kind)
    bool listen_wiring = false;     // listen_start's own unit_detach / unit_attach calls are not "another owner"
    std::uint8_t iq_closed = 0;
    bool ident_gone_timing = false;
    std::uint16_t mark_raw = 0;
    std::uint16_t rx_crc_bad = 0, rx_aged = 0;
    UnknownMv cc1_mv{}, cc2_mv{};        // latest ADC net levels from sink_cc(); -1 = unknown
    std::uint32_t attach_ms = 0;
    std::uint32_t req_period_ms = 0;
    std::uint32_t ident_wait_at = 0, ident_ready_at = 0;
    std::uint32_t physical_session = 0;
    VbusFn vbus_source = nullptr;
    std::uint32_t reread_release_at = 0;
    std::uint32_t getcap_at{};
    unsigned boot_note_n = 0, boot_note_lost = 0;
    unsigned readback_n = 0;
    std::uint32_t cc_open_until = 0;
    std::uint32_t cmd_detached_at = 0;
    emkra::UnderRa under_ra{};
    std::uint32_t requests_base = 0;
    std::uint32_t req_seen = 0;       // contract.requests at the last Request handled
    std::uint32_t req_last_ms = 0;    // when that Request was decoded (0 = none this attach)
    unsigned scan_sample_n = 0;
    std::uint32_t cc_recheck_at = 0;   // rate limit of the Rd-window re-check (kCcRecheckMinMs)
    std::uint32_t scan_sig_x = 0;   // detect_cc_orientation(): the last logged scan signature, stored inverted (starts as "none")
    std::uint32_t drp_ms = 0;       // set_wait_kind: the last dual-role verdict (0 = none yet), so one port is named once
    std::uint32_t tx_start_us = 0;  // micros() right after the last transmit() wrote TX_START (the Request latency's start)
    std::uint32_t vconn_on_ms = 0;  // when VCONN went on; the settled reading is logged ~5 ms later
    std::uint32_t ident_blocked_log_ms = 0;   // active_tick(): the last "[ID] blocked" line (one a second)
#if K2_PDLIMIT
    std::uint32_t lim_logged_rdo = 0;
#endif
    std::uint32_t rx_wait_ms = 0;
    std::uint32_t last_rx_poll_ms = 0;
    std::uint32_t ident_gone_since = 0;
    std::uint32_t sink_traced{};   // trace_sink(): packed last sink state sent to the black box (bit 31 set; 0 = untraced)
    pd::DetachTracker detach{};
    pd::LineFallback linefb{};
    pd::CutHold cut{};   // pattern vbus-cut-rp-stays: the re-attach after a VBUS cut keeps the line
    pd::RxHunt rxhunt{};
    pd::IdleWake idle_wake{};
    pd::RdHold rd_hold{};
    pd::AutoCrcGate crc{};
    pd::AutoCrcGate rd_gate{};
    pd::Listen listen{};
    pd::Choice prep_choice{};
    std::uint32_t prep_raw{};   // its offer, looked up in the caps the prepare brings
    pd::TriggerPrep prep{};
    // Explicit zeros: CableLimits{} is 20 V / 3 A and would move State to .data. Neither is read before it is written:
    // physical_cable behind physical_valid, scanned_cable behind scanned_valid.
    pd::CableLimits physical_cable{0, 0, false};
    pd::CableLimits scanned_cable{0, 0, false};
    emk_variant::Answered answered{};
    pd::Vconn vconn{};
    pd::fusberr::Tracker err{};
    pd::ScanPace scan_pace{};           // when the unattached CC scan runs (pd_scanpace.hpp)
    pd::ContractLinger contract_linger{};   // a contract nobody holds times out after kSinkIdleLingerMs
    pd::InUse in_use{};                     // a page's PD stage on the contract (sink_in_use): engaged while fresh
    pd::RxStamp rxstamp{};          // the INT_N ISR's microsecond timestamp: the arrival time of the frame service() reads next
    pd::CapsLogGate caps_log{};     // keeps a repeating source's caps from flooding the K2LOG ring
    i2c::retry::NackGuard bus_guard{};
    pd::Engine engine{};
    cable_full::Full cable_full{};
    std::array<BootNote, kBootNotes> boot_notes{};
    std::array<BootNote, kBootReadbacks> readbacks{};
    std::array<pd::CcSample, 6> scan_samples{};   // the last attach scan's comparator samples, for the Rd-window re-check
    HeldRx rx_held{};
    HeldRx caps_late{};                // the last caps dropped as un-GoodCRC'd, until the chip shows it did send one (caps_late_ms)
    std::uint32_t caps_late_ms = 0;    // the last list that got no GoodCRC from us: its resend may still come
    pd::Identity ident_identity{};
    pd::ExtInfo ident_ext{};
    std::array<std::uint16_t, pd::kMaxSvids> ident_svids{};
    // The pure transmit-side state machines, placement-constructed on first use (their constructors must not run at boot);
    // last in State, the largest (the sink) at the very end: only their addresses are taken, and each start stays below 4 KB.
    // The Rd seek (k2/pd/pd_rdseek.hpp): the line was picked by a scan that had no Rd on any line, so our later Rd on it may be on the
    // wrong one. `seek_passive` marks such an attach; a move to the other line keeps it, a fresh attach (scan, window re-check) decides again.
    alignas(pd::RdSeek) std::uint8_t rdseek_raw[sizeof(pd::RdSeek)]{};
    alignas(pd::Identify) std::uint8_t ident_raw[sizeof(pd::Identify)]{};
    alignas(pd::Reread) std::uint8_t reread_raw[sizeof(pd::Reread)]{};   // source-cap re-read (after-contract conversation); never retries, ends within kRereadTotalMs
    alignas(pd::Probe) std::uint8_t probe_raw[sizeof(pd::Probe)]{};   // report-card source probe: never retries, ends within kProbeTotalMs
    alignas(pd::Interrogate) std::uint8_t iq_raw[sizeof(pd::Interrogate)]{};  // inline interrogation: an inline transmitter, ends within pd::kIqTotalMs plus its resets
    alignas(pd::Sink) std::uint8_t sink_raw[sizeof(pd::Sink)]{};   // this file only sends their messages
};
// Code size only: an offset past 12 bits costs an extra instruction. The OPPO lab probe build, whose Sink is larger, is let off.
static_assert(K2_OPPO_PROBE || sizeof(State) - sizeof(State::sink_raw) < 4096, "every State member must start in reach of a 12-bit offset");
extern State g_st;

}  // namespace k2::fusb302::detail
