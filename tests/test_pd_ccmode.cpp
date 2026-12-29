// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
#include "k2/pd/pd_ccmode.hpp"
#include "k2/pd/pd_passive.hpp"
#include <cstdio>
using namespace k2::pd;
static int g_n = 0, g_bad = 0;
#define CHECK(c) do { g_n++; if (!(c)) { g_bad++; std::printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)

static void start_vbus_wait_is_ready_on_arrival_and_times_out() {
    // VBUS wait: ready on arrival, timeout after kStartVbusWaitMs, sticky
    VbusWait w;
    CHECK(w.state() == VbusWait::State::Idle && w.update(0, 0) == VbusWait::State::Idle);
    w.begin(5000);
    CHECK(w.update(5100, 0) == VbusWait::State::Waiting);
    CHECK(w.update(5400, 5000, false, true) == VbusWait::State::Ready);   // VBUS up and the caps are in
    CHECK(w.update(7000, 0) == VbusWait::State::Ready);
    w.begin(0xFFFFFF00u);   // wraps
    CHECK(w.update(0xFFFFFF00u + kStartVbusWaitMs - 1, 0) == VbusWait::State::Waiting);
    CHECK(w.update(0xFFFFFF00u + kStartVbusWaitMs, 0) == VbusWait::State::TimedOut);
    CHECK(w.update(0xFFFFFF00u + kStartVbusWaitMs + 1, 5000) == VbusWait::State::TimedOut);
}

static void start_requests_pdo1_once_without_a_vbus_gate() {
    // the start acts as a sink: ask for PDO 1 once, on the attached line, when the caps arrive
    CHECK(start_request_wanted(true, false, 2, true, false));
    CHECK(!start_request_wanted(false, false, 2, true, false));   // no run start: passive
    CHECK(!start_request_wanted(true, true, 2, true, false));     // a sink inline: never
    CHECK(!start_request_wanted(true, false, 0, true, false));    // no attached line yet
    CHECK(!start_request_wanted(true, false, 2, false, false));   // the sink engine is busy already
    CHECK(!start_request_wanted(true, false, 2, true, true));     // asked once
    // why not, for the black box: inline 1, no CC 2, sink busy 4, already requested 8
    CHECK(start_request_blockers(false, 2, true, false) == 0);
    CHECK(start_request_blockers(true, 2, true, false) == 1);
    CHECK(start_request_blockers(false, 0, true, false) == 2);
    CHECK(start_request_blockers(false, 2, false, false) == 4);
    CHECK(start_request_blockers(false, 2, true, false, true) == 16);   // legacy-only: PD-silent, no Request
    CHECK(!start_request_wanted(true, false, 2, true, false, true));
    CHECK(start_request_blockers(false, 2, true, true) == 8);
    CHECK(start_request_blockers(true, 0, false, true) == 15);
}

static void start_vbus_wait_holds_for_late_caps() {
    // VBUS up is not enough: the charger's Source_Capabilities come after it (C135: ~670 ms after Rd)
    VbusWait w; w.begin(1000);
    CHECK(w.update(1200, 5000) == VbusWait::State::Waiting);                 // up, no caps yet
    CHECK(w.update(1200 + kStartCapsWaitMs - 1, 5000) == VbusWait::State::Waiting);
    CHECK(w.update(1700, 5000, true, true) == VbusWait::State::Ready);       // caps arrived: go
    VbusWait q; q.begin(1000);
    CHECK(q.update(1200, 5000) == VbusWait::State::Waiting);
    CHECK(q.update(1200 + kStartCapsWaitMs, 5000) == VbusWait::State::Ready);  // a non-PD source: 2 s of silence after VBUS up
    VbusWait r; r.begin(1000);
    CHECK(r.update(1200, 0) == VbusWait::State::Waiting);
    CHECK(r.update(3500, 5000) == VbusWait::State::Waiting);                 // the 2 s count from VBUS up, not from begin
    CHECK(r.update(3500 + kStartCapsWaitMs - 1, 5000) == VbusWait::State::Waiting);
    CHECK(r.update(3500 + kStartCapsWaitMs, 5000) == VbusWait::State::Ready);
    VbusWait c; c.begin(1000);
    CHECK(c.update(1100, 0, true, true) == VbusWait::State::Waiting);        // caps with VBUS still down: keep waiting
    CHECK(c.update(1200, 5000, true, true) == VbusWait::State::Ready);
    VbusWait t; t.begin(1000);
    CHECK(t.update(5900, 0) == VbusWait::State::Waiting);
    CHECK(t.update(5950, 5000) == VbusWait::State::Waiting);                 // up just before the old timeout: not TimedOut
    CHECK(t.update(6100, 5000) == VbusWait::State::Waiting);
    CHECK(t.update(5950 + kStartCapsWaitMs, 5000) == VbusWait::State::Ready);
}

static void start_vbus_wait_holds_while_the_start_request_is_in_flight() {
    // the start's own Request (PDO 1) is still in flight when the caps are in: wait for it, so nobody else touches the sink
    // meanwhile (hardware 2026-11-04, UGREEN X865: the wait ended 5 ms after TXSENT, the preview refused, rd_for_run(false)
    // released the sink and a second Request raced the pending Accept)
    VbusWait w; w.begin(1000);
    CHECK(w.update(1300, 5000, true, true, true) == VbusWait::State::Waiting);   // caps in, Request pending
    CHECK(w.update(1300 + kStartContractWaitMs - 1, 5000, true, true, true) == VbusWait::State::Waiting);
    CHECK(w.update(1300 + 150, 5000, true, true, false) == VbusWait::State::Ready);   // contract settled: go
    VbusWait b; b.begin(1000);
    CHECK(b.update(1300, 5000, true, true, true) == VbusWait::State::Waiting);
    CHECK(b.update(1300 + kStartContractWaitMs, 5000, true, true, true) == VbusWait::State::Ready);   // bounded: never hangs the START
    VbusWait q; q.begin(1000);
    CHECK(q.update(1300, 5000, true, true, false) == VbusWait::State::Ready);   // no Request pending: as before
    VbusWait n; n.begin(1000);
    CHECK(n.update(1200, 5000, false, false, true) == VbusWait::State::Waiting);   // no caps yet: the 2 s rule alone decides
    CHECK(n.update(1200 + kStartCapsWaitMs, 5000, false, false, true) == VbusWait::State::Ready);
}

static void start_wait_services_the_pd_engine_at_the_loop_pace() {
    // the START wait services the PD engine at the main loop's pace (Baseus 140W, 2026-11-04: a 56 ms cadence missed
    // its ~30 ms SenderResponseTimer and the source sent a Hard Reset); the VBUS read is paced separately
    CHECK(kStartWaitStepMs <= 2);
    CHECK(!start_wait_slow_due(1000, 1000) && !start_wait_slow_due(1000 + kStartWaitSlowMs - 1, 1000) && start_wait_slow_due(1000 + kStartWaitSlowMs, 1000));
    CHECK(!start_wait_vbus_due(1000, 1000, 0) && !start_wait_vbus_due(1000 + kStartWaitSlowMs - 1, 1000, 0));
    CHECK(start_wait_vbus_due(1000 + kStartWaitSlowMs, 1000, 0) && start_wait_vbus_due(1000 + 500, 1000, 4499));
    CHECK(!start_wait_vbus_due(1000 + 500, 1000, 4500) && !start_wait_vbus_due(1000 + 500, 1000, 20000));   // up: no more reads in the way
    CHECK(start_wait_vbus_due(10, 0xFFFFFFF0u, -1));   // the millisecond clock wraps
}

static void acked_caps_get_pdo1_unless_the_answer_is_owned() {
    // Source_Capabilities that went by with Auto-CRC on were GoodCRC'd by the chip, which starts the source's
    // SenderResponseTimer (24-30 ms). Only a Request stops it; silence ends in a Hard Reset (OnePlus 120W, 2026-11-06: the
    // pd-reread's first caps were acked, no Request, Hard Reset 27 ms later). Whatever turned Auto-CRC on, the K2
    // Requests PDO 1 itself, unless the answer is already somebody's.
    // blockers: not acked 1, inline 2, no CC 4, legacy-only 8, sink busy 16, prepare running 32, requested in this frame 64
    CHECK(acked_caps_blockers(true, false, 2, false, true, false, false) == 0);
    CHECK(acked_caps_need_request(true, false, 2, false, true, false, false));
    CHECK(acked_caps_blockers(false, false, 2, false, true, false, false) == 1);   // not acked: the source heard nothing, no timer
    CHECK(acked_caps_blockers(true, true, 2, false, true, false, false) == 2);     // a real sink downstream owns the answer
    CHECK(acked_caps_blockers(true, false, 0, false, true, false, false) == 4);
    CHECK(acked_caps_blockers(true, false, 2, true, true, false, false) == 8);     // legacy-only: PD-silent, never a Request
    CHECK(acked_caps_blockers(true, false, 2, false, false, false, false) == 16);  // a negotiation is running already
    CHECK(acked_caps_blockers(true, false, 2, false, true, true, false) == 32);    // the prepare re-announces, then Requests
    CHECK(acked_caps_blockers(true, false, 2, false, true, false, true) == 64);    // the start / resume branch just asked
    CHECK(!acked_caps_need_request(true, false, 2, false, true, false, true));
    CHECK(acked_caps_blockers(true, true, 0, true, false, true, true) == 126);
}

static void self_hold_only_on_a_pinned_boot() {
    // self-hold: a pinned-Rd K2 (key mode or inherited pin) takes a plain 5 V contract as soon as caps arrive, so the
    // source's caps retries are GoodCRC'd and it never gives up the attach (OnePlus 120W, 2026-11-06). Never plain boot
    // (HID-powered), never inline, never in the PD-silent legacy session.
    CHECK(self_hold_wanted(1, false, false) && self_hold_wanted(2, false, false));
    CHECK(!self_hold_wanted(0, false, false));    // plain boot: unchanged
    CHECK(!self_hold_wanted(2, true, false));     // a sink downstream owns the answer
    CHECK(!self_hold_wanted(2, false, true));     // legacy-only: PD-silent
    CHECK(!self_hold_wanted(3, false, false));    // a stale pair is no pin (never both lines)
    CHECK(kSelfHoldMa >= 500 && kSelfHoldMa <= 1000);   // modest operating current, the RDO max stays the PDO's
}

static void a_key_pin_is_one_rd_line_never_both() {
    // boot modes: one Rd pinned, off while a sink is downstream. Never both lines: Rd/Rd is the Debug Accessory signature and
    // latches a source's Rp off (OnePlus 120W brick, 2026-11-06), so a pinned 3 (nothing sets it any more) collapses to one line.
    CHECK(rd_lines(2, false, false, 0) == 2 && rd_lines(1, false, false, 1) == 1 && rd_lines(3, false, false, 2) == 2);
    CHECK(rd_lines(3, false, false, 0) == 2 && rd_lines(3, false, false, 1) == 1);
    CHECK(rd_lines(3, true, false, 1) == 1);
    CHECK(rd_lines(3, false, true, 1) == 0);
    for (std::uint8_t pin = 1; pin <= 3; pin++)
        for (std::uint8_t cc = 0; cc <= 2; cc++)
            for (int op = 0; op <= 1; op++) CHECK(rd_lines(pin, op != 0, false, cc) != 3);
    // a run start on a key mode's pin adds no second Rd (the start presents both lines while no CC is known, the pin is already
    // one): the pair collapses onto the line the pin follows
    CHECK(key_rd_lines(3, 2, 0) == 2 && key_rd_lines(3, 1, 0) == 1 && key_rd_lines(3, 3, 0) == 2);
    CHECK(key_rd_lines(3, 2, 1) == 1 && key_rd_lines(3, 1, 2) == 2);
    CHECK(key_rd_lines(3, 0, 0) == 3 && key_rd_lines(3, 0, 1) == 3);   // plain boot: the run start's own rule, untouched
    CHECK(key_rd_lines(1, 2, 0) == 1 && key_rd_lines(2, 1, 0) == 2 && key_rd_lines(0, 2, 0) == 0);
}

static void start_scan_only_on_a_dead_line() {
    // the START e-marker scan (VCONN + SOP' from us) only on a dead line: VBUS below vSafe0V and no Rp on the wire
    CHECK(start_scan_wanted(0, false, false) && start_scan_wanted(799, false, false) && start_scan_wanted(-1, false, false));
    CHECK(!start_scan_wanted(800, false, false) && !start_scan_wanted(5000, false, false));
    CHECK(!start_scan_wanted(0, true, false) && !start_scan_wanted(100, true, false));   // an awake source hears our SOP' on its CC
    CHECK(!start_scan_wanted(350, false, true));   // a low phase of a pulsing port (usb-a-sink-probe-pulse) is no dead line
}

int main() {
    // plain boot: never any Rd unless an explicit active operation runs, and then only the active line
    for (std::uint8_t cc = 0; cc <= 2; cc++) CHECK(rd_lines(0, false, false, cc) == 0);
    CHECK(rd_lines(0, true, false, 0) == 0);          // no line yet: nothing to pull down
    CHECK(rd_lines(0, true, false, 1) == 1 && rd_lines(0, true, false, 2) == 2);
    CHECK(rd_lines(0, true, true, 1) == 0);           // a sink downstream: never
    a_key_pin_is_one_rd_line_never_both();
    // a single pinned Rd follows the active line: PLUS pinned CC2, the charger turned out to sit on CC1 -> Rd on CC1 (the
    // PLUS key's own Rd on CC2 is hardware, not ours); a charger on the pinned line changes nothing
    CHECK(rd_lines(2, false, false, 1) == 1 && rd_lines(1, false, false, 2) == 2);
    CHECK(rd_lines(2, false, false, 2) == 2 && rd_lines(1, false, false, 1) == 1);
    CHECK(rd_lines(2, false, true, 1) == 0);          // still never with a sink downstream
    // run start: Rd on the Rp line, both lines when none yet, never inline
    CHECK(start_rd_lines(false, 1) == 1 && start_rd_lines(false, 2) == 2 && start_rd_lines(false, 0) == 3);
    CHECK(start_rd_lines(true, 0) == 0 && start_rd_lines(true, 2) == 0);
    CHECK(start_needs_rd(false, -1, false) && start_needs_rd(false, 0, false) && start_needs_rd(false, 4499, false));
    CHECK(!start_needs_rd(false, 4500, false) && !start_needs_rd(true, 0, false));
    // a pulse top is no source that is up (usb-a-sink-probe-pulse): the Rd is what holds it; never with a sink inline
    CHECK(start_needs_rd(false, 5140, true) && !start_needs_rd(true, 5140, true));
    start_scan_only_on_a_dead_line();
    start_wait_services_the_pd_engine_at_the_loop_pace();
    {   // an attached charger that stays silent gets the longer wait
        VbusWait w; w.begin(1000);
        CHECK(w.update(1000 + kStartVbusWaitMs, 0, true) == VbusWait::State::Waiting);
        CHECK(w.update(1000 + kStartVbusAttachedWaitMs - 1, 0, true) == VbusWait::State::Waiting);
        CHECK(w.update(1000 + kStartVbusAttachedWaitMs, 0, true) == VbusWait::State::TimedOut);
    }
    start_vbus_wait_is_ready_on_arrival_and_times_out();
    start_vbus_wait_holds_for_late_caps();
    start_vbus_wait_holds_while_the_start_request_is_in_flight();
    start_requests_pdo1_once_without_a_vbus_gate();
    acked_caps_get_pdo1_unless_the_answer_is_owned();
    self_hold_only_on_a_pinned_boot();
    {   // the Rd-off gap: one timer, one length
        CHECK(kRdOffGapMs == 1500);                   // one length for every Rd-off gap (hardware 2026-11-29: 1 s was too short to count as a detach)
        CHECK(kRdHoldMs == kRdOffGapMs);              // cc_detach's hold is the same rule
        RdGap g;
        CHECK(!g.active() && !g.over(5000));
        g.begin(5000);
        CHECK(g.active() && !g.over(6499) && g.over(6500) && g.over(9000));
        g.cancel();
        CHECK(!g.active() && !g.over(9000));
        g.begin(0xFFFFFF00u);                          // wraps with the clock
        CHECK(!g.over(0xFFFFFFFFu) && !g.over(0x4DBu) && g.over(0x4DCu));
        g.begin(100);                                  // mid(): once, half way through
        CHECK(!g.mid(100) && !g.mid(100 + kRdOffGapMs / 2 - 1) && g.mid(100 + kRdOffGapMs / 2) && !g.mid(100 + kRdOffGapMs / 2 + 1));
        g.begin(100);                                  // a new gap logs its own middle
        CHECK(g.mid(100 + kRdOffGapMs));
        g.cancel();
        CHECK(!g.mid(9999999));
        g.arm();                                       // no clock at hand: counted from the first look
        CHECK(g.active() && !g.over(100) && !g.over(100 + kRdOffGapMs - 1) && g.over(100 + kRdOffGapMs));
    }
    {   // the detach rule: dark for kDetachDarkHoldMs ends it, else kDetachDarkMs (kDetachQuickMs once a source never let go)
        CHECK(kDetachDarkMs == 10000 && kDetachDarkHoldMs == 300 && kDetachQuickMs == 1500);
        DarkWait d;
        d.begin(1000);
        CHECK(!d.update(1100, 5000) && !d.update(1200, 0));
        CHECK(!d.update(1499, 0) && d.update(1500, 0) && !d.never_dark());
        d.begin(0);                                    // dark, up again, dark again: the hold counts from the last fall
        CHECK(!d.update(10, 0) && !d.update(200, 5000) && !d.update(300, 0) && !d.update(599, 0) && d.update(600, 0));
        d.begin(0);                                    // a dip shorter than the hold: dipped, so not a source that never lets go
        CHECK(!d.update(100, 0) && !d.update(200, 5000) && !d.update(9999, 5000) && d.update(10000, 5000) && !d.never_dark());
        d.begin(0);                                    // never dips: the long limit, then the short one from the next detach on
        CHECK(!d.update(9999, 5000) && d.update(10000, 5000) && d.never_dark());
        d.begin(50000);
        CHECK(!d.update(51499, 5000) && d.update(51500, 5000));
        d.begin(0);                                    // the quick rule asked for by the caller (no source list, VBUS never left 5 V)
        CHECK(!d.update(1499, 5000, true) && d.update(1500, 5000, true));
        d.reset(true);                                 // a port with no CC: the first detach is the short one too
        d.begin(0);
        CHECK(!d.update(1499, 5000) && d.update(1500, 5000));
        d.reset();
        d.begin(0);
        CHECK(!d.update(1500, 5000) && !d.never_dark());
        d.begin(0);                                    // the caller's own hold (a plain charger-test unit)
        CHECK(!d.update(150, 0, false, 100) && !d.update(249, 0, false, 100) && d.update(250, 0, false, 100) && !d.never_dark());
        d.begin(0);                                    // no reading (negative) is neither dark nor a dip
        CHECK(!d.update(400, -1) && !d.update(9999, -1) && d.update(10000, -1) && d.never_dark());
        d.reset();
        d.begin(0xFFFFFF00u);                          // wraps with the clock
        CHECK(!d.update(0x20u, 0) && !d.update(0x14Bu, 0) && d.update(0x14Cu, 0));
    }
    {   // the START wait: one VBUS wait, one attach scan per kStartWaitSlowMs, one retry after an Rd-off gap
        using St = VbusWait::State;
        CHECK(start_vbus_wait_ms(false) == kStartVbusWaitMs && start_vbus_wait_ms(true) == kStartVbusAttachedWaitMs);
        StartWait w;
        RdGap gap;
        w.begin(1000);
        CHECK(!w.paused() && !w.retried() && w.state() == St::Waiting);
        CHECK(w.scan_due(1000));                       // the first scan is due at once
        CHECK(!w.scan_due(1019) && w.scan_due(1020) && !w.scan_due(1039) && w.scan_due(1040));
        CHECK(w.update(1050, 0) == St::Waiting && !w.retry_due());
        CHECK(w.update(1000 + kStartVbusWaitMs, 0) == St::TimedOut && w.retry_due());
        w.pause(1000 + kStartVbusWaitMs, gap);         // the retry: Rd off, the gap runs
        const std::uint32_t t1 = 1000 + kStartVbusWaitMs;
        CHECK(w.paused() && w.retried() && !w.retry_due() && gap.active());
        CHECK(!w.gap_over(t1 + kRdOffGapMs - 1, gap) && w.paused());
        CHECK(w.gap_over(t1 + kRdOffGapMs, gap) && !w.paused() && !gap.active());
        CHECK(w.state() == St::TimedOut);              // the caller presents the Rd, and only then restarts the wait (a refused Rd ends it as it was)
        const std::uint32_t t2 = t1 + kRdOffGapMs;
        w.restart(t2);
        CHECK(w.state() == St::Waiting && w.retried() && w.scan_due(t2));   // a fresh wait, its first scan at once, the retry spent
        CHECK(w.update(t2 + kStartVbusWaitMs, 0) == St::TimedOut && !w.retry_due());   // one retry only
        w.begin(0);                                    // up: Ready once the caps are in
        CHECK(w.update(10, 5000, true, true) == St::Ready && !w.retry_due());
        w.begin(0);                                    // the wake that stands in for the retry (PD Spec)
        w.mark_retried();
        CHECK(w.retried() && w.update(kStartVbusWaitMs, 0) == St::TimedOut && !w.retry_due());
        w.restart(5000);                               // the Rd came back after a gap: a fresh wait, the retry stays spent
        CHECK(w.retried() && w.state() == St::Waiting && w.scan_due(5000));
        w.begin(7000);
        CHECK(!w.retried());
        // A START on a live source: the Rd-off gap comes first, the retry is not spent by it (a source that stays dark may still get one).
        w.begin_gapped(9000, gap);
        CHECK(w.paused() && !w.retried() && gap.active());
        CHECK(!w.gap_over(9000 + kRdOffGapMs - 1, gap) && w.gap_over(9000 + kRdOffGapMs, gap) && !w.paused());
        w.restart(9000 + kRdOffGapMs);
        CHECK(w.state() == St::Waiting && !w.retried() && w.scan_due(9000 + kRdOffGapMs));
        w.begin(7000);
        w.end();
        CHECK(w.state() == St::Idle && !w.paused() && !w.retried());
    }
    {   // pre-caps SOP' attach-sniff window
        CHECK(kAttachSniffMs == 1000u);
        CHECK(attach_sniff_hold_crc(true, false, false, false, false, 1000, 1000));
        CHECK(attach_sniff_hold_crc(true, false, false, false, false, 1000 + kAttachSniffMs - 1, 1000));
        CHECK(!attach_sniff_hold_crc(true, false, false, false, false, 1000 + kAttachSniffMs, 1000));
        CHECK(!attach_sniff_hold_crc(false, false, false, false, false, 1000, 1000));
        CHECK(!attach_sniff_hold_crc(true, true, false, false, false, 1000, 1000));
        CHECK(!attach_sniff_hold_crc(true, false, true, false, false, 1000, 1000));
        CHECK(!attach_sniff_hold_crc(true, false, false, true, false, 1000, 1000));
        CHECK(!attach_sniff_hold_crc(true, false, false, false, true, 1000, 1000));
    }
    {   // the cable reading across the K2's own re-attaches
        using D = EmarkKeep::Drop;
        D why = D::None;
        EmarkKeep k;
        CHECK(!k.on_attach(1000, false, why) && why == D::None && !k.live(1000, false));   // nothing read: nothing to keep
        // a wire ACK inside a session, then a charger-test unit cycle: the K2's Rd-off arms it, the dark detach keeps it, the attach adopts it
        CHECK(k.take(50000, 5000, true, 1000) == D::None && !k.live(1000, false));
        k.k2_off(2000);
        CHECK(k.live(2000, false) && k.live(2000 + kEmarkKeepMs, false) && !k.live(2001 + kEmarkKeepMs, false) && !k.live(2000, true));
        CHECK(k.on_detach(2300, false) == D::None);
        CHECK(k.on_attach(2000 + kDetachDarkMs, false, why) && why == D::None && k.mv() == 50000 && k.ma() == 5000);
        CHECK(!k.live(2000 + kDetachDarkMs, false));   // the session has it now
        // an external detach (no K2 gap): dropped, and the next attach adopts nothing
        CHECK(k.on_detach(20000, false) == D::Detach && !k.valid());
        CHECK(!k.on_attach(20100, false, why) && why == D::None);
        // the START's scan on an open line (before the Rd): the first attach adopts it
        CHECK(k.take(50000, 5000, false, 30000) == D::None && k.live(30000, false));
        CHECK(k.on_attach(30050, false, why));
        // the bound: a K2 gap that never re-attached in time
        k.k2_off(40000);
        CHECK(k.on_detach(40000 + kEmarkKeepMs + 1, false) == D::Bound && !k.valid());
        CHECK(k.take(50000, 5000, true, 50000) == D::None); k.k2_off(50000);
        CHECK(!k.on_attach(50001 + kEmarkKeepMs, false, why) && why == D::Bound);
        // an attach with no K2 gap and no detach seen: a new plug
        CHECK(k.take(50000, 5000, true, 60000) == D::None);
        CHECK(!k.on_attach(60100, false, why) && why == D::NewPlug && !k.valid());
        // inline: never kept
        CHECK(k.take(50000, 5000, true, 70000) == D::None); k.k2_off(70000);
        CHECK(k.on_detach(70100, true) == D::Inline && !k.valid());
        CHECK(k.take(50000, 5000, false, 71000) == D::None);
        CHECK(!k.on_attach(71100, true, why) && why == D::Inline);
        CHECK(k.take(50000, 5000, true, 72000) == D::None && k.drop_inline() == D::Inline && k.drop_inline() == D::None);
        // a different answer replaces it (and says so); the same answer does not
        CHECK(k.take(50000, 5000, true, 80000) == D::None && k.take(50000, 5000, true, 80100) == D::None);
        CHECK(k.take(20000, 3000, true, 80200) == D::Differs && k.mv() == 20000 && k.ma() == 3000);
    }
    std::printf("test_pd_ccmode: %d checks, %d failed\n", g_n, g_bad);
    return g_bad ? 1 : 0;
}
