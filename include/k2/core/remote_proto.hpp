// SPDX-License-Identifier: GPL-3.0-or-later
// Copyright (C) 2026 Yaraslau Furman
// Remote-control protocol over the 64-byte HID reports (EP1 OUT requests, EP1 IN responses).
// Pure: bytes in, bytes out, no hardware. The firmware adapter is src/core/remote.cpp, the host
// side is tools/k2_remote.py; both must match this file.
//
// All multi-byte fields are little endian. Every report is exactly 64 bytes, zero padded.
//
//   request  (host -> K2):  A5 4B | cmd | seq | len | payload[len]            len <= 59
//   response (K2 -> host):  A6 4B | cmd | seq | status | len | payload[len]   len <= 58
//
// The response magic starts with 0xA6: log lines on the same IN endpoint are ASCII text, so a
// report whose first byte has the high bit set is never a log. The bootloader frames
// start with FF 55, so neither magic collides with it.
//
// Command id ranges, one per subsystem: pick the next free id inside your range. tools/check_cmd_ids.py
// (make gate) parses these lines and fails on an id outside every range. Ids from 0x80 up are
// response-only stream frames (0x8A screenshot, 0x8B ripple), not commands.
//   range core      0x01-0x1F
//   range debug     0x20-0x2F
//   range system    0x30-0x3F
//   range pd        0x40-0x4F
//   range tools     0x50-0x5F
//   range storage   0x60-0x6F
//   range blackbox  0x70-0x7F
//
// Commands (payload layouts; sizes in bytes):
//   0x01 PING        req -            rsp proto(1) uptime_ms(4) git(24, NUL padded) version(rest)
//                    req [1]          rsp accelerometer_id(1) monitor_chip(1) minor(1) flags(1, bit0 valid)
//   0x02 BUTTON      req btn(1) ms(2) rsp btn(1) ms(2)      btn: 0 Back 1 Minus 2 Ok 3 Plus
//   0x03 GET_STATE   req -            rsp 40: page cc spec_rev num_pdos pd_valid chip pm_online
//                                    log_on (8 x u8), vbus_mv(i32: the latest VBUS sample, no lag) current_ma(i32)
//                                    power_mw(i32) (current and power are the ~2.5 s means: power = mean V x mean I,
//                                    which differs from vbus_mv x current_ma for ~2.5 s after a level change)
//                                    energy_mwh(i32), then the analog front end: dp_mv(2) dm_mv(2)
//                                    cc1_mv(2) cc2_mv(2) aux_mv(2) temp_deci_c(i16) fc(1) flags(1)
//                                    fc = fastcharge::Protocol verdict; flags bit0 ADC reading
//                                    valid, bit1 board NTC temperature valid, bit2 NTC calibrated,
//                                    bit3 MCU temperature valid, bit4 the "K2 is hot" warning is on, bit5 its
//                                    input is injected (DebugLink op 3), bit6 the "Over 6A" warning is on, bit7
//                                    "Over 10A"; then mcu_temp_deci_c(i16), then the link
//                                    block and the reset flags, then inline_cause(1, pd::InlineCause: what latched
//                                    the inline state, 0 while not inline), then the charger survey: flags(1, bit0
//                                    running) resolved(1) planned(1) (the "Reading charger n/m" of the Connection
//                                    page; counts clamp at 255) (57 bytes in all, see encode_state)
//                         req [part(1)] part 0 = the reply above; any other payload: BadLength (more than
//                                    one byte) or BadArg (unknown part), so a host can tell an old build
//                                    part 1, 33 bytes: mah(i32) elapsed_s(u32) proto_kind(1) limit_ma(2)
//                                    max_mv(2) typec_ma(2) busy(1) fc_release(1) topology(1) wait_kind(1)
//                                    pd_none_why(1) open_cc_mv(2, 0xFFFF = unknown) depth(1) stack(3, Menu
//                                    indices, 0xFF = none) sub(1: bits 1:0 Connection tab, bit2 popup, bit3
//                                    details) sel(1, 0xFF = none) count(1) home_window(1) flags(1: bit0 hold
//                                    card, 1 rotation notice, 2 e-marker scanning, 3 listening, 4 quiet,
//                                    5 identify: no device, 6 ring view) pc_link(1: 0 none, 1 power, 2 host,
//                                    3 shell: the PC-link icon) ring_target(1: the ring page the
//                                    overlay is about to open + 1, ring::Pos, 0 = no overlay; page is
//                                    the one still on screen);
//                                    enums: ui_types.hpp, home_model.hpp
//                                    part 2, 29 bytes: fusb_id(1) pd_rx(4) usb_resets(4) usb_isrs(4)
//                                    log_sent(4) log_dropped(4) poll_gap_max_ms(4) usb_configured(1)
//                                    loop(1: bits 1:0 HID-cable loop lock 0 none 1 certain 2 suspected,
//                                    bit2 reserved 0, bit3 USB host active) loop_events(2); a build
//                                    before the loop guard answers the first 26; then 18 bytes of FUSB302
//                                    errors since boot (k2/pd/fusb_err.hpp): collisions(2) alerts(2)
//                                    rx_full(2) retry_fail(2) tx_timeout(2) vconn_ocp(1) vconn_ovrtemp(1)
//                                    vconn_fault(1: last trip, 0 none 1 overcurrent 2 overtemp)
//                                    cable_fault(1: the last cable read's, same codes) i2c_nacks(2)
//                                    i2c_stretch_timeouts(2) (the FUSB302 bus) i2c_speed(1: the bus timing, 0 not
//                                    checked yet 1 fast 2 slow, the old timing after a failed boot check)
//                                    i2c_nack_fail(2: NACKs of an address or register byte whose one retry failed too)
//                                    i2c_ina_nacks(2: Bus::Ina NACKs since boot); older builds stop at 50
//                                    (no i2c_ina_nacks), 48 (no nack_fail), 47 (no speed), or at 29
//                                    part 3, 57 bytes: flags(1: bit i button i dim, bit4 strip covered), then
//                                    Back Minus Ok Plus x (short(7) long(7)), NUL padded ASCII
//                                    part 4, 13 bytes: settings EEPROM calibration status(1: 0 absent,
//                                    1 ok, 2 corrupt), voltage_gain, current_zero, current_gain (i32 LE).
//                                    `k2_remote.py info --json` reads this as `cal`; an absent classification
//                                    also covers an unknown power-monitor chip, for which no warning is raised
//   0x04 GET_PDOS    req [index(1)]   rsp valid spec_rev num_pdos index (4 x u8) and, when
//                                    index < num_pdos: type(1) raw(4) min_mv(2) max_mv(2)
//                                    max_ma(2) max_mw(4); then (1.4 on) the tail: pdp_w(1) pdp_src(1: 0 none,
//                                    1 Source_Capabilities_Extended, 2 derived: the largest SPR fixed PDO up to
//                                    20 V; both capped at 100 W, as the PD Spec caps rules) epr_pdp_w(1, SCEDB, 0
//                                    none) raw_header(2, the Source_Capabilities message header). Lengths 9 / 24
//                                    with the tail, 4 / 19 without (older firmware)
//   0x05 GET_EMARKER req [part(1)]    part 0: valid active vid(2) pid(2) xid(4) hw_rev fw_rev
//                                    max_a max_v max_w(2) num_vdos, then "vendor\0speed";
//                                    part 1: num_vdos raw VDOs (4 bytes each); part 2: cable detail;
//                                    part 3: the SOP' full read: valid svids_ack nsvid mode_ack, then nsvid x
//                                    [svid(2) first mode VDO(4)]; part 4: SOP'': id_ack id_n, id_n VDOs, then the
//                                    same svids_ack nsvid mode_ack and nsvid x [svid(2) mode(4)] of that plug
//   0x06 ACTION      req id(1)        rsp id(1)     id: 1 PD rescan 2 e-marker scan 3 energy reset
//   0x07 SET_PAGE    req page(1)      rsp page(1)
//   0x08 REBOOT      req -            rsp -         (the reset follows the response)
//   0x0A SCREENSHOT  req -            rsp width(2) height(2) strip_rows(1) num_strips(1) format(1)
//                                    format 1 = RLE565. After the response the K2 streams
//                                    num_strips strips of strip_rows full-width rows, top to bottom,
//                                    as stream frames (cmd 0x8A, same seq, status 0):
//                                      A6 4B 8A seq 00 len | strip(1) flags(1) | rle bytes (<= 56)
//                                    flags bit0 = last chunk of this strip, bit7 = capture aborted
//                                    (no more frames). Chunks of a strip concatenate to one RLE565
//                                    stream (rle565.hpp) of width * strip_rows RGB565 pixels.
//   0x09 LOG         req [on(1)]      rsp on(1)     without a payload it only reports the state
//   0x0B CHARGER_TEST req - (metadata) or start(1) run_id(4) revision(4) (rows).
//                                    rsp schema(1)=1 run_id(4) revision(4) state(1) reason(1)
//                                    total(1) current(1) start(1) n(1), then n<=2 rows:
//                                    group(1) pos(1) flags(1) target_mv(2) request_ma(2)
//                                    measured_mv(2) verdict(1) reason(1) detail(1) raw_pdo(4).
//                                    Enums match k2/chargertest/charger_test.hpp; flags bit0 continuous, bit1 AVS,
//                                    bit5 a deep-sweep row (its detail byte is then the recorded point count, not
//                                    the in-RAM kDetailSweep marker; the row's target_mv/measured_mv are the peak's
//                                    setpoint and the peak), bit6 the Xiaomi unit (its chain row, or a mode the
//                                    0x2717 chain unlocked; an older firmware never sets it).
//                                    Metadata has start=n=0. current==total means no current step.
//                                    start<=total; start==total is an empty end page. BadArg otherwise;
//                                    mismatched run/revision is Busy (retry metadata, no partial export).
//                                    Read-only borrowed RAM; no start/cancel/poll/voltage or flash writes.
//                                    Schema 1 projects legacy groups/reasons; new unavailable/revision
//                                    rows are omitted. Selection and source evidence are unavailable.
//                                    Opt-in schema 2: req 2 (metadata), or 2 start run_id revision.
//                                    rsp the same first 15 bytes, schema=2, then run_selected(4; bits 28..29 = the
//                                    level the run in hand ran at, as in draft_selected; bits 30..31 = the D+/D- check of
//                                    the attach, 0 not read / 1 open / 2 short, always 0 on older firmware; bit 27 = the run's charger went
//                                    dark: its last legacy exit got no contract after a Hard Reset),
//                                    draft_selected(4; bit 31 = the PPS deep sweep on, bit 30 = the AVS deep sweep
//                                    on, bits 28..29 = the level, 0 Medium / 1 Light / 2 Deep, bit 27 = the SCP deep
//                                    sweep on - Options fields, not algorithm bits - they were always 0 before),
//                                    wire_rev[1:0]/draft_stage[5:2](1),
//                                    RMDO spec nibbles(1), EvidenceFlag(1), monitor_mv(2),
//                                    physical_cable_mv(2) ma(2), RMDO version nibbles(1),
//                                    source_session(4), raw_source_header(2), observed_pdos(1),
//                                    ps_rdy_timing(1: TimingFlag bits seen on any PD row - bit0 PS_RDY with VBUS out of
//                                    band, bit1 PS_RDY inferred, bit2 later than the spec maximum, bits 3..7 the port-cut retries of the run: steps asked
//                                    again after a legacy port dropped VBUS for a moment at 5 V, saturating at 31), ps_rdy_max(1: the worst
//                                    Accept -> PS_RDY time in 20 ms units, 255 = 5.1 s or more, 0 = none measured).
//                                    Header is 42 bytes; n<=1, row byte 0 is Algorithm, not Group.
//                                    Evidence is retained at run start; draft selection/stage are live.
//                                    Header 2 means PD3.x, not a minor revision. Source RMDO is a
//                                    self-report; EPR/SPR AVS are feature evidence, not a spec verdict.
//                                    The view, req 3 (one byte; BadArg on firmware without it, BadLength when longer):
//                                    rsp stage(1) cursor(1) rows(1) flags(2, kCtView*) confirm_left_ms(2) wait_elapsed_ms(2)
//                                    wait_total_ms(2) run_elapsed_s(2) card_no(2) delta_n(1) delta_runs(2) runnable(1)
//                                    skipped(1) refusal(1) refusal_mv(2) pps_points(2) avs_points(2) topology(1)
//                                    run_guard(1) rmdo(1: major << 4 | minor), then the footer's words (0..27 chars, the
//                                    text the footer paints). Read-only, from RAM; rows and message are 0 / empty while the
//                                    page is not on screen. Timers saturate at 65535.
//                                    NOW, req 10 (one byte; BadArg on firmware without it): rsp interlude(1) what(1) pos(1)
//                                    mv(2), then the Running header's name (0..13 chars). Inside an interlude (1 identity
//                                    probe, 2 SVOOC ceiling; 3 was the retired PD spec stage) `current` is the next unit's row:
//                                    this is the screen's own words. what, pos and mv are reserved (0). 0 = a row runs.
//                                    START, req 4 flags(1): the device's own START after its confirmation (the same code path
//                                    as the second OK on Review: preview / preflight, the Ra guard, the identity, the Rd and
//                                    the Waiting stage; nothing is bypassed). It opens the charger-test page on Review with the
//                                    confirm window, confirms it once the Ra guard's window is full (~0.8 s) and the run goes
//                                    on by itself; the screen shows it as if started there. flags bit0 kCtStartConfirm (the
//                                    START raises the output: NeedConfirm without it, and without the flags byte), bit1
//                                    kCtStartAllTests (the "All tests" preset first, as tools/ct_start.py picks; clear = the
//                                    draft selection in force), bit2 retired (was any-list; BadArg now, never reused). A charger whose list differs from its
//                                    card's last run stops at the "list changed" warning (stage "listwarn"); a second START
//                                    confirms past it, CANCEL closes it. Other bits BadArg. The unit list (0x0C) and the cable
//                                    identity (0x0D) are the existing commands, sent before START. rsp result(1) reason(1)
//                                    refusal_mv(2): result kCtStartAccepted = the confirm window is open and confirms by
//                                    itself; kCtStartRefused = refused at once, reason = charger_test::Reason, refusal_mv =
//                                    the VBUS it read (a later refusal - the Ra guard's Refuse stage, the final preflight
//                                    after the wait - shows in the view: stage refuse, or review with the run id unchanged and
//                                    the metadata reason). Busy (no payload) while a run, a wait, a resume or an earlier
//                                    remote START holds the session. Never arms the lease: the run is the device's own.
//                                    SPEC, req 6 off(1): the PD spec section of the run in hand (the Deep run's PD spec stage, K2_PDSPEC
//                                    builds): the result in the form of the journal's record (end(1) why(1) flags(1), then per
//                                    check, in the grid's order, code(1) fails(1) value(2 LE); 3 + 4 x 27 = 111 bytes) from byte
//                                    off. rsp run_id(4) total(1) off(1) n(1) data(n), n <= 48. total 0 = the run has no spec
//                                    section (a default image, a Light or Medium run, a stage that never began). off past total is
//                                    BadArg. Read-only, from the run's evidence; an older firmware answers BadLength (two bytes).
//                                    SPEC DETAIL, req 7 off(1): the same chunked read of the detail form, per check in the same order
//                                    lo(2 LE) hi(2 LE) count(2 LE) a(1) b(1) (the limit as the grid shows it, in 0.1 ms / 10 mV /
//                                    whole units, 32767 = not seen; the engine's count; At = a, b); 8 x 27 = 216 bytes; same reply
//                                    layout and rules. Count 0 = no detail kept (a journal from before it): shown as "-". An older
//                                    firmware answers BadLength: no detail anywhere.
//                                    SPEC ROWS, req 8 off_lo(1) off_hi(1): the per-transition rows of the spec checks, the journal's rows
//                                    file byte for byte (specsec::kRowsHdr = 90 bytes: "SPT1", run_id u32, 27 x u16 counts, 27 x u8
//                                    worst, 2 pad; then 10 byte rows: check(1) flags(1, bit0 failing, bit1 programmable pass, bits 2..3 step class)
//                                    a(2) b(2) value(2) margin(2), LE, grouped by the grid's cell order; layout in spec_rows.hpp). rsp run_id(4) total(2 LE)
//                                    off(2 LE) n(1) data(n), n <= 48. total 0 = no rows (a default image, a run with no
//                                    transitions, a journal from before they were kept: the cells then show their summary). The file
//                                    holds at most specsec::kRowsMax (392) rows; past that the last rows of the run are not listed and
//                                    the counts are the ones listed. off past total is BadArg. An older firmware, and a build without K2_SPECROWS
//                                    (the shipping default), answers BadLength.
//                                    SPEC RANGES, req 9 off_lo(1) off_hi(1): each PPS / AVS range's own spec cells: count(1), then per range
//                                    pos(1) avs(1) and 11 slots of code(1) fails(1) value(2) lo(2) hi(2) n(2) a(1) b(1) (LE, the cell
//                                    rules of req 6 / 7; slot order specsec::kApdoPps / kApdoAvs). Same reply layout as req 8; total 0 =
//                                    none. An older firmware answers BadLength: the grid keeps the merged section. The count byte's bits
//                                    4 / 5: the K2 grid hid the merged PPS / AVS rows (specsec::split); avs bits 1..2 / 3..4: the range's
//                                    word, tone (0 none, 1 spec, 2 caution, 3 fail) and group (0 level, 1 timing, 2 shape).
//                                    CANCEL, req 5 (one byte): the device's own stop (BACK) - a run stops, the wait is
//                                    cancelled (Rd released), the confirm window (and a pending remote START) closes, the
//                                    Refuse stage returns to Review, a pending resume is abandoned. rsp what(1): kCtStop*.
//   0x10 EVENTS      req op(1)       rsp on(1) seq(1) was_on(1) bits(1)
//                                    Change events (k2/core/change_events.hpp): the K2 pushes WHAT changed instead of the host
//                                    polling for it. op 0 status, 1 arm (and keepalive), 2 off; BadArg above 2, BadLength for
//                                    any other length. While armed the K2 sends, at most every 100 ms and never inside a
//                                    response or a stream, an unsolicited report A8 4B kind seq 00 len payload (64 bytes,
//                                    zero padded): kind 1 = change, payload bits(1): bit0 cards (saved / merged / renamed /
//                                    deleted / VID-PID set, the store scrubbed), bit1 run (a charger-test or PD Spec run
//                                    started, ended or stopped), bit2 pdspec (a PD Spec section or run saved to a card),
//                                    bit3 contract (PD contract, source caps or attach state; held while a run or tool owns the ports, one change when it ends), bit4 settings (any Settings
//                                    row or saved preference, on the K2 or remotely), bit5 cables (the saved-cable library),
//                                    bit6 twins, bit7 resync (re-read everything). Bits that change between two reports
//                                    coalesce into one. seq counts the reports from boot (wraps at 256); the reply's seq is
//                                    the last one sent, so a host that sees a gap missed a report, and a re-arm answering
//                                    was_on 0 means the events had ended (timeout, K2 reboot): re-read everything. Reports
//                                    go out only on the route (HID or WebUSB) of the arming request, and only while armed:
//                                    any request from a host keeps it armed, 30 s without one ends it, so a host that never
//                                    armed it (k2_remote, the flasher, an old page) never sees one; those drop the frame by
//                                    its first byte anyway. One subscriber: the latest arm takes the route, and an off from
//                                    any host ends it for all (a page re-arms at its next keepalive and sees was_on 0, so it
//                                    re-reads). Not over the HTTP bridge (no push path). bits = the change bits
//                                    this build reports (0xFF). Read-only for the shell's PC-link icon; never wakes the screen.
//   0x0D CHARGER_CABLE req - (read) or kind(1) seq(2) (set).  rsp kind(1) seq(2) run_kind(1) run_seq(2) name(24)
//                                    The cable identity of the "Cable identity" dialog (k2/chargertest/ct_cable.hpp): kind 0 = Off,
//                                    1 = built-in cable (seq = its id 1, 2 or 4: EPR 50V 5A, Xiaomi 6A,
//                                    OnePlus 100W; seq 0 = id 1, answered back as 1; seq 3 is the retired OnePlus 100W
//                                    (mag), accepted and answered back as 4; seq 5, 6 and 7, removed sniffed identities,
//                                    are accepted and answered back as 1), 2 = saved clone (seq =
//                                    library id). The set form
//                                    picks the row the START dialog opens on (the device remembers the last choice, so
//                                    tools/ct_start.py sets it before every START: its default is Off). rsp: the choice,
//                                    then the identity of the current / last run and its name (NUL padded, empty for
//                                    Off). Busy while a run is active, BadArg for a malformed choice or a clone that is
//                                    not in the library, BadLength otherwise.
//   0x30 DFU_ENTER   req magic(4) = 44 46 55 21 ("DFU!", u32 0x21554644) [reset(1)]   rsp -
//                                    reset: 0 = SYSRESETREQ (default, also the 4-byte form),
//                                    1 = watchdog reset, other values BadArg.
//                                    Clears the app's bootloader marker and resets into the
//                                    DFU bootloader (k2/drivers/dfu.hpp). The magic is the confirmation: a
//                                    wrong value answers BadArg, a wrong length BadLength. The
//                                    response goes out first, the reset follows.
//   0x33 FACTORY_WIPE req magic(4) = 57 49 50 45 ("WIPE", u32 0x45504957) [reset(1)]
//                                    rsp err(1) sectors(2) erased(2) verified(2) failed(2) first_fail(4) status(1)
//                                    Wipes this firmware's flash data (k2/core/factory_wipe.hpp): unmounts the
//                                    file system, erases every 2 KB sector of the littlefs volume and the debug ring
//                                    (0x080CB000..0x080FF800, 105 sectors; it covers the native pages, which
//                                    k2_flasher.py restore-native puts back). Reads them all back, clears
//                                    this firmware's backup registers, then enters DFU exactly like DFU_ENTER (reset:
//                                    0 sys / 1 iwdg). The reply is sent first (it takes a few seconds: the host
//                                    must wait). err 0 = wiped and verified, the DFU entry follows; 1 = an erase
//                                    failed (first_fail = its address, status = k2::flash::Status); 2 = a sector
//                                    does not read blank (failed = how many, first_fail = the first). On err != 0
//                                    the K2 stays in the app (its volume is gone until the next boot formats it)
//                                    and does NOT enter DFU. The reply status is Ok whenever the request parsed.
//                                    Wrong length BadLength, wrong magic or reset > 1 BadArg. Not offered over HTTP.
//   0x34 FLASH_DUMP  req addr(4) len(1)   rsp addr(4) len(1) data(len)
//                                    Read-only window into the pre-existing device storage,
//                                    0x080E0000..0x08100000 (kFlashDumpBase/End), len 1..48 (kFlashDumpMax). The
//                                    data is read straight from the memory-mapped flash; nothing is erased,
//                                    programmed or confirmed. On the 0x080CB000 layout that area is the volume;
//                                    the dump was meant for a unit before it, when the bootloader does not serve that area (tools/k2_remote.py flash-dump). BadLength unless the
//                                    payload is exactly 5 bytes; BadArg for len 0 or > 48 or a window outside the area.
//   0x35 BOOT_INFO   req part(1) off(2)   rsp part(1) off(2) total(2) n(1) data(n)
//                                    How THIS boot decided its mode (k2/core/bootinfo.hpp), RAM only, read-only, valid in every mode.
//                                    part 0 = the K2B1 text line (ASCII, at most 240 bytes, the same text the LCD shows as a QR
//                                    code in a key-mode boot). off = byte offset, total = its length, n <= kBootInfoChunk (48).
//                                    The text is rendered when off = 0 and then held, so a client that reads from 0 upward gets
//                                    one consistent line (its live fields t/vb/c1/c2/pl are those of the off = 0 call).
//                                    part 1 = the first-seconds power samples, one per 50 ms (index * 50 ms): off = first sample
//                                    index, total = samples kept, n = samples in this reply (<= kBootInfoSamples = 5), data = n x 9
//                                    bytes: vbus_mv u16, cc1_mv u16, cc2_mv u16, aux_mv u16, flags u8 (bit0 = PLUS held).
//                                    BadLength unless the payload is exactly 3 bytes; BadArg for another part or off > total.
//   0x31 DEBUG_FAULT req magic(4) = "BOOM" kind(1)   rsp -
//                                    Provokes a CPU fault to test the [FAULT] handler (k2/core/fault.hpp):
//                                    kind 0 = undefined instruction, 1 = read above the default
//                                    96 KB of SRAM, 2 = recursion into the stack guard (stack
//                                    overflow). The K2 logs the fault and resets. Exactly 5
//                                    bytes (BadLength), wrong magic or kind > 2 BadArg.
//   0x36 MEMORY      req -            rsp ram_total(4) ram_static(4) psp_size(4) psp_now(4) psp_low(4) msp_size(4) msp_low(4)
//                                    fs_blocks(4) fs_used(4) image_bytes(4) flash_bytes(4) fs_block_bytes(2) flags(1) rings(1)
//                                    rings_addr(4) save_ms(2) save_erases(1) save_store(1) save_bytes(2), 58 bytes, all LE
//                                    (older firmware: 47 without the rings fields, 52 without the save fields). save_*: the
//                                    slowest store save since boot, store 0 none, 1 cards, 2 saved cables, 3 another.
//                                    The memory readout (k2/core/memstat.hpp), read-only, valid in every mode. RAM: the application
//                                    (PSP) stack psp_size with psp_now (free bytes under the stack pointer at the last poll) and psp_low
//                                    (free bytes at its deepest excursion since boot, from the painted-stack scan); the interrupt (MSP)
//                                    stack msp_size / msp_low the same way; ram_static = .data + .noinit + overlay + .bss of ram_total.
//                                    No heap exists. Storage: the littlefs volume fs_blocks of fs_block_bytes with fs_used in use
//                                    (flags bit0; the figure is a cached tree walk, refreshed when the link is quiet), and the firmware
//                                    image_bytes (flash start to the end of the loaded image) of the flash_bytes application region.
//                                    flags bit0 = fs_used valid, bit1 = the poll has run once (else every field is 0). Every figure comes
//                                    from the cache refreshed by the main loop (stacks at most 1 Hz): the command scans and walks nothing.
//                                    Exactly 0 bytes of payload (BadLength otherwise).
//   0x37 POWER       req [mask(1) fields...]   rsp state(1) force(1) bright_now(1) bright(1) dim_bright(1) dim_after(2) off_after(2)
//                                    hclk_div(1) force_div(1) blocked(1) panel(1) wake_remote(1) idle_s(4)
//                                    clock_src(1) hext_wait(2), 21 bytes (older firmware: 18 without the clock fields), all LE
//                                    The idle-power levers (k2/core/idle_hw.hpp). No payload = read the state only (never counts as
//                                    activity). With a payload the first byte is a field mask and the fields follow in this order,
//                                    each present only when its bit is set: bit0 bright (0..100 %), bit1 dim_bright (0..100 %),
//                                    bit2 dim_after seconds u16 (0 = never), bit3 off_after seconds u16 (0 = never), bit4 force
//                                    (0 auto, 1 active, 2 dim, 3 off), bit5 force_div (0 auto, 1, 2, 4, 8), bit6 wake_remote (0 or 1).
//                                    bright / dim_bright / dim_after / off_after are the saved settings; force, force_div and
//                                    wake_remote are RAM only. The reply is the state after the change. state 0 active, 1 dim, 2 off;
//                                    bright_now = the level the backlight is asked for now; panel 0 awake, 1 asleep, 2 waking;
//                                    hclk_div = the AHB divider in force (1 = 240 MHz); blocked = who holds 240 MHz (idle_hw
//                                    Block bits); idle_s = seconds since the last activity; clock_src = the PLL source crm::init() found (0 unknown, 1 HEXT crystal, 2 HICK fallback: the crystal did not start), hext_wait = failed
//                                    crystal-stable polls before it was (crm::kHextTries when never). BadLength for a payload that does not match
//                                    its mask (or a mask above 0x7F), BadArg for a value out of range. Any request other than the
//                                    read-only ones counts as activity while wake_remote is 1 (remote::wakes_screen).
//   0x38 SETTINGS    req [] / [0]     rsp n(1) build(1) usb_now(1) value u16 LE x n   (k2/ui/settings_wire.hpp)
//                    req [1, id, value u16 LE, flags]   write one K2 Settings row, then the same reply
//                                    Every row of the K2 Settings page by a fixed id (setwire::Id: 0 USB Link, 1 Autorotate,
//                                    2 Rotate buttons, 3 Screenshot, 4 Smoothing, 5 Wake port, 6 Test level, 7 Huawei/Samsung,
//                                    8 Sweep step, 9 Long Back, 10..12 Home boxes, 13 Brightness, 14 Dim after, 15 Screen off).
//                                    A write takes the K2 page's own setter and store (k2/ui/settings_set.hpp). build = the
//                                    setwire::kBuild* bits (Screenshot row, Net, WebUSB); usb_now = this boot's USB mode, the
//                                    USB Link value is the stored next-boot one. flags bit0 = confirm: a USB Link mode without
//                                    the function this request came in on (HID or the WebUSB pipe) answers NeedConfirm without it.
//                                    BadLength for another shape, BadArg for an unknown id, a row this build lacks, a value
//                                    out of range or a USB mode usbcfg::normalize would change; Busy while a run or tool owns
//                                    the ports or the store refused the write.
//   0x4F PD_DETACH   req -            rsp result(1) t_ms(4) vbus_mv(2)
//                                    `pd detach`: the K2 takes its Rd and Ra off the source and holds the CC path open until `pd
//                                    attach`, a run or a reboot, the way a pulled cable looks; nothing is sent. Ends the lease and a
//                                    held trigger. result = pd::CmdDetach: 0 detached now, 1 already (t_ms = when, vbus_mv 0); t_ms is
//                                    the K2's millis() at the instant the line opened, vbus_mv the VBUS then. Refused with Busy and
//                                    that one byte, nothing changed: 2 a sink inline, 3 a run or scan owns the ports (the
//                                    attach's own auto read does not: it is aborted), 4 the K2 is powered from this port, 5 pinned Rd. An older firmware answers UnknownCmd (detach by reboot).
//                                    PD_TRIGGER_STATUS (byte 33) and GET_STATE (survey_flags bit 7) say "detached by command".
//   0x46 USB_LINK    req -            rsp family(1) tbt(1) conf(1) source(1) flags(1) mbps(4) text(rest)
//                                    USB / Thunderbolt link classified from sniffed PD (k2/pd/usb_link.hpp); see UsbLinkSnapshot.
//   0x47 PD_REREAD   req op(1) [mask]  rsp state(1) step(1) mask(1) ok(1) skipped(1) pdos_before(1) pdos_last(1) caps_rx(1) flags(1)
//                                    Source-cap re-read (k2/pd/pd_reread.hpp), PD mode only: an after-contract
//                                    conversation to see whether the charger lists more PDOs afterwards. op 0 status
//                                    (no mask), 1 start with mask (1 caps-ext, 2 identity, 4 svids, 8 get-cap,
//                                    16 second get-cap; 1..31, else BadArg), 2 abort (no mask; also ends the attach
//                                    the start made). Without a contract the start makes one (Rd, Request PDO 1,
//                                    up to 8 s), settles 1 s, then runs the steps; 30 s after the run (at once on
//                                    abort or failure) the contract is dropped (PDO 1, no Auto-CRC) and the Rd it
//                                    presented goes. Busy when refused (inline, charger test, sink / Identify / probe busy).
//                                    op 3 [3, mode] (no run, replies with the current status) selects how the Pd-mode
//                                    sink answers Get_Sink_Cap_Extended: 0 silent, 1 Sink_Capabilities_Extended (SKEDB:
//                                    AVS + PPS capable; the default, it makes the UGREEN X865 list its SPR AVS APDO),
//                                    2 Not_Supported; mode > 2 BadArg. Not stored: reboot = 1.
//                                    op 4 [4, line] (no run, replies with the current status) forces the CC line the next
//                                    run's attach scan may take: 1 or 2, 0 = normal (the pure line choice otherwise); line
//                                    > 2 BadArg. RAM only: stays for every later attach scan (a charger test START too)
//                                    until op 4 0, op 2 (abort) or a reboot.
//                                    op 5 [5, on] (no run, replies with the current status) the Ra mode (k2/pd/emk_ra.hpp):
//                                    on = 1 drives PC13 high (an Ra on CC1) at once, presents Rd on CC2 alone from then
//                                    on and forces the attach scan to CC2; on = 0 ends it; on > 1 BadArg. Busy when
//                                    refused (sink inline, a contract or tool running, boot-pinned Rd that reaches CC1, VCONN experiment).
//                                    RAM only: also ends on a detach (not inside a charger-test run), op 2 and a reboot.
//                                    op 9 [9, part 0..1] what the source answered on this attach: part x 58 bytes into
//                                    pd::SourceReadout (k2/pd/pd_ext.hpp), up to 58; tools/source_info.py decodes it.
//                                    op 10 [10, mask] op 1 that also asks every question of pd::AskQ, anew.
//                                    state = pd::RereadState, step = pd::RereadStep, flags bit 0 = an SPR AVS APDO
//                                    came back, bit 1 = still attaching (waiting for the contract / settling), bit 2 =
//                                    no contract came (nothing sent), bit 3 = the Ra mode is on. pdos_before = PDOs held
//                                    when the steps began.
//                                    Wrong length BadLength, unknown op BadArg.
//   0x70 BLACKBOX    req op(1) [arg]  rsp flags(1) next(4) head(4) [records]
//                                    The PD black box (k2/pd/pdtrace.hpp): a RAM ring of binary FUSB302 / PD
//                                    event records. op 0 read: arg = cursor u32 (default 0), the response
//                                    carries whole records from the cursor (<= 49 bytes) and the cursor
//                                    for the next read in `next`; head = total bytes ever written.
//                                    op 1 clear, op 2 freeze (arg u8: 1 freeze, 0 resume), op 3 status;
//                                    those answer flags/next/head with no records (next = oldest cursor).
//                                    flags bit0 the cursor was overwritten (moved up to the oldest
//                                    record), bit1 frozen, bit2 the cursor was beyond head (reboot).
//                                    Trigger-frozen captures (3 slots): op 4 list answers now_ms(4) then
//                                    3 x trigger(1) len(2) age_ms(4), trigger 0 = empty slot, 1 contract
//                                    change, 2 hard reset, 3 VBUS dip, 4 detach, 5 edges, 6 refusal, 7 reboot
//                                    (the previous boot's ring tail); then (1.4.3 on, appended) 3 x flags(1)
//                                    bit0 = kept from the previous boot over a warm reset (age 0), then
//                                    result(1: 0 none 1 por 2 unsealed 3 bad header 4 bad crc 5 kept)
//                                    kept(1) tail_bytes(2 LE) of this boot's retain (pdtrace::RetainInfo).
//                                    Captures are RAM only. op 5 read, req slot(1)
//                                    offset(2), answers like op 0 with offsets inside the slot (next, head
//                                    = slot length) and flags bit3 = still recording; op 6 clear captures.
//   0x71 TRANSCAP    req op(1) [args] rsp per op
//                                    The transition capture (k2/pd/transcap.hpp): VBUS (fast power monitor) and CC1/CC2
//                                    at ~1 kHz around a PD voltage step, PD messages as markers. Ops:
//                                    0 status: rsp state(1) reason(1) flags(1) samples(2) markers(1) lost(4)
//                                      span_us(4) max_gap_us(4) trigger_age_ms(4) saved_seq(4) (26 bytes);
//                                      state 0 off 1 armed 2 post 3 frozen; reason 0 none 1 manual 2 shutoff
//                                      3 no-psrdy 4 hardreset 5 detach 6 timeout 7 voltage 8 other; flags
//                                      bit0 fast VBUS mode, bit1 a persist is pending. Then the tag (38 bytes;
//                                      26 from older firmware): run_id(4) step(2) seq(2) pos(1) mv(2) tag(1);
//                                      seq counts arms (a new value = a new capture), tag bits0-1 owner 0 remote
//                                      1 charger test (step = row index) 2 PD Spec (step = TransRec index, or
//                                      0x8000 | PassRec index; run_id = uptime ms at its START), bit2 frozen at the
//                                      step's hold start, bit3 kept for a failure that came after it froze (the
//                                      curve ends before the failure). A frozen capture stays readable until the
//                                      next arm (or another overlay tenant's claim).
//                                    1 arm: rsp result(1) 0 ok 1 busy (Net / Drive / Sniff own the overlay)
//                                      2 no power monitor. Restarts an armed capture.
//                                    2 trigger: rsp ok(1); 1 = it was armed and now records the post window.
//                                    3 disarm: rsp 0; drops the capture and restores the power monitor.
//                                    4 save: rsp seq(4); writes the frozen capture to the volume (0 = none).
//                                    5 live: req off(4); rsp the frozen capture's encoded stream from byte
//                                      `off` (<= 58 bytes; 0 bytes = end or no frozen capture).
//                                    6 list: rsp count(1) then per stored capture, newest first, seq(4)
//                                      run_id(4) step(2) reason(1).
//                                    7 stored: req seq(4) off(4); rsp stream bytes from `off` (0 = end).
//                                    8 clear: rsp 0; deletes every stored capture.
//                                    The stream format is k2/pd/transcap_calc.hpp encode(); decode it with
//                                    tools/pd_trace.py transition.
//   0x72 DIAGNOSE    req op(1) [args] rsp per op (read-only; k2/pd/diag_wire.hpp)
//                                    The Black Box diagnosis of the session worth showing (the open one, else the
//                                    last finished one). Ops:
//                                    0 status: rsp state(1) power(1) link(1) worst_sev(1) findings(1) lines(1)
//                                      sessions(2) start_us(4) dur_ms(4) (16 bytes); state 0 no session yet,
//                                      1 open, 2 the last finished; sev 0 fail 1 warn 2 info 3 ok; link 0
//                                      healthy 1 degraded 2 unstable.
//                                    1 line: req idx(1) off(1); rsp lines(1) kind(1) sev(1) num(1) len(1) then
//                                      the line's text from byte `off` (<= 53 bytes; len = the whole line).
//                                      kind 0 verdict 1 title 2 note 3 healthy 4 data lanes. idx past the end
//                                      answers the header with kind/sev/num/len 0.
//                                    2 finding: req idx(1); rsp findings(1) sev(1) group(1) code(1) t_ms(4)
//                                      a(4) b(4) c(4) d(4) then the code's name (k2::pd::diag::code_name).
//                                    Wrong length BadLength, unknown op BadArg.
//   0x73 TRACE_HID   req op(1) [args]  rsp state(1) reports(4) records(4) lost(4) (13 bytes, every op)
//                                    The Black Box ring pushed over the HID port (k2/core/trace_hid.hpp, tools/pd_trace.py
//                                    hid-stream). Ops: 0 stop (silent); 1 start, args flags(1: bit0 from the oldest
//                                    record, else from now) timeout_ms(2, 0 = 3000, clamped 250..60000); 2 keepalive;
//                                    3 status. state 0 off 1 streaming. While streaming the K2 pushes 0xA7 reports
//                                    (A7 kind seq len payload, 64 bytes) of whole ring records and holds the K2LOG text reports
//                                    back; the responses (0xA6) still pass. Without a keepalive within the timeout the
//                                    K2 sends an End report and the port is normal again. reports/records/lost are
//                                    the session totals (lost = ring records overwritten before they were sent).
//                                    Wrong length BadLength, unknown op or flag bit BadArg.
//   0x50 CABLE_R     retired in 1.4 (the passive cable resistance meter): the id stays reserved, never reused;
//                                    the K2 answers UnknownCmd.
//   0x51 LAB         req op(1) [args]  rsp per op
//                                    op 1 sniff, args sub(1) [confirm(1)]: sub 0 cancel, 1 arm, 2 status, 3 selftest (D+ toggled,
//                                    needs confirm = 1, only while armed and nothing attached). Answers state(1) reason(1)
//                                    flags(1: bit0 overflow, bit1 stored) edges(2). The capture is read with BLACKBOX capread.
//                                    A refused arm is Busy with one byte, SniffRefusal: 1 a trigger, scan or test owns
//                                    D+/D-, 2 no RAM (the net function or a capture holds the shared RAM), 3 the
//                                    SuperVOOC trigger drives D- (also for cancel and selftest; status stays open).
//                                    The load probe is Busy too while that trigger runs (no load on the output).
//                                    op 0 load probe, args duty_pct(1) ms(2): pulses the PA8 test load (TIM1 CH1) for
//                                    ms (<= 200) at duty (<= 95) and answers reason(1) duty(1) ms(2) idle_ma(2s)
//                                    peak_ma(2s) min_vbus_mv(2) vbus_before_mv(2) temp_before_dc(2s) temp_after_dc(2s) pin_high_pct(1,
//                                    PA8 read back during the pulse).
//                                    reason = k2::load::Abort (6 = ran to the end). Needs the confirm flag byte after the
//                                    args (1 = yes); Busy while a trigger or test runs; never drives D+/D-/CC.
//   0x52 UFCS        req op(1) [args]  rsp per op
//                                    The UFCS frame/timing tuner (RAM only, reset at boot, k2/fastcharge/ufcs_tune.hpp) and the 5 V probe
//                                    (k2/fastcharge/ufcs_probe.hpp). Never raises VBUS, never sends a Request, needs no confirm. The field
//                                    indices are k2::ufcs::Field (0..kFieldCount-1, in the kFields table order).
//                                    op 0 status: rsp state(1: 0 idle, 1 running, 2 done) verdict(1) class(1) start(1) blob_len(2)
//                                      nfields(1). start = the ProbeStart code of the last probe op (0 = started).
//                                    op 1 get, args field(1): rsp field(1) value(4) lo(4) hi(4) default(4). BadArg for an unknown field.
//                                    op 2 set, args field(1) value(4): rsp as get after the change. BadArg for an unknown field or a
//                                      value outside [lo, hi]; Busy while a probe or a trigger runs.
//                                    op 3 reset: every field back to its default; rsp as status. Busy while a probe runs.
//                                    op 4 probe: start the probe; rsp as status. Busy while a test, scan, sniff, trigger or probe
//                                      runs; any other refusal (inline, not 5 V, no monitor, bus still resetting) is Ok with the
//                                      ProbeStart code in `start`.
//                                    op 5 stop: abort a running probe (the bus is reset); rsp as status.
//                                    op 6 read, args off(2): rsp off(2) total(2) n(1) data(n), n <= kUfcsChunk (48). The result blob
//                                      (layout in k2/fastcharge/ufcs_probe.hpp: header with verdict, handshake timings, counts, errors, then the
//                                      TX/RX event log), valid at any time and frozen once the probe is done. BadArg for off > total.
//                                    op 7 info [ask(1)]: rsp live(1) + ufcs::Answers (k2/fastcharge/ufcs.hpp): what the last UFCS session's
//                                      information questions brought, per question state, Refuse reason and raw payload. live: 0 = that session
//                                      is over, 1 = it runs, 2 = it was with another charger (no answers follow). Sends nothing without `ask`; ask = n has the
//                                      live session ask the first n questions, each once: 4 = the information ones, 6 = all (Busy without a
//                                      session, in a test, or behind a link reset).
//   0x53 QRTEST      req op(1) [args]  rsp per op
//                                    The QR scan-test rig (k2/ui/ui_qrtest.hpp): a full-screen test QR on the panel for
//                                    phone-camera scan checks. It only draws (read-only for the ports); it needs no confirm.
//                                    op 0 list, args off(2) (default 0): rsp off(2) total(2) n(1) data(n), n <= kQrTestChunk (48):
//                                      the fit table as text lines, computed on the device from the QR capacity table and the
//                                      panel geometry box = (modules + 2*quiet) * px <= 240, one line per row:
//                                      "v13 m69 p3 q4 box231 fit c425 r281" = version, modules, px, quiet, box px, fits,
//                                      byte-L chars, max record B; per (px, quiet) combo (px 3 then 2, quiet 4..1) the largest
//                                      version that fits and the first that does not. BadArg for off > total.
//                                    op 1 show, args version(1) px(1) quiet(1): rsp version(1) px(1) quiet(1). Validates
//                                      version 1..40, px 2..3, quiet 1..4 and refuses BadArg with a reason text in the payload
//                                      when the box does not fit the 240 px panel at that px/quiet. Opens the QrTest page
//                                      (full-screen code, chrome hidden; BACK or op 2 leaves it); Busy when the arena or the
//                                      ports refuse it now (a charger test running).
//                                    op 2 stop: rsp showing(1) = 1 when a test screen was on the stack and is popped now.
//                                    Wrong length BadLength, unknown op BadArg.
// ---- PD Stress (k2/pdstress, docs/features/PD_SPEC_CHECK.md) ---------------------------------------------------------------------------------
//   0x55 PD_STRESS   req op(1) [args]  rsp per op
//                                    The PD renegotiation stress tool. Only advertised PDOs and APDO ranges, never more current than
//                                    advertised, no load, requests capped at the monitor ceiling. Status block (19 bytes): state(1: 0 idle,
//                                    1 waiting to resume after a reboot, 2 running, 3 finished) stop(1: pdstress::Stop) start(1: the
//                                    StartResult of the last start op, 0 = started) seq_idx(1) seq_total(1) seq_cur(1: the Seq id running)
//                                    reboots(1) transitions(2) elapsed_ms(4) score_cp(4: hundredths of a penalty point per 100
//                                    transitions, 0 = ideal) blob_len(2).
//                                    op 0 status: rsp the status block.
//                                    op 1 start, args mask(2) cycles_pct(2) pace(1: 0 per sequence, 1 settled, 2 ready) max_s(2)
//                                      max_trans(2) flags(1: bit0 confirm, required): 0 in a field = the default. rsp the status block.
//                                      NeedConfirm without the flag, BadArg for a pace above 2 or an unknown flag bit, Busy when another
//                                      tool owns the ports; any other refusal (no source list, inline, no monitor, ...) is Ok with the
//                                      StartResult in `start`.
//                                    op 2 read, args off(2): rsp off(2) total(2) n(1) data(n), n <= kPdStressChunk (48). The result blob
//                                      (layout in k2/pdstress/result.hpp: header, per-event points, then the raw per-sequence record).
//                                      BadArg for off > total.
//                                    op 3 stop: the run ends at the next poll with the source released to 5 V; rsp the status block.
//                                      Never refused for a busy port: it is the way out of a run.
// ---- PD Spec Check (k2/pdspec, docs/features/PD_SPEC_CHECK.md) ----------------------------------------------------------------------------
//   0x5A PD_SPEC     req op(1) [args]  rsp per op
//                                    The no-load PD spec check of the attached source: transitions between every pair of
//                                    advertised levels, PPS steps, the keep-alive timers, a Hard Reset and a detach. Only advertised
//                                    levels, never more current than advertised, nothing above the monitor ceiling; every check
//                                    ends with the source back at 5 V. Status block (19 bytes): state(1: 0 idle, 1 running,
//                                    2 finished) stop(1: pdspec::Stop) start(1: the StartResult of the last start op, 0 = started)
//                                    family(1: pdspec::Family running) item(1) items(1) families(1: the mask in force) fails(1)
//                                    passes(1) skips(1) flags(1: bit0 the 5 V restore was not confirmed) score(2: penalty points,
//                                    0 = ideal) elapsed_s(2) blob_len(2) save(1) seen(1).
//                                    op 0 status: rsp the status block.
//                                    op 1 start, args families(1: a bit per pdspec::Family, 0 = all) flags(1: bit0 confirm,
//                                      required) [families_hi(1) cable(1)]. The 5-byte form selects the 1.4 families (the u16 mask
//                                      pdspec kFam*, kFamNew in the high byte: Fixed, PPS, timeouts, reset, detach, AVS, EPR AVS, one
//                                      caps family per PD revision; 0 = all) and the cable the run presents (pdspec kPick*: 0 = the
//                                      default EPR cable, 1 Off, 2 3 A, 3 5 A, 4 EPR, 16 + id a built-in identity, 64 + seq a saved
//                                      clone); the 3-byte form is the old unit mask and the default cable. rsp the status block. NeedConfirm without the flag, BadArg for an unknown family
//                                      bit or flag bit, Busy when another tool owns the ports; any other refusal (no source list,
//                                      inline, self-powered K2, ...) is Ok with the StartResult in `start`.
//                                    op 2 read, args off(2): rsp off(2) total(2) n(1) data(n), n <= kPdSpecChunk (48). The result
//                                      blob (layout in k2/pdspec/result.hpp: header, per-check aggregates, timers, transitions, PPS
//                                      points). BadArg for off > total.
//                                    op 3 stop: the run ends at the next poll with the source released to 5 V; rsp the status block.
//                                      Never refused for a busy port: it is the way out of a run.
//                                    With no run in RAM, op 2 serves the newest saved run (the card's run file, same blob layout).
//                                    op 4 saved, args no(2) off(2): rsp as op 2 from the run file of card no (0 = the newest
//                                      saved run); total 0 when the card keeps none. BadArg for off > total.
//                                    op 5 seen, args no(2): rsp no(2: the card, 0 = no saved run) times(2: how often the saved run's
//                                      outcome was seen, 1 = the run itself, 0 = the card keeps no run) boots(2) uptime_s(4) (the
//                                      last repeat's boot counter and uptime; 0 0 when never repeated) now_boots(2) now_uptime_s(4)
//                                      (the K2's now, so a reader can age the stamp): 16 bytes. Older firmware answers BadArg.
//                                    Status flags bit7: the finished run was not saved whole (its card section or its run file).
//                                    Status bytes 17.. (older firmware sends 17): save(1: 0 none, 1 pending, 2 saved, 3 same
//                                      as the card's saved run: counted, nothing written, 4 summary only: the card has no charger
//                                      test, so only the section is kept, 5 failed, 6 partial: the section only) seen(1: save 3,
//                                      how often the saved run's outcome was seen, saturating at 255; else 0).
// ---- Loop probe (k2/loopprobe, docs/features/LOOP_PROBE.md) -------------------------------------------------------------------------------
//   0x57 LOOP_PROBE  req off(2) [sel(1)] rsp off(2) total(2) n(1) data(n), n <= kLoopProbeChunk (48)
//                                    Read-only: the HID-cable loop probe's last result as its flash file holds it (/lp/last.rec: "LPR",
//                                    version, length u16, CRC-16 u16, then the 399-byte record of k2/loopprobe/loop_probe.hpp).
//                                    total 0 = no result stored. BadArg for off > total. The probe itself starts on the K2 only
//                                    (Tools, Loop probe): its HID port is in the loop, so there is no host to start it.
//                                    sel (optional, 0 = the above): 1 = the Host report file (/lp/host.rec: "LPH", version, length
//                                    u16, CRC-16 u16, then the record of k2/loopprobe/host_report.hpp; total 0 when none is stored or
//                                    the build has K2_HOST_REPORT=0). Any other sel: BadArg.
// ---- Battery efficiency recorder (k2/battery, docs/features/BATTERY_RECORDER.md) ---------------------------------------------------------
//   0x58 BATTERY     req op(1) [args]  rsp per op (pure handler: k2/battery/battery_wire.hpp)
//                                    Status block (40 bytes): state(1: 0 idle, 1 measuring, 2 between the round trip's phases,
//                                    3 done) mode(1: 0 charge, 1 discharge, 2 round trip) wiring(1: 0 same port, 1 moved)
//                                    phases(1) result(1: what this op did: 0 ok, 1 busy, 2 no monitor, 3 bad arg, 4 not now,
//                                    5 no run to continue, 6 not the newest run)
//                                    flags(1: bit0 the last record write failed, bit1 record not written yet, bit2 monitor online,
//                                    bit3 the efficiency is final) id(2) end_ma(2) end_s(2) run_s(4) phase_s(4) uwh_in(4)
//                                    uwh_out(4) uah_in(4) uah_out(4) eff_permille(2: 0xFFFF none; a round trip's discharge
//                                    running = so far) runs_stored(1) next_wiring(1). The run is the one in RAM: running, or the
//                                    last one ended since boot.
//                                    op 0 status. op 1 start, args mode(1) wiring(1). op 2 end the measuring phase by hand.
//                                    op 3 start the discharge now (between). op 4 finish the run wherever it is. op 5 config,
//                                    args end_ma(2) end_s(2) next_wiring(1) (the running run takes the thresholds at once).
//                                    Every one of these answers the status block; a refusal is Ok + the result byte.
//                                    op 6 list: rsp n(1) id(2) x n, newest first.
//                                    op 7 read, args id(2) off(2): rsp off(2) total(2) n(1) data(n), n <= 48; the 246-byte run
//                                    record (k2/battery/battery.hpp); id 0 = the run in RAM; total 0 = no such run.
//                                    op 8 continue, args id(2) (0 = the newest): reopens the newest run's last phase
//                                    (Service::continue_run); answers the status block.
//                                    Wrong length BadLength, unknown op BadArg.
// ---- end PD Stress --------------------------------------------------------------------------------------------------------------
// ---- Power guard: programmable fuse, charge limiter, bench supply (k2/guard) ---------------------------------------------------
//   0x5F GUARD       req op(1) [args]  rsp per op (pure handler: k2/guard/guard_wire.hpp). Little endian; a refusal is Ok + the
//                                    result byte (guard::Res: 0 ok, 1 busy, 2 bad arg, 3 needs the confirm byte, 4 a fuse is
//                                    tripped, 5 no monitor, 6 inline, 7 not on).
//                                    Every status block starts with which(1) result(1) flags(1: bit0 monitor, bit1 a run owns the
//                                    ports, bit2 detached, bit3 latched, bit4 contract) own(1: guard::Own) cut(1: guard::CutState)
//                                    resets(1) cut_ms(2) mv(2) ma(2).
//                                    op 0 status, args which(1: 0 fuse, 1 limiter, 2 supply).
//                                    op 1 fuse arm, args confirm(1) cfg(16: flags fast_pct retries retry_s ov_mv(2) uv_mv(2)
//                                    oc_ma(2) op_dw(2) delay_ms(2) blank_ms(2)); the confirm is for the inline reset and retries.
//                                    op 2 fuse off (clears a trip), op 3 clear a trip and arm again.
//                                    Fuse block (40): state why retries_done bits(bit0 a retry waits, bit1 a reboot ended it,
//                                    bit2 the supply's fuse tripped) cfg(16) trip_mv(2) trip_ma(2) over_ms(2) gap_ms(2).
//                                    op 4 limiter arm, args confirm(1) cfg(20: mwh(4) mah(4) secs(4) tail_ma(2) start_ma(2)
//                                    tail_s(2) flags(1) 0). op 5 limiter off.
//                                    Limiter block (52): on why peak 0 cfg(20) uwh(4) uah(4) secs(4) tail_ms(4).
//                                    op 6 supply on or a new setpoint, args confirm(1) mv(2) ma(2); arms the host lease.
//                                    op 7 supply off (5 V, then detach).
//                                    Supply block (56): state mode end pos type trip epr 0 set_mv set_ma goal_mv req_mv trim_mv
//                                    walk_mv requests settle_ms step lo hi level_ma ov_mv oc_ma trip_mv trip_ma over_ms gap_ms.
//                                    op 8 trace, args first(1): rsp n(1) trip(1: 1-based, 0 none) k(1) { mv(2) ma(2) dt_ms(2) } x k:
//                                    the samples around the last trip.
//   0x32 FC          req op(1) [args] [args]  rsp state proto fail scan_flags scan_step target_mv(2) vbus_mv(2)
//                                    num_results(1) { proto outcome mv(2) } x num_results
//                                    op 0 status; op 1 reset (to 5 V, then passive idle);
//                                    op 2 scan, arg flags(1); op 3 trigger, args proto(1) mv(2) flags(1).
//                                    Scan and trigger answer Busy while the SuperVOOC trigger (op 5) runs.
//                                    flags bit0 = confirm (needed by the scan and above 5000 mV, else
//                                    BadArg), bit1 = override the PD-contract / load guard (never a
//                                    confirmation); other bits BadArg. A guard refusal answers BadArg
//                                    --- vooc-monitor (k2/vooc-detect) ---
//                                    op 4 vooc, args page(1) [on(1)]: the inline VOOC monitor (passive, never drives;
//                                      k2/fastcharge/vooc_decode.hpp), not the FC block. on = 0 / 1 switches it first
//                                      (RAM only). page 0: flags(1: bit0 enabled, bit1 running, bit2 session active,
//                                      bit3 handshake, bit4 paused: data traffic, bit5 stalled) sessions(2) wakes(2)
//                                      partials(2) edges(4) frames(4) pairs(4) hs_pairs(1) ident(1) ident_reply(2)
//                                      r82_last(2) r82_min(2) r82_max(2) r82_n(2) p82_last_us(4) p82_mean_us(4) p82_n(2)
//                                      ncmds(1) other(2) storms(2) storm_edges(2) storm_ms(2) retry_ms(4) stall_cmd(1)
//                                      stall_n(2) = 57 bytes; reply words 0xFFFF = none; storms = edge-storm guard
//                                      trips since boot (monitor and sniff), storm_edges / storm_ms = the last trip's
//                                      window, retry_ms = the pause left; stall_cmd / stall_n = the trailing run of one
//                                      command whose reply stayed silent (bit5 once stall_n reaches vooc::kStallPolls).
//                                      page 1 / 2: n(1) { cmd(1) count(2) last(2) } x n, rows 0-7 / 8-15.
//                                      Other pages or on > 1 BadArg, wrong length BadLength. Busy only for the on / off
//                                      switch while the SuperVOOC trigger (op 5) runs; the read is never Busy.
//                                    --- end vooc-monitor ---
//                                    --- svooc-trigger ---
//                                    op 5 svooc, the guarded no-load SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp),
//                                      not the FC block. Sub-ops:
//                                      [5, 0, 0]             status: the summary;
//                                      [5, 0, 1]             status page 1, the timing diagnostics (15 bytes):
//                                                            stall_us(4) stall_at_ms(2, ms after the wake)
//                                                            stall_stage(1, k2::stage::Id, k2/core/stage_meter.hpp)
//                                                            stall_ticked_ms(2, the ms clock's advance meanwhile: far
//                                                            below stall_us / 1000 = interrupts were masked), then
//                                                            who let D- go after the replies since the wake:
//                                                            rel_timer rel_loop rel_edge (u16 each, saturate);
//                                      [5, 0, 2]             status page 2, the 0x86 asks (4 + 5 n bytes, n at most 8):
//                                                            profile(1, svooc::Profile: 0 fixed, 1 phone, 2 probe)
//                                                            ceiling_word(2, the highest 0x86 word the adapter went on
//                                                            under; 100 mA per count, 0 = none; the K2's own ask, not a
//                                                            measured or drawn current) n(1), then n x { t_ms(2, ms since
//                                                            the wake) word(2) polls_after(1, saturates at 255: the 82
//                                                            polls on the script after the ask) };
//                                                            other pages BadArg;
//                                      [5, 1, flags, cap_s]  start: flags carry kFcConfirm (none: NeedConfirm) and
//                                                            may carry kSvoocUsbA (bit 2: the operator waives the
//                                                            far-sink refusal for a legacy A port, svooc_run.hpp),
//                                                            kSvoocPhone (bit 3: the phone profile) or kSvoocProbe
//                                                            (bit 4: the ceiling-probe profile), never both;
//                                                            other bits BadArg; cap_s 0 = 20 s, 1..20 (more: BadArg);
//                                                            a refused start answers Busy with the summary (its
//                                                            refusal byte says why); an accepted one arms the lease;
//                                      [5, 1, flags, cap_s, i86_first, i86_esc, r82, vtarget_lo, vtarget_hi, esc_at_s]
//                                                            the same start with the responder's operator parameters
//                                                            (svooc_script.hpp Params; the profile flags above apply; the
//                                                            4-byte request is this one
//                                                            with i86 5 / 5, r82 0x51, vtarget 0, esc_at 0). Any other
//                                                            length: BadLength. Values are clamped by the firmware, not
//                                                            refused: i86 1..0x23, r82 0..0x7E, vtarget_mv 0 (off) or
//                                                            at most 11000, esc_at_s at most 20 (0 = no escape);
//                                      [5, 2]                stop (reason "stopped"), then the summary;
//                                      [5, 3, from_lo, from_hi]  the run's command>reply pairs from index `from`.
//                                      Summary (54 bytes; the first 36 are the original summary): stage refusal abort tries flags(bit0 accepted, bit1 exit
//                                      checked, bit2 exit ok, bit3 D- driven now, bit4 USB-A waiver in use) phase
//                                      off_run last_cmd (u8 each) commands replies missed cut partials pairs_total
//                                      (u16 each) pairs_kept(1, saturates at 255: the log reply has the real count)
//                                      cap_ms elapsed_ms vbus_start_mv vbus_max_mv vbus_exit_mv ibus_max_ma (u16 each),
//                                      contract_start contract_end (u8 each, svooc::Contract), inline_cause (u8,
//                                      pd::InlineCause behind a refusal "inline mode" or an abort "sink appeared").
//                                      Appended (36..44): i86_first(1) i86_esc(1) r82(1) vtarget_mv(2) esc_at_s(1), the
//                                      effective (clamped) responder parameters, then escape(1, svooc::Escape: 0 off,
//                                      1 armed, 2 sent, 3 adapter sent 0x86 next, 4 it did not) and escape_t_ms(2, when
//                                      the 0x07F went out, ms since the wake).
//                                      Appended (45..53), diagnostics: edges(2, the edge words the ISR handed the
//                                      wire since the wake, saturates) last_edge_ms(2, when the last one came, ms since
//                                      the wake) poll_gap_max_ms(2, the longest main-loop gap while the lines were held)
//                                      rec_edges(2) rec_end(1, edges::End: 0 recording, 1 full, 2 idle, 3 detach,
//                                      4 timeout, 5 cancel, 6 storm, 7 released: another tool took the RAM, so the
//                                      wire's counters and the pair log are gone too), the run's Black Box edge recording.
//                                      Log reply: kept(2) from(2) n(1) { cmd(1) word(2) t_ms(2) vbus_mv(2) } x n, at
//                                      most 7 rows per page; kept is the pair count of the latest wake (up to 512);
//                                      word 0xFFFF = not answered; t_ms = the command's start, ms since that wake;
//                                      vbus_mv = the monitor sample when the pair closed (0 = none). `from` at or past
//                                      kept answers an empty page (n = 0), not an error. Wrong length BadLength,
//                                      unknown sub-op or status page BadArg (pages 0..2 exist).
//                                    --- end svooc-trigger ---
//   0x21 ADC_RAW     req -            rsp ok(1) all(10 x u16) scan(7 x u16)
//                                    all = one-shot raw counts of ADC channels 0..7, 16, 17;
//                                    scan = the 100-sweep averages in slot order aux cc1 cc2 dp dm
//                                    ntc vref. Both are raw 12-bit counts, no scaling.
//   0x22 RIPPLE      req [code(1)]    rsp code(1) period_ns(4) count(2) min(2) max(2) mean(2)
//                                    code = ADC sample-time code 0..7 (default 0, fastest); the K2
//                                    captures `count` single-channel samples of PA1 and then
//                                    streams them as frames (cmd 0x8B, same seq, status 0):
//                                      A6 4B 8B seq 00 len | offset(2) | samples (<= 28 x u16)
//                                    offset = index of the first sample in the frame.
//                                    A failed capture answers Busy and sends no frames.
#pragma once
#include <array>
#include <bit>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <span>
#include <string_view>
#include "k2/battery/battery_wire.hpp"
#include "k2/guard/guard_wire.hpp"
#include "k2/core/bootinfo.hpp"
#include "k2/core/change_events.hpp"
#include "k2/core/fs_maint.hpp"
#include "k2/core/build_config.h"
#include "k2/core/lease.hpp"
#include "k2/core/mcu_heat.hpp"
#include "k2/core/memstat.hpp"
#include "k2/core/port_cable.hpp"
#include "k2/core/stop.hpp"
#include "k2/pd/cc_probe.hpp"
#include "k2/pd/ra_probe.hpp"
#include "k2/drivers/eeprom_calc.hpp"
#include "k2/chargertest/charger_test.hpp"
#include "k2/chargertest/ct_cable.hpp"
#include "k2/pd/cable_full.hpp"
#include "k2/pd/emk_learn.hpp"
#include "k2/pd/emk_quirk.hpp"
#include "k2/pd/pd_limiter.hpp"
#if K2_OPPO_PROBE
#include "k2/pd/oppo_probe.hpp"
#endif
#include "k2/core/stage_meter.hpp"
#include "k2/fastcharge/edge_guard.hpp"
#include "k2/fastcharge/svooc_run.hpp"
#include "k2/fastcharge/svooc_wire.hpp"
#include "k2/fastcharge/ufcs_tune.hpp"
#include "k2/fastcharge/vooc_decode.hpp"
#include "k2/ui/ui_qrtest.hpp"
#include "k2/ui/settings_wire.hpp"

namespace k2::remote {

constexpr size_t kFrameSize = 64;
constexpr uint8_t kReqMagic0 = 0xA5, kReqMagic1 = 0x4B;
constexpr uint8_t kRspMagic0 = 0xA6, kRspMagic1 = 0x4B;
constexpr size_t kReqHeader = 5;
constexpr size_t kRspHeader = 6;
constexpr size_t kMaxReqPayload = kFrameSize - kReqHeader;   // 59
constexpr size_t kMaxRspPayload = kFrameSize - kRspHeader;   // 58
inline constexpr uint8_t kIdentifyOpExt = 3;   // IdentifyDevice op: the second status part (IdentifyProgress)
inline constexpr uint8_t kRereadAnswers = 9, kRereadEvery = 10;   // PdReread ops: the source's answers, a start that asks every question
constexpr uint8_t kProtoVersion = 1;
constexpr size_t kPingGitLen = 24;   // NUL padded; fits "<7-char hash>-dirty" and a tag-describe string

constexpr uint16_t kMinPressMs = 30;      // must outlast the 20 ms debounce
constexpr uint16_t kMaxPressMs = 10000;
constexpr size_t kMaxPdos = 11;   // 7 SPR + 4 EPR positions, matches pd::kMaxPdos
constexpr size_t kMaxVdos = 6;

// The single table of request ids. kCmdIds lists every id once; the static_assert below fails the
// build when two commands share a value, so an id collision between branches cannot slip through.
enum class Cmd : uint8_t {
    Ping = 1, Button = 2, GetState = 3, GetPdos = 4, GetEmarker = 5,
    Action = 6, SetPage = 7, Reboot = 8, Log = 9, Screenshot = 10,
    DebugLink = 0x25,   // debug: 1 = hold the link attached, 0 = detached (until the next Rescan); 2, 3: lab inputs (Backend)
    DebugPdos = 0x20,   // debug: load N synthetic PDOs, 0 clears
    AdcRaw = 0x21, Ripple = 0x22,
    DebugPdMsg = 0x23,  // debug: feed one PD message to the receive path: sop, header, data objects
    DebugCcMatrix = 0x26, // debug: set the CC switch matrix PC13/14/15 (bit0 PC13, bit1 PC14, bit2 PC15)
    DebugVconn = 0x27,    // debug: [op] 0 status, 1 send VCONN_Swap (K2 takes the VCONN role), 2 VCONN off -> VconnSnapshot
    DebugEprInfo = 0x28,  // debug: [op] 0 status, 1 ask EPR_Get_Source_Cap (gated on the EPR bit), 2 ask regardless -> EprInfoSnapshot
    DebugLcd = 0x29,      // debug: LCD DMA state, no payload -> LcdSnapshot; [1, page, flags] -> LoopSnapshot (main-loop stalls); [2, 0, flags] -> StageSnapshot; [3, op, flags] -> FlashSnapshot (flash stats reset, bench; kFlashOp*; K2_DIAG_CMDS=1, else UnknownCmd)
    DebugCcProbe = 0x2A,  // debug (K2_DIAG_CMDS=1, else UnknownCmd): [sw0, pc, ms u16 (, modes u16)] hold a SWITCHES0 value on a waiting charger, sample CC -> see encode_cc_probe
    Events = 0x10,        // change events: [op] 0 status, 1 arm / keepalive, 2 off -> [on, seq, was_on, bits]; pushes A8 4B change reports (k2/core/change_events.hpp)
    CdcStream = 0x2C,     // the CDC port's binary stream and text log tap, driven over HID: [0] status, [1, mask, hz u16, history] start, [2] stop (prints its stats lines on CDC), [3, on] log tap -> [err, mask, log_on, session] (k2/core/shell_hw.hpp)
    DebugEeprom = 0x2B,   // lab-only 24Cxx dump (K2_EEPROM_READ): [0, bus] probe -> [bus, ack_mask, dev7, 4 x 4 sample bytes]; [1, bus, abytes, sel, off u16, len <= 32] read -> [err, off u16, n, n bytes]; (K2_EEPROM_CAL_CLEAR) [2, 12 expected bytes] compare-and-swap clear of the calibration trims -> [err, flags, before[12], after[12]]; (K2_EEPROM_WRITE) [3, off u16, expected[16], next[16]] compare-and-swap of one aligned page -> [err, flags, before[16], after[16]] (k2/drivers/eeprom_calc.hpp)
    GetIdentity = 0x24, // source identity: VID/PID/bcd, SVIDs, vendor and Apple model
    DfuEnter = 0x30,    // needs kDfuMagic as payload
    FactoryWipe = 0x33, // erase the file system and our own legacy pages, then DFU; needs kFactoryWipeMagic, see above
    FlashDump = 0x34,   // read-only window into 0x080E0000..0x08100000, see above
    BootInfo = 0x35,    // how this boot decided its mode: K2B1 text and first-seconds samples, see above
    Memory = 0x36,      // memory readout: stacks, static RAM, littlefs volume, firmware image -> memstat::Snapshot (see encode_memory)
    Power = 0x37,       // idle power: backlight, dim / off timeouts, forced state and AHB divider -> PowerSnapshot (see the 0x37 block)
    Settings = 0x38,    // every K2 Settings row: read all / write one by id (k2/ui/settings_wire.hpp), see the 0x38 block
    // Active PD (wave 2C). Every one of them is refused inline; a request above 5 V needs the
    // confirm flag (Status::NeedConfirm without it). Ids 0x31/0x32 belong to DebugFault/Fc.
    IdentifyDevice = 0x40,  // [op] 0 status, 1 start, 2 start (same as 1; the inline refusal has no confirm) -> IdentifySnapshot;
                            // 3 status, second part: [ok_mask u16, skipped_mask u16, dual_role, sink_ext_len, sink_ext bytes]
    PdRequest = 0x41,       // [pos, flags (bit0 confirm, bit1 over-load lab-only), mv u16, ma u16] -> [pd::Err] or, for a Busy refusal, [pd::Err::Busy, pd::BusyWhy]
    PdReset = 0x42,         // optional [flags]: bit0 confirm, bit1 inline lab-only (kPdFlagResetInline, needs bit0; refused while a charger test runs) -> [pd::Err]
    PdTriggerStatus = 0x43, // -> PdTriggerSnapshot
    PdRelease = 0x44,       // back to 5 V (Request PDO 1)
    PdMatch = 0x45,         // passive wants-vs-offers verdict -> MatchSnapshot (see encode_match)
    UsbLink = 0x46,         // USB / Thunderbolt link classified from sniffed PD -> UsbLinkSnapshot (see encode_usb_link)
    PdReread = 0x47,        // [op, mask] source-cap re-read: 0 status, 1 start, 2 abort (releases the lab attach whoever made it; Busy = a run or a far sink owns the line, nothing changed), 3 sink-cap-ext mode, ..., 8 Rd glitch of mask x 10 ms, 9 the source's answers, 10 a start that asks every question -> RereadInfo (see above)
    PdAttach = 0x48,        // [target_mv u16] [target_ma u16] [flags] [cable u8, optional: core/port_cable.hpp; absent = keep] [seq u16, only and always with cable = kSaved: a saved clone, BadArg with a zero err byte when the id names none] -> PdTriggerSnapshot (the reply to a cable change may come before the attach: poll PD_TRIGGER_STATUS); mv 0 = 5000 mV; a level that no offer has, or above the unit's request ceiling (36 V INA226, 48 V INA228/237), is refused: 5 V held, result = not offered; flags bit0 = confirm (needed above 5000 mV); refused inline / busy = status + err byte [+ pd::BusyWhy of a Busy]
    PdHandback = 0x49,      // optional [flags]: bit0 confirm (kPdFlagConfirm) -> [HandbackVerdict]; lab hand-back, arms the automatic one early (see k2/core/handback.hpp)
    AppleRead = 0x4A,       // lab-only Apple charger readout (SVID 0x05AC, k2/pd/apple_readout.hpp): [op] 0 status, 1 arm + re-request the current contract -> AppleReadInfo; a refusal carries its pd::AppleRefusal as the one-byte payload
    Stop = 0x4B,            // no payload, no confirm (the safe direction): cancel a charger test, stop FC with the measured 5 V release, release PD, disarm a spoof -> [active mask (k2/core/stop.hpp), vbus_mv i32 LE, fc_release_busy]
    OppoProbe = 0x4D,       // lab-only OPPO / OnePlus probe (SVID 0x22D9, k2/pd/oppo_probe.hpp): [0, part] status, [1, flags, steps, 4 x u32 challenge] start, [2] stop -> encode_oppo part; [3, flags, mv u16, ma u16] request an advertised point -> [err, why, pos, mv u16, ma u16]; a refusal carries its pd::oppo::Refusal
    PdLimit = 0x4E,         // PD limiter (k2/pd/pd_limiter.hpp), inline: [0] status, [1, limit_mw u32 LE] arm, [2] off, [3, lim_pack] arm per kind -> encode_pd_limit; [4] the armed config (lim_pack); a refusal carries its pd::LimRefusal
    PdDetach = 0x4F,        // -> [pd::CmdDetach, t_ms u32, vbus_mv u16], a refusal = Busy + [pd::CmdDetach] (see above)
    Lease = 0x4C,           // [0] status, or [1, seconds u16 LE] set the length (0 = default 30 s, max 600) -> [armed, left_s u16 LE, length_s u16 LE, ended] (k2/core/lease.hpp)
    DebugFault = 0x31,  // debug: provoke a CPU fault, needs kFaultMagic + kind
    Fc = 0x32,          // active fast-charge trigger, see the layout above
    Store = 0x60,       // flash store: list / save e-marker / save log, see kStore* below (the saves: Busy while a run or an FC release owns the link)
    EmLib = 0x61,       // saved-cable library: list / get / save / delete / rename / spoof, see kEm* below
    Cards = 0x62,       // charger report cards: list / get (chunked) / rename / delete, see kCards* below (rename, delete: Ok + [kCardsErrBusy] while a run or an FC release owns the link)
    Twin = 0x63,        // device twins: list / get / predict / learn / rename / delete / run / status / result / usb / cancel, see kTw* below and k2/twin/wire.hpp
    Lab = 0x51,         // lab probes: PA8 load pulse, see the layout above
    CableR = 0x50,      // retired in 1.4 (passive cable resistance): reserved, never reused; not in kCmdIds, answers UnknownCmd
    Ufcs = 0x52,        // UFCS tuner and 5 V probe (k2/fastcharge/ufcs_tune.hpp, k2/fastcharge/ufcs_probe.hpp), see the layout above
    QRTest = 0x53,      // QR scan-test rig (k2/ui/ui_qrtest.hpp): fit table, full-screen test QR, stop; see the layout above
    BlackBox = 0x70,    // PD black box ring: read / clear / freeze / status, see the layout above
    TransCap = 0x71,    // transition capture: arm / trigger / status / read, see the layout above
    Diagnose = 0x72,    // Black Box diagnosis (read-only): status / line / finding, see the layout above
    TraceHid = 0x73,    // Black Box ring pushed over HID: stop / start / keepalive / status, see the layout above
    ChargerTest = 0x0B, // read-only RAM charger-suite metadata / paged results
    ChargerUnits = 0x0C, // [n, unit...] the units of the next charger run, in order (charger_test::Unit); n = 0 = default order.
                         // Busy while a run is active, BadArg for an unknown unit or a duplicate. Reset to default by every START.
    ChargerCable = 0x0D, // [kind, seq(2)] the cable identity of the next START (k2/chargertest/ct_cable.hpp); no payload reads it back.
    ChargerHunt = 0x0E,  // [slot] read-only: the evidence of one refused 6 A hunt row (charger_test::HuntEvidence), see kHuntSlotBytes.
    ChargerSweep = 0x0F, // [on(1)] the PPS deep sweep of the next charger run (off at the Light and Medium levels, on
                         // at Deep; this knob overrides the level's choice; an Options flag, not an algorithm bit - bit 31 of the draft selection in CHARGER_TEST schema 2).
                         // No payload reads it back.
                         // Busy while a run is active.
    ChargerAvsSweep = 0x54, // [on(1)] the AVS deep sweep of the next charger run (off at Light and Medium, on at Deep; an Options flag
                         // next to the PPS sweep's, journaled in the meta record). rsp [on(1)]. Busy while a run is active.
    PdStress = 0x55,        // PD Stress: status / start / result (chunked) / stop, see the layout above (0x54 is the AVS sweep)
    ChargerScpSweep = 0x5E, // [on(1)] the SCP deep sweep of the next charger run (off at Light and Medium, on at Deep; an Options flag,
                         // journaled; draft selection bit 27 in CHARGER_TEST schema 2). rsp [on(1)]. Busy while a run is active.
    EmarkerProbe = 0x56,    // optional [vconn_pc]: the silent-cable-chip probe, raw ADC samples only -> see encode_ra_probe (k2/pd/ra_probe.hpp); a refusal = Busy + [raprobe::Refusal], a bad argument = BadArg + [raprobe::ArgError]
    LoopProbe = 0x57,       // off(2): the loop probe's stored result file, chunked, see the layout above
    Guard = 0x5F,           // power guard: fuse / charge limiter / bench supply, see the layout above (k2/guard)
    Battery = 0x58,         // battery efficiency recorder: status / start / end / next / finish / config / list / read / continue, see above
    ChargerSvoocCap = 0x59, // [] reads, [mode(1)] sets (0 off, 1 on, 2 USB-A) the SuperVOOC ceiling stage of the next charger run (opt-in,
                         // an Options flag, not journaled). rsp [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2)]: the latest
                         // run's stage result (svooc_ceiling::End, the refusal or abort behind it, asks made, the highest 0x86 word
                         // kept going, 100 mA per count: what the K2 claimed, never a drawn current; then the highest VBUS the
                         // trigger saw and the adapter's last edge after the wake, appended 2026-11-15 for End::Stopped "stopped
                         // at"), then [ident]: the VOOC family's ident command (0xA8 / 0xAC / 0xA6) the run's detection row heard,
                         // 0 = none (appended 2026-11-15), then [oppo_cable(1), oppo_auth(2)]: reserved, sent 0 since 2026-12-29 (the
                         // VOOC family wears no cable identity; older firmware reported it here). The stage runs at Medium and Deep
                         // (the OPPO test; Light detects only). Set: Busy while a run is active, BadArg > 2.
    PdSpec = 0x5A,          // PD Spec Check: status / start / result (chunked) / stop, see the layout above
    ChargerLevel = 0x5B,    // [level(1)] the level of the next charger run (charger_test::Level: 0 Medium, 1 Light, 2 Deep; with_level
                         // also sets both deep-sweep flags: on for Deep, off otherwise). rsp [level]. Read back in CHARGER_TEST schema 2,
                         // draft selection bits 28..29. Busy while a run is active, BadArg above 2.
    ChargerSweepDepth = 0x5D,   // [] reads, [depth(1)] sets the deep-sweep step of the next charger run (ctsweep::Depth: 0 100 mV,
                         // 1 200 mV, 3 20 mV; 2 Phone retired 2026-12-19). rsp [depth]. Busy while a run is active, BadArg for 2 and from 4 up.
    MiCableAuth = 0x5C,     // Xiaomi cable-side auth config (k2/pd/emk_spoof.hpp MiAuthCfg): [0] reads, [1, on, key, trailing u32 LE, half, reply, payload]
                         // sets (on/key/half/reply/payload bounded). rsp [on, key, trailing u32 LE, half, reply, payload]. Lab-only: while a
                         // spoof is armed, an SOP' 0x27170104 is answered (reply 0: cmd 0x...105, reply 1: mirrored 0x...204) with a HMAC-SHA256
                         // half of the challenge (payload 0) or the raw session seed seed[key] (payload 1).
                         // Sub-ops [2] (read) and [3, key] (set, BadArg >= 10) manage phone-side sink key: rsp [sink_key, kKeyCount, kHasPrivKeys].
};

inline constexpr Cmd kCmdIds[] = {
    Cmd::Ping, Cmd::Button, Cmd::GetState, Cmd::GetPdos, Cmd::GetEmarker, Cmd::Action,
    Cmd::SetPage, Cmd::Reboot, Cmd::Log, Cmd::Screenshot, Cmd::DebugPdos, Cmd::AdcRaw,
    Cmd::Ripple, Cmd::DfuEnter, Cmd::FactoryWipe, Cmd::FlashDump, Cmd::DebugFault, Cmd::Fc, Cmd::DebugLink, Cmd::DebugPdMsg, Cmd::DebugCcMatrix, Cmd::DebugVconn,
    Cmd::DebugEprInfo, Cmd::DebugLcd, Cmd::DebugCcProbe, Cmd::DebugEeprom,
    Cmd::GetIdentity, Cmd::IdentifyDevice, Cmd::PdRequest, Cmd::PdReset, Cmd::PdTriggerStatus, Cmd::PdRelease, Cmd::PdMatch, Cmd::UsbLink, Cmd::PdReread,
    Cmd::PdAttach, Cmd::PdHandback, Cmd::AppleRead, Cmd::Stop, Cmd::Lease, Cmd::OppoProbe, Cmd::PdDetach,
    Cmd::Lab, Cmd::Ufcs, Cmd::QRTest, Cmd::Store, Cmd::EmLib, Cmd::Cards, Cmd::Twin, Cmd::BlackBox, Cmd::TransCap, Cmd::ChargerTest,
    Cmd::ChargerUnits, Cmd::ChargerCable, Cmd::ChargerHunt, Cmd::ChargerSweep, Cmd::ChargerAvsSweep, Cmd::BootInfo, Cmd::Memory, Cmd::Power,
    Cmd::PdStress, Cmd::EmarkerProbe, Cmd::LoopProbe, Cmd::Diagnose, Cmd::TraceHid, Cmd::Battery, Cmd::ChargerSvoocCap,
    Cmd::PdSpec, Cmd::ChargerLevel, Cmd::MiCableAuth, Cmd::PdLimit, Cmd::ChargerSweepDepth,
    Cmd::Settings, Cmd::CdcStream, Cmd::ChargerScpSweep, Cmd::Events, Cmd::Guard,
};

constexpr bool cmd_ids_unique() {
    for (size_t i = 0; i < sizeof kCmdIds / sizeof kCmdIds[0]; ++i)
        for (size_t j = i + 1; j < sizeof kCmdIds / sizeof kCmdIds[0]; ++j)
            if (kCmdIds[i] == kCmdIds[j]) return false;
    return true;
}
static_assert(cmd_ids_unique(), "two remote commands share one request id");

// ACTION ids (k2::Action in ui_types.hpp: 1 PdRescan, 2 EmarkerScan, 3 EnergyReset, 4 FcScan, 5 FcReset, 6 Identify).
// An action that can raise the output above 5 V or drive D+/D- needs the confirm byte on the remote path, the way the
// screen needs Review + two released OK presses: today that is FcScan (the QC handshake walks the output up). The others
// never raise VBUS: PdRescan is passive inline / a Get_Source_Cap on a live contract / Rd presented on a dark port (a wake), EmarkerScan injects VCONN on CC (refused
// inline), Identify is a PD message (refused inline), EnergyReset and FcReset only clear state or lower the output.
// The dispatcher and Remote::action both ask this one function.
constexpr uint8_t kActionFcScan = 4;
constexpr bool action_needs_confirm(uint8_t id) { return id == kActionFcScan; }
// 7 TwinSave (K2_TWIN, Link > Sink "Save as twin"): saves the device record the K2 holds; with none it asks the device inline,
// which resets the link: without the confirm byte that answers NeedConfirm (Remote::action), never a reset.
constexpr uint8_t kActionTwinSave = 7;
// 8 LinkReset: the place pages' "Reset & re-read" (Ui::link_reset). Like the K2 row it needs the confirm byte only where the
// K2 asks for the second press (an inline Hard Reset): NeedConfirm then; otherwise Ok + [Ui::LinkResetResult].
constexpr uint8_t kActionLinkReset = 8;
constexpr uint8_t kLinkResetNeedConfirm = 2;   // Ui::LinkResetResult::NeedConfirm (static_assert in remote.cpp)
// 9 EprRead: Link > Charger "Ask for 5A/EPR offers" (Ui::present_cable with the built-in EPR 50V 5A): Ok + [Ui::PresentResult]
// (0 started, 1 comeback: the K2 reboots, 2 inline, 3 busy, 4 refused). Inline nothing is sent; the outcome is the page's toast
// and the pdos read after it.
constexpr uint8_t kActionEprRead = 9;

constexpr uint8_t kPdFlagConfirm = 1 << 0;
// Lab-only (k2_remote `pd request --over-load`, never the UI / WebHID / charger test): lift the inline
// refusal while the far sink is a passive load - no PD message from it this attach (pd::over_load_allowed).
constexpr uint8_t kPdFlagOverLoad = 1 << 1;
constexpr uint8_t kPdFlagResetInline = 1 << 1;   // Cmd::PdReset only: lab-only Hard Reset while a live sink is attached inline (needs kPdFlagConfirm too; see pd::lab_reset_verdict)

constexpr uint32_t kFaultMagic = 0x4D4F4F42;  // "BOOM" little endian
constexpr uint32_t kDfuMagic = 0x21554644;   // "DFU!" little endian: the DFU_ENTER confirmation
constexpr uint32_t kFactoryWipeMagic = 0x45504957;   // "WIPE" little endian: the FACTORY_WIPE confirmation

// FLASH_DUMP window: the pre-existing device storage, read only. The response is addr(4) len(1) data.
constexpr uint32_t kFlashDumpBase = 0x080E0000, kFlashDumpEnd = 0x08100000;
constexpr size_t kFlashDumpMax = 48;
static_assert(5 + kFlashDumpMax <= kMaxRspPayload);

// BOOT_INFO: the reply header is part(1) off(2) total(2) n(1); part 0 carries text bytes, part 1 carries 9-byte samples.
constexpr uint8_t kBootInfoText = 0, kBootInfoSamplePart = 1;
constexpr size_t kBootInfoChunk = 48, kBootInfoSamples = 5, kBootInfoSampleBytes = 9;
static_assert(6 + kBootInfoChunk <= kMaxRspPayload);
static_assert(setwire::kReplyLen <= kMaxRspPayload);
static_assert(6 + kBootInfoSamples * kBootInfoSampleBytes <= kMaxRspPayload);


// FC op codes (first payload byte of Cmd::Fc).
constexpr uint8_t kFcStatus = 0, kFcReset = 1, kFcScan = 2, kFcTrigger = 3;
// An FC op against the ports' owners (Remote::fc_cmd, the shell's fc reset): a reset is refused while a charger test runs (it
// used to cancel the run; stop is the explicit cancel), a stuck 5 V release still takes it; other ops but status wait for any owner.
constexpr bool fc_refused(uint8_t op, bool test_running, bool ports_busy) {
    if (op == kFcStatus) return false;
    return op == kFcReset ? test_running : ports_busy;
}
constexpr uint8_t kFcProtoCount = 11;         // fc::Proto: Qc2 .. Vivo
constexpr uint16_t kFcSafeMv = 5000;          // above this a request needs the confirm flag
constexpr uint8_t kFcConfirm = 1;             // flags bit0: the voltage (above 5 V, and the scan) is confirmed
constexpr uint8_t kFcAllowInline = 2;         // flags bit1: override the PD-contract / load guard
constexpr uint8_t kFcFlagMask = kFcConfirm | kFcAllowInline;
constexpr size_t kFcMaxResults = 7;
static_assert(10 + 4 * kFcMaxResults <= kMaxRspPayload);
// --- vooc-monitor (k2/vooc-detect): FC op 4, the inline VOOC monitor summary (layout above) ---
constexpr uint8_t kFcVooc = 4;
constexpr uint8_t kVoocPages = 3;             // 0 summary, 1 / 2 command rows
constexpr size_t kVoocRowsPerPage = 8;
constexpr size_t kVoocSummaryBytes = 57;
static_assert(kVoocSummaryBytes <= kMaxRspPayload && 1 + 5 * kVoocRowsPerPage <= kMaxRspPayload);
static_assert((kVoocPages - 1) * kVoocRowsPerPage >= vooc::kMaxCmds);
struct VoocSnapshot {
    bool enabled = false, running = false;
    vooc::Summary s{};
    edges::GuardInfo guard{};
};
// --- end vooc-monitor ---
// --- svooc-trigger: FC op 5, the guarded no-load SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp, layout above) ---
constexpr uint8_t kFcSvooc = 5;
constexpr uint8_t kSvoocStatus = 0, kSvoocStart = 1, kSvoocStop = 2, kSvoocLog = 3;
constexpr uint8_t kSvoocUsbA = 4;             // start flags bit2: waive the far-sink refusal (legacy A port, no PD anywhere)
constexpr uint8_t kSvoocPhone = 8;            // start flags bit3: answer like a phone (svooc::Profile::Phone: ramp, escapes, moving 0x82)
constexpr uint8_t kSvoocProbe = 16;           // start flags bit4: the ceiling probe (svooc::Profile::Probe: 0x86 ladder); not with bit3
constexpr uint8_t kSvoocStartMask = kFcConfirm | kSvoocUsbA | kSvoocPhone | kSvoocProbe;
constexpr uint8_t kSvoocCapMaxS = svooc::kCapMs / 1000;   // 20
constexpr size_t kSvoocRowsPerPage = 7;
constexpr size_t kSvoocRowBytes = 7;
constexpr size_t kSvoocLogHeader = 5;
constexpr size_t kSvoocSummaryBase = 36;      // the summary's original part
constexpr size_t kSvoocSummaryBytes = 54;     // base + the operator parameters and the escape outcome (9 bytes) + diagnostics (9)
constexpr size_t kSvoocStartExtBytes = 10;    // the extended start request, op 5 / 1 with the responder parameters
static_assert(kSvoocSummaryBytes <= kMaxRspPayload && kSvoocLogHeader + kSvoocRowBytes * kSvoocRowsPerPage <= kMaxRspPayload);
static_assert(svooc::kLogPairs <= 0xFFFF);
struct SvoocSnapshot {
    svooc::Stage stage = svooc::Stage::Idle;
    svooc::Report report{};
    svooc::Phase phase = svooc::Phase::Ident;
    uint8_t off_run = 0;
    bool driving = false;
    svooc::Log log{};
    svooc::Params params{};                         // the effective (clamped) responder parameters
    svooc::Escape escape = svooc::Escape::Off;
    uint32_t escape_t_ms = 0;
    std::array<svooc::Responder::Ask, svooc::kAsksMax> asks{};   // status page 2: every 0x86 the responder answered
    uint8_t n_asks = 0;
    uint16_t ceiling_word = 0;                      // the highest ask the adapter went on under (100 mA per count; 0 = none)
    uint16_t rec_edges = 0;                         // the run's Black Box edge recording: edges kept (dpsniff::Status)
    uint8_t rec_end = 0;                            // and how it ended (edges::End; 0 = still recording)
    stage::Worst stall{};                           // status page 1: the main loop's worst stage since the wake
    uint32_t rel_timer = 0, rel_loop = 0, rel_edge = 0;   // and who let D- go after the replies
};
constexpr size_t kSvoocTimingBytes = 15;      // status page 1
constexpr size_t kSvoocAskBytes = 5, kSvoocAsksHeader = 4;   // status page 2: header + n x ask
static_assert(kSvoocAsksHeader + kSvoocAskBytes * svooc::kAsksMax <= kMaxRspPayload);
// --- end svooc-trigger ---

// Store op codes (first payload byte of Cmd::Store). The request is [op] for list / save-emarker /
// save-log. Op 2 (erase of the native pages) is retired: it answers BadArg. save-emarker saves the
// inline cable into the saved-cable library (same as EmLib save). The response (always Status::Ok
// once the request parsed) is StoreInfo, 8 bytes: [err, count, flags, slot, log_len u16, bank,
// native]; err is k2::store::Err (0 = Ok), count the saved cables, slot the new cable number (low byte).
constexpr uint8_t kStoreList = 0, kStoreSaveEmarker = 1, kStoreSaveLog = 3;
// kStoreFlagCut: the cable save-emarker just stored answered more than a clone holds, the rest were left out.
constexpr uint8_t kStoreFlagSingle = 1, kStoreFlagForeign = 2, kStoreFlagLog = 4, kStoreFlagCut = 8;
// Op 4 (reclaim, freed the run for the old volume grow) is retired with the single 0x080CB000 volume: it answers BadArg.
// Op 5 scrub (k2/core/fs_maint.hpp scrub(): both stores repacked, dirty free blocks erased; Busy while the ports are busy)
// rsp [ok, erased u16, merged, dups, tmps, used u16, total u16]: 10 bytes. Op 6 check, read-only (any time):
// rsp [ok, floor_ok, used u16, total u16, then cards and saved cables: files, records u16, bad, blocks]: 16 bytes.
constexpr uint8_t kStoreScrub = 5, kStoreCheck = 6;
using FsScrubInfo = fsmaint::Scrub;
using FsCheckInfo = fsmaint::Check;
constexpr size_t kFsScrubBytes = 10, kFsCheckBytes = 16;
// Op 7 put (k2/core/fs_put.hpp, `k2_remote fs put`): [7, 0] begin, [7, 1, off u32, bytes] chunk, [7, 2, total u32, path]
// commit. rsp [err] (k2::fsput::Err). Busy while a run or tool owns the link or the stores' work area is leased.
constexpr uint8_t kStorePut = 7, kPutBegin = 0, kPutChunk = 1, kPutCommit = 2;
// Op 8 read-log (`k2_remote store read-log`): [8, off u16] -> off(2) total(2) n(1) data(n), the saved log snapshot (/log.txt,
// written by save-log) from byte off, n <= kStoreLogChunk; total 0 = none. Read-only, any time.
constexpr uint8_t kStoreReadLog = 8;
constexpr size_t kStoreLogChunk = 48;
static_assert(5 + kStoreLogChunk <= kMaxRspPayload);
// CARDS op codes (first payload byte of Cmd::Cards); the layouts are in k2/chargertest/report_card_remote.hpp, which
// src/core/remote.cpp checks against these. Delete needs the trailing 1; rename takes a 1..20 byte name.
inline constexpr uint8_t kCardsList = 0, kCardsGet = 1, kCardsRename = 2, kCardsDelete = 3;
inline constexpr uint8_t kCardsSetId = 4;   // [4, no u16, vid u16, pid u16]: fills a card saved without a charger VID/PID
inline constexpr uint8_t kCardsSteps = 5;   // [5, no u16, chunk u8]: chunked per-step blob (48 B chunks)
inline constexpr uint8_t kCardsTag = 6;     // [6, no u16]: the card's list sidecar (PDO list, charger id, cable class); LIST [0, offset, flags] names the leads, flags bit0 every list of a charger
inline constexpr uint8_t kCardsDeep = 7;    // [7, no u16, chunk u8]: chunked Deep block (48 B chunks, as kCardsSteps)
inline constexpr uint8_t kCardsProv = 8;    // [8, no u16, part u8]: provenance of the test (0) or the PD Spec section (1): build, cable seen, spoof name
inline constexpr uint8_t kCardsIdent = 9;   // [9, no u16]: the charger's Discover Identity record of the test (outcome, ACK VDOs)
inline constexpr uint8_t kCardsMerge = 10;  // [10, src u16, dst u16, 1]: card src into card dst (Store::merge_into); the trailing 1 confirms
inline constexpr uint8_t kCardsErrBusy = 5;   // Ok + [kCardsErrBusy]: a rename / delete while a run or an FC release owns the link (report_card::remote::kErrBusy)
inline constexpr size_t kCardsNameMax = 20, kCardsChunks = 6;   // 250 bytes / 48 = 5.2 -> 6 chunks (v10 payload; report_card::remote::kChunks, static_asserted in remote.cpp)

// EMLIB op codes (first payload byte of Cmd::EmLib), the saved-cable library of k2/pd/emlib.hpp. Every
// response starts with err (k2::emlib::Err: 0 Ok, 1 Full, 2 Invalid, 3 NotFound, 4 Flash, 5 Exists;
// 6 = kEmErrInline, a live sink refuses a spoof). Cables are numbered 1..9999 ("seq", u16 LE).
//   LIST    req [0, start]          rsp [err, total, n, seq u16 * n]   (n <= kEmListMax, from index start)
//   GET     req [1, seq u16]        rsp [err, seq u16, name(24, NUL padded), vid u16, pid u16]
//   SAVE    req [2]                 rsp [err, seq u16, existed, updated, cut]   saves the cable last read (e-marker scan),
//           with its full read when one was made of this cable: updated 1 = its saved entry took the read, cut = the
//           cable's answers past the eighth that were left out (older firmware: the first four bytes only)
//   DELETE  req [3, seq u16, 1]     rsp [err]                     the trailing 1 is the confirmation
//   (SAVE, DELETE, RENAME and LEARN save are refused with status Busy + [kEmErrBusy] while a charger test or an FC
//   release owns the link: the flash is shared with the test's own card save)
//   RENAME  req [4, seq u16, name]  rsp [err, seq u16]            name 1..24 chars of [A-Za-z0-9 -_.]
//   SPOOF   req [5, 0]              rsp [err, active, requests u16, replies u16, seq u16, built-in id + 1] (9 bytes; 8 before)  status
//           req [5, 1, seq u16]     arm that cable;  req [5, 2]   disarm (same response)
//           req [5, 3, id]          arm a built-in cable (emrec::builtin_cable ids: 0 generic 5 A/20 V, 1 EPR 50V 5A,
//                                   2 Xiaomi 6A, 4 OnePlus 100W, 8 Lenovo 135W, 9 Lenovo 140W, 10 Lenovo 150W,
//                                   11 Lenovo 170W; 3 is the retired OnePlus 100W (mag) and arms 4; 5, 6 and 7,
//                                   removed sniffed identities, arm 1); an id past 11 is BadArg
//   LEARN   (blocks: a run takes seconds; refused with kEmErrBusy while a PD tool is active)
//           req [6, 0]              rsp summary (k2::emk_learn::kSummaryBytes = 20, bytes 13..16 are the answered
//                                   tail, 17..18 the read tail, 19 the pull-down verdict; absent on older firmware): the last run, outcome 0 = none yet
//           req [6, 1, options]     run: powers the cable in the bottom port (VCONN) and replays Discover Identity /
//                                   SVIDs / Modes and the seeds; options = [flags (bit0 sweep, bit1 confirm inline),
//                                   nseeds <= 4, seed * nseeds], a seed = svid u16, cmd 0..31, nvdo 0..6, vdo u32 * nvdo,
//                                   or a raw seed = header hi u16, 0xFF, nvdo 0..6, header lo u16, vdo u32 * nvdo (the VDM
//                                   header word is sent exactly); the options are at most k2::emk_learn::kOptionsMax = 57 bytes
//                                   rsp summary (outcome 1 learned, 2 no identity, 3 aborted)
//           req [6, 2, i]           transcript entry i of the last run, rsp k2::emk_learn::encode_entry ([3] past the end);
//                                   req [6, 2, i, first] the same from word `first` of its request-then-reply word list: an
//                                   entry can be bigger than a response (up to 65 bytes), so the host asks again from the words it has
//           req [6, 3]              save the last learned clone with its extra replies, rsp [err, seq u16, existed]
//   UNMATCHED req [7, i]            the messages an armed fake cable received and nothing answered, newest first:
//           i 255 -> [err, total u16, held]; i 0..3 -> that plus sop (1 SOP', 2 SOP''), n, header u16, words (u32 LE);
//           an i past the held entries -> [3]
//   RECORD  req [8, seq u16, off u16] rsp [err, total u16, bytes from off]   the stored record (k2/pd/emlib.hpp: K2E1, or
//           K2E2 with the quirk rows), read a chunk at a time until off reaches total
constexpr uint8_t kEmList = 0, kEmGet = 1, kEmSave = 2, kEmDelete = 3, kEmRename = 4, kEmSpoof = 5, kEmLearn = 6, kEmUnmatched = 7,
                  kEmRecord = 8;
constexpr uint8_t kEmLearnStatus = 0, kEmLearnRun = 1, kEmLearnEntry = 2, kEmLearnSave = 3;
static_assert(2 + k2::emk_learn::kOptionsMax <= kMaxReqPayload);                          // [op, sub-op, options] is one request frame
static_assert(2 * ((kMaxRspPayload - 9) / 4) >= 2 * k2::emk_learn::kMaxObjs);              // any entry comes in at most two responses
constexpr uint8_t kEmSpoofStatus = 0, kEmSpoofArm = 1, kEmSpoofDisarm = 2, kEmSpoofBuiltin = 3;
constexpr uint8_t kEmErrInline = 6;
constexpr uint8_t kEmErrBusy = 7;  // active negotiation/scan/test refuses an arm, disarm remains explicit
constexpr size_t kEmListMax = (kMaxRspPayload - 3) / 2;   // 27 numbers per LIST response
constexpr size_t kEmNameMax = 24;
// TWIN op codes (first payload byte of Cmd::Twin), the device twins of k2/twin/library.hpp. The response layouts are in
// k2/twin/wire.hpp; every response starts with err (twin::Err, or kTwErr* for what the library cannot say).
//   LIST    [0]                  GET     [1, seq, part]      PREDICT [2, seq]            (the charger now on CC, no transmission)
//   LEARN   [3, how, flags, name...]   how 0 = from Identify, 1 = from a sniffed Request; flags bit0 = dry run (no save)
//   RENAME  [4, seq, name...]    DELETE  [5, seq, 1]         RUN     [6, flags, n, seq * n]  flags bit0 = confirm, n 0 = all
//   STATUS  [7]                  RESULT  [8, seq]            USB     [9, seq, which]  which 0 declared, 1 observed
//   CANCEL  [10]                 -> [err, was_running]
//   IMPORT  [12, slot, part, bytes...]   a made-up twin from a host-built record: slot 0 = a new number, 1..kTwMax replaces that one;
//                                part = index (48 bytes each, the last may be shorter) | 0x80 on the last part, which decodes the whole
//                                record and saves it -> [err, seq, info]; the parts before it answer [0, 0, 0]
//   INLINE  [11, sub, ...]       the inline interrogation: sub 0 STATUS [11, 0], 1 START [11, 1, flags, name...] flags bit0 dry,
//                                bit1 confirm; 2 ABORT [11, 2]; 3 ANSWERS [11, 3, part] part 0..3 (k2/twin/wire.hpp)
// Writes (LEARN without the dry bit, RENAME, DELETE, RUN, INLINE START, IMPORT) answer Busy + [kTwErrBusy] while a run, a test or an FC
// release owns the link; RUN and INLINE START without the confirm bit answer NeedConfirm (a run changes the contract, an
// interrogation resets the link twice); an accepted RUN arms the HID lease (it holds the output above 5 V).
constexpr uint8_t kTwList = 0, kTwGet = 1, kTwPredict = 2, kTwLearn = 3, kTwRename = 4, kTwDelete = 5, kTwRun = 6, kTwStatus = 7,
                  kTwResult = 8, kTwUsb = 9, kTwCancel = 10, kTwInline = 11, kTwImport = 12;
constexpr uint8_t kTwImportLast = 0x80;   // twin::wire::kImportLast
constexpr size_t kTwFileMax = 129;        // twin::kMaxFileBytes: the longest record
constexpr size_t kTwImportChunk = 48;     // twin::wire::kChunk: a part that is not the last carries exactly this many record bytes
constexpr uint8_t kTwIqStatus = 0, kTwIqStart = 1, kTwIqAbort = 2, kTwIqAnswers = 3;
constexpr uint8_t kTwIqDry = 1, kTwIqConfirm = 2, kTwIqSpoof = 4, kTwIqParts = 5;
constexpr size_t kTwIqSpoofHead = 6;   // [kTwInline, kTwIqStart, flags, kind, id u16]: with the spoof bit the name starts here
constexpr uint8_t kTwErrBusy = 7;     // twin::wire::kErrBusy
constexpr uint8_t kTwRunConfirm = 1, kTwLearnDry = 1;
constexpr size_t kTwNameMax = 24;     // twin::kNameMax (static_asserted in remote.cpp)
constexpr size_t kTwMax = 12;         // twin::kCapacity (twin numbers are 1..kTwMax)
constexpr size_t kTwParts = 3;        // GET parts (twin::wire::kMaxParts)
// BLACKBOX op codes (first payload byte of Cmd::BlackBox); match k2::pdtrace::kOp*.
constexpr uint8_t kBbRead = 0, kBbClear = 1, kBbFreeze = 2, kBbStatus = 3, kBbCapList = 4, kBbCapRead = 5, kBbCapClear = 6;
// TRANSCAP op codes (first payload byte of Cmd::TransCap); the status response is kTcStatusBytes long.
constexpr uint8_t kTcStatus = 0, kTcArm = 1, kTcTrigger = 2, kTcDisarm = 3, kTcSave = 4, kTcLive = 5, kTcList = 6,
                  kTcStored = 7, kTcClear = 8;
constexpr size_t kTcStatusBytes = 38;      // 26 before the tag (run_id .. flags); readers take 26 from older firmware
constexpr size_t kTcListEntry = 11;   // seq(4) run_id(4) step(2) reason(1)
// CDC_STREAM (Cmd::CdcStream): ops, the stream kinds (k2::dbg::Mask bits), the reply and its err codes. The stream itself flows
// on the CDC port, so the host opens the port (DTR) first: without that session a start or a log-on answers kCdcErrNoPort.
constexpr uint8_t kCdcStatus = 0, kCdcStart = 1, kCdcStop = 2, kCdcLog = 3;
constexpr uint8_t kCdcMaskAll = 15;
constexpr uint16_t kCdcMaxHz = 100;
constexpr size_t kCdcRspBytes = 4;   // [err, running mask, log_on, session]
constexpr uint8_t kCdcErrNone = 0, kCdcErrNoPort = 1, kCdcErrRunning = 2, kCdcErrNotRunning = 3;
// TRACE_HID op codes (first payload byte of Cmd::TraceHid); the response is kThRspBytes long for every op.
constexpr uint8_t kThStop = 0, kThStart = 1, kThKeepalive = 2, kThStatus = 3;
constexpr uint8_t kThFlagAll = 0x01;   // start: from the oldest ring record
constexpr size_t kThRspBytes = 13;     // state(1) reports(4) records(4) lost(4)
static_assert(kThRspBytes <= kMaxRspPayload);
// LAB op codes (first payload byte of Cmd::Lab).
constexpr uint8_t kLabLoad = 0;
constexpr uint8_t kLabSniff = 1;   // D+/D- edge capture: sub-op cancel 0, arm 1, status 2, selftest 3 (needs confirm)
// Listen attach (k2::pd::Listen): a forced detach first (Rd off until VBUS < 0.8 V or 1.5 s), then Rd on, Auto-CRC off, passive
// receive of SOP/SOP'/SOP'', nothing transmitted. Request [2, sub] with sub stop 0 / status 2, or [2, 1, secs, port] to start
// (secs 1..30, port 0 auto / 1 top / 2 bottom), optionally with a fifth flags byte: bit 0 = no detach (Rd on at once, for a source that
// is already mid-negotiation); other bits are refused.
// Reply: state u8 (0 idle, 1 listening, 2 dropping Rd for the detach), end u8 (pd::ListenEnd of the last window), secs u8, left_s u8, frames u16, port u8.
// A refused start answers Busy with one byte, a pd::ListenRefusal.
constexpr uint8_t kLabListen = 2;
// Legacy timing knobs of the charger test (charger_test::LegacyKnob): [3, knob] reads, [3, knob, value u32 LE] sets (RAM only, the constants
// again at boot; a value outside 0..60000 ms, or a Hold under the capture floor, is BadArg; chain_level takes 0..2, accp_exit and sweep_early 0 or 1). Reply: knob u8, value u32 LE (the value now in force).
constexpr uint8_t kLabTune = 3;

// UFCS op codes (first payload byte of Cmd::Ufcs); the read reply header is off(2) total(2) n(1).
constexpr uint8_t kUfcsStatus = 0, kUfcsGet = 1, kUfcsSet = 2, kUfcsReset = 3, kUfcsProbe = 4, kUfcsStop = 5, kUfcsRead = 6,
                  kUfcsInfo = 7;
constexpr size_t kUfcsChunk = 48, kUfcsFieldBytes = 17;
static_assert(5 + kUfcsChunk <= kMaxRspPayload);
static_assert(kUfcsFieldBytes <= kMaxRspPayload);
// ---- PD Stress ----
// PD_STRESS op codes (first payload byte of Cmd::PdStress); the read reply header is off(2) total(2) n(1).
constexpr uint8_t kPdStressStatus = 0, kPdStressStart = 1, kPdStressRead = 2, kPdStressStop = 3;
constexpr size_t kPdStressChunk = 48, kPdStressStatusBytes = 19, kPdStressStartArgs = 11;   // start payload: op + 10 bytes of options
constexpr uint8_t kPdStressFlagMask = kPdFlagConfirm;   // the start flags this protocol knows
static_assert(5 + kPdStressChunk <= kMaxRspPayload);
// ---- end PD Stress ----
// ---- PD Spec Check ----
// PD_SPEC op codes (first payload byte of Cmd::PdSpec); the read reply header is off(2) total(2) n(1).
constexpr uint8_t kPdSpecStatus = 0, kPdSpecStart = 1, kPdSpecRead = 2, kPdSpecStop = 3;
constexpr uint8_t kPdSpecSaved = 4;                      // read the saved run of a card: no(2: 0 = the newest) off(2)
constexpr uint8_t kPdSpecSeen = 5;                       // the seen record of a card's saved run: no(2: 0 = the newest)
constexpr size_t kPdSpecSeenBytes = 16;
constexpr uint8_t kPdSpecFlagSaveFailed = 1 << 7;        // status flags bit7: the finished run's section or run file was not saved
constexpr size_t kPdSpecChunk = 48, kPdSpecStatusBytes = 19, kPdSpecStartArgs = 3;   // start payload: op families flags
constexpr size_t kPdSpecStartArgsX = 5;                  // the 1.4 form: op families flags families_hi cable
constexpr uint16_t kPdSpecFamilyMaskX = 0x9FFF;          // pdspec::kFamAll (checked where the engine is seen)
constexpr uint8_t kPdSpecFlagFull20 = 1 << 1;         // PPS 20 mV over the whole APDO window (pdspec::kOptFull20), not the fine zones
constexpr uint8_t kPdSpecFlagPhone = 1 << 3;          // PPS 20 mV over the zones plus 6.6-11 V and 13.6-21 V (pdspec::kOptPhone); Full20 wins
constexpr uint8_t kPdSpecFlagUnlocks = 1 << 4;       // judge every unlock in turn: the plain cable, the EPR spoof, the Xiaomi 6 A cable (pdspec::kOptUnlocks)
// start flag bit2 is retired (was any-list; never reused, BadArg). Status flags bit2 = held at the list warning; a second START goes past it.
constexpr uint8_t kPdSpecFlagMask = kPdFlagConfirm | kPdSpecFlagFull20 | kPdSpecFlagPhone | kPdSpecFlagUnlocks;   // the start flags this protocol knows
constexpr uint8_t kPdSpecFamilyMask = 0x3F;           // pdspec::kAllFamilies (six families; checked where the engine is seen)
static_assert(5 + kPdSpecChunk <= kMaxRspPayload);
// ---- end PD Spec Check ----
// LOOP_PROBE read reply: off(2) total(2) n(1) data(n).
constexpr size_t kLoopProbeChunk = 48;
static_assert(5 + kLoopProbeChunk <= kMaxRspPayload);
// QRTEST op codes (first payload byte of Cmd::QrTest); the list reply header is off(2) total(2) n(1).
constexpr uint8_t kQrTestList = 0, kQrTestShow = 1, kQrTestStop = 2;
constexpr size_t kQrTestChunk = 48;
static_assert(5 + kQrTestChunk <= kMaxRspPayload);

constexpr uint8_t kCmdScreenData = 0x8A;     // stream frames of a screenshot (not a request id)
constexpr uint8_t kShotFlagLast = 0x01;      // last chunk of a strip
constexpr uint8_t kShotFlagAbort = 0x80;     // capture aborted, no more frames
constexpr uint8_t kShotFormatRle565 = 1;
constexpr size_t kShotChunk = kMaxRspPayload - 2;   // RLE bytes per stream frame (56)

constexpr uint8_t kCmdRippleData = 0x8B;     // stream frames of a ripple capture
constexpr size_t kRippleChunk = (kMaxRspPayload - 2) / 2;   // samples per stream frame (28)
constexpr size_t kAdcRawAll = 10, kAdcScanSlots = 7;

enum class Status : uint8_t { Ok = 0, UnknownCmd = 1, BadLength = 2, BadArg = 3, Busy = 4, NeedConfirm = 5 };

// The reply for an action the UI declined to run (a charger test or an FC release owns the ports, a negotiation is
// in flight): Busy with no payload, never NeedConfirm - NeedConfirm means "add the confirm byte" and only the
// confirm check (action_needs_confirm) answers it. A host that retried with confirm after a busy refusal would get nothing new.
constexpr Status action_start_status(bool started) { return started ? Status::Ok : Status::Busy; }

enum class ParseError : uint8_t {
    None,
    TooShort,    // fewer bytes than a header
    BadMagic,    // not ours (log echo, bootloader frame, noise): never answered
    Truncated,   // header promises more payload than was received
    Oversize,    // payload length above kMaxReqPayload
};

struct ParseResult {
    ParseError error = ParseError::None;
    uint8_t cmd = 0;
    uint8_t seq = 0;
    std::span<const uint8_t> payload{};
    bool header_valid = false;   // cmd/seq are meaningful (magic matched, header complete)
};

ParseResult parse_request(std::span<const uint8_t> raw);

// Writes a 64-byte response into `out` (zero padded). A payload above kMaxRspPayload is cut.
// Returns the number of meaningful bytes (header + payload).
size_t build_response(std::span<uint8_t, kFrameSize> out, uint8_t cmd, uint8_t seq, Status status,
                      std::span<const uint8_t> payload = {});

// Plain data handed over by the firmware (or a test fake) so the encoder needs no hardware.
struct PingInfo {
    uint32_t uptime_ms = 0;
    std::string_view git{};
    std::string_view version{};
    std::uint8_t accelerometer_id = 0;
    std::uint8_t monitor_chip = 0;
    bool minor_valid = false;
    std::uint8_t minor = 0;
    std::uint32_t serial = 0;   // k2::device_serial; after the hardware bytes, so older clients do not see it
};

struct ChargerTestSnapshot {
    uint32_t run_id = 0, revision = 0;
    uint8_t state = 0, reason = 0, current = 0;
    std::span<const charger_test::Step> steps{};
    charger_test::Evidence evidence{};
    uint32_t configured = charger_test::kAllAlgorithms;
    uint8_t stage = 0;
    uint8_t cursor = 0;    // setup list cursor, saturates at 15 (wire: high nibble of the PDO-count byte)
    uint8_t resumed = 0;   // times this run was resumed after a reboot (the wire saturates at 3)
    ctsweep::View sweep{}; // the finished sweep rows; a sweep row's wire detail byte is its recorded point count
    charger_test::Level level = charger_test::Level::Medium;   // the run in hand's level (wire: run_selected bits 28..29)
    uint8_t interlude = 0;           // charger_test::Interlude: what the K2 does between two rows (the screen's name, not index())
    ctsweep::Live sweep_live{};      // the sweep row in flight (Runner::sweep_live): the now record's range position and setpoint
    bool dark = false;               // the run's charger went dark (HandoverOutcome::Dark; wire: run_selected bit 27)
};
inline ChargerTestSnapshot charger_test_snapshot(const charger_test::Runner& r,
                                                 uint32_t configured = charger_test::kAllAlgorithms, uint8_t stage = 0, uint8_t cursor = 0) {
    return {r.run_id(), r.revision(), static_cast<uint8_t>(r.state()),
            static_cast<uint8_t>(r.reason()), static_cast<uint8_t>(r.index()), r.steps(), r.evidence(), configured, stage, cursor,
            r.resumed(), r.sweep_view(), r.level(), static_cast<uint8_t>(r.interlude()), r.sweep_live(),
            r.handover().outcome == charger_test::HandoverOutcome::Dark};
}
constexpr uint8_t kChargerTestSchema = 1;
constexpr size_t kChargerTestHeader = 15, kChargerTestRow = 16, kChargerTestPage = 2;
constexpr uint8_t kChargerTestSchema2 = 2;
constexpr size_t kChargerTestHeader2 = 42, kChargerTestPage2 = 1;
static_assert(kChargerTestHeader + kChargerTestRow * kChargerTestPage <= kMaxRspPayload);
static_assert(kChargerTestHeader2 + kChargerTestRow * kChargerTestPage2 <= kMaxRspPayload);
size_t charger_test_count(const ChargerTestSnapshot&, uint8_t schema);

// The charger-test view (`0x0B req [3]`): the chrome of the wizard and the run screens that the schema-2 reply has no room for.
// Plain data the firmware fills from the resident session and, while the page is on screen, from the page itself; the
// words in `message` are the footer's, character for character. `rows` and `message` are page things: 0 and empty with no page
// (kCtViewOnScreen clear). Timers saturate at 65535. The reply is kChargerTestViewFixed bytes plus message_len (<= 27).
constexpr uint8_t kChargerTestViewReq = 3;
constexpr size_t kChargerTestViewFixed = 30, kChargerTestViewMessage = 27;
static_assert(kChargerTestViewFixed + kChargerTestViewMessage <= kMaxRspPayload);
constexpr uint16_t kCtViewOnScreen = 1u << 0,       // the page is on screen (rows and message are live)
                   kCtViewConfirming = 1u << 1,     // the START confirm window is open
                   kCtViewConfirmReattach = 1u << 2,   // ... and it announces the planned re-attach
                   kCtViewSelfSupplied = 1u << 3,   // the K2 runs on the measured port
                   kCtViewResumePending = 1u << 4,  // a journaled run waits to resume
                   kCtViewAutoResume = 1u << 5,     // ... and resumes by itself once VBUS is steady
                   kCtViewGateReady = 1u << 6,      // the resume gate is open (VBUS held steady)
                   kCtViewResumeHeld = 1u << 7,     // BACK or an unarmable identity: no Rd is presented until OK asks again
                   kCtViewBehindCable = 1u << 8,    // the Ra guard says the charger sits behind a cable
                   kCtViewResumeRd = 1u << 9,       // the resume presented the Rd and waits for the charger
                   kCtViewWaitPaused = 1u << 10,    // Waiting: the Rd is off between the two attempts
                   kCtViewWaitRetry = 1u << 11,     // Waiting: the second attempt is running
                   kCtViewArmedIsPick = 1u << 12,   // the identity the Spoof tool armed is the one the Cable step has picked
                   kCtViewRmdoValid = 1u << 13,     // `rmdo` holds the live source's Revision message
                   kCtViewCableArmed = 1u << 14,    // some identity is armed (the ARMED / CURR pills exist)
                   kCtViewLegacyShown = 1u << 15;   // Settings > Huawei/Samsung is on: FCP, SCP, AFC are in the tests (clear = hidden, the default)
struct ChargerTestView {
    uint8_t stage = 0, cursor = 0, rows = 0;
    uint16_t flags = 0;
    uint16_t confirm_left_ms = 0, wait_elapsed_ms = 0, wait_total_ms = 0, run_elapsed_s = 0;
    uint16_t card_no = 0;
    uint8_t delta_n = 0;
    uint16_t delta_runs = 0;
    uint8_t runnable = 0, skipped = 0, refusal = 0;   // the Review preview (Summary): units that run / skip, why START is refused
    uint16_t refusal_mv = 0;
    uint16_t pps_points = 0, avs_points = 0;          // the deep sweeps' point counts for the source in hand (0 = line hidden)
    uint8_t topology = 0, run_guard = 0;              // raguard::Topology as the guard reads it now / the run's journal byte
    uint8_t rmdo = 0;                                  // the live source's RMDO revision nibbles (major << 4 | minor), valid per flag
    std::array<char, kChargerTestViewMessage> message{};
    uint8_t message_len = 0;
};
size_t encode_charger_test_view(std::span<uint8_t> out, const ChargerTestView&);
// `0x0B req [4, flags]` START and `[5]` CANCEL (see the command table above).
constexpr uint8_t kChargerTestStartReq = 4, kChargerTestCancelReq = 5;
// `0x0B req [10]`: what the Running screen names right now. `current` (index) is the next unit's first row inside an interlude (the
// identity probe, the SVOOC ceiling), so the reader needs the interlude's own words. rsp interlude(1)
// (charger_test::Interlude, 0 = a row is running) what(1) pos(1) mv(2) (reserved, 0: the retired PD spec stage's point) then the name, the rest of the frame (at most
// step_label::kInterludeCells characters; empty for 0). An older firmware answers BadArg: the reader keeps the index.
constexpr uint8_t kChargerTestNowReq = 10;
constexpr size_t kChargerTestNowFixed = 5;
size_t encode_charger_test_now(std::span<uint8_t> out, const ChargerTestSnapshot&);
// `0x0B req [6, off]`: the PD spec section of the run in hand (a Deep run on a K2_PDSPEC build), see the command table. The result's
// wire form (specsec::to_wire, 3 + 4 x 27 bytes) in chunks: rsp run_id(4) total(1) off(1) n(1) data(n). `[7, off]` is the same
// chunked read of the detail form (specsec::to_detail_wire, 8 x 27 bytes: limit lo/hi, count, a, b per check): two forms because total
// and off are one byte each and the two do not fit together. An older firmware answers [7] with BadLength: the cells have no detail.
constexpr uint8_t kChargerTestSpecReq = 6, kChargerTestSpecDetailReq = 7;
// `[8, off_lo, off_hi]`: the spec rows file in chunks of 48: rsp run_id(4) total(2) off(2) n(1) data(n) (total and off are 16 bit: the file
// is up to about 4 KB).
constexpr uint8_t kChargerTestSpecRowsReq = 8;
constexpr size_t kCtSpecRowsHeader = 9;
// `[9, off_lo, off_hi]`: each PPS / AVS range's own spec cells (specsec::apdo_stream_byte: the count, then 134 bytes per range), the
// same reply layout as [8]. total 0 = none (no range measured, a run before them).
constexpr uint8_t kChargerTestSpecApdoReq = 9;
// `[11, off]`: the detail of the cells after specsec::kCellsV2 (the caps power rules; specsec::to_detail_tail_wire, 8 bytes per cell), the
// same chunked reply as [7]: the head form stays 28 cells so that total and off keep one byte. An older firmware answers BadArg.
constexpr uint8_t kChargerTestSpecDetailTailReq = 11;
constexpr size_t kCtSpecChunk = 48, kCtSpecHeader = 7;
static_assert(kCtSpecHeader + kCtSpecChunk <= kMaxRspPayload && kCtSpecRowsHeader + kCtSpecChunk <= kMaxRspPayload);
size_t encode_charger_test_spec(std::span<uint8_t> out, const ChargerTestSnapshot&, uint8_t form, uint8_t off);
constexpr uint8_t kCtStartConfirm = 1u << 0,    // required: the START raises the output
                  kCtStartAllTests = 1u << 1;   // the "All tests" preset before the START (ct_start.py's pick); bit2 is retired (was any-list), never reused
constexpr uint8_t kCtStartAccepted = 0, kCtStartRefused = 1;
constexpr size_t kChargerTestStartLen = 4;
struct ChargerTestStartReply {
    Status status = Status::Ok;   // Busy: the session is held (run, wait, resume, a remote START pending), no payload
    uint8_t result = kCtStartAccepted, reason = 0;   // reason: charger_test::Reason of an immediate refusal
    uint16_t refusal_mv = 0;
};
// What CANCEL stopped (ChargerTestSession::Stopped, value for value).
constexpr uint8_t kCtStopNothing = 0, kCtStopRun = 1, kCtStopWait = 2, kCtStopConfirm = 3, kCtStopRefusal = 4, kCtStopResume = 5;
struct StateInfo {
    uint8_t page = 0, active_cc = 0, spec_rev = 0, num_pdos = 0, pd_valid = 0;
    uint8_t chip = 0, pm_online = 0, log_on = 0;
    int32_t vbus_mv = 0, current_ma = 0, power_mw = 0, energy_mwh = 0;
    uint16_t dp_mv = 0, dm_mv = 0, cc1_mv = 0, cc2_mv = 0, aux_mv = 0;   // analog front end
    int16_t temp_deci_c = 0;  // board NTC
    int16_t mcu_temp_deci_c = 0;   // internal die sensor, valid when adc_flags bit3
    uint8_t fc = 0;           // fastcharge::Protocol
    uint8_t adc_flags = 0;    // bit0 reading valid, bit1 NTC valid, bit2 NTC calibrated, bit3 MCU temp valid
    uint8_t link_flags = 0;   // kLink* bits: charger data stale / waiting (kLinkWaiting = re-attached, no caps yet, OR a charger waiting for a sink per the Rp-trace classifier), inline, cable stale / scanned, crossed CC / flip hint, no PD this attach (kLinkNoPd, the settled verdict; the why rides the existing pd_valid/caps fields)
    uint32_t age_s = 0;       // seconds since the charger was unplugged (0 while live)
    uint32_t cable_age_s = 0; // seconds since the e-marker scan
    uint32_t reset_flags = 0; // CRM CTRLSTS reset flags of this boot (bits 26..31: PIN POR SW IWDG WWDG LPWR)
    uint8_t inline_cause = 0; // pd::InlineCause of the inline latch (0 = none / not inline), appended after reset_flags
    uint8_t survey_flags = 0, survey_resolved = 0, survey_planned = 0;   // survey::state(): bit0 running, bit1 auto read due, bit2 kStateCableKept3a, bit7 kStatePdDetached; fields done / asked
};
// In StateInfo::adc_flags, above the reading bits: the "K2 is hot" warning is on; its input is the lab reading of DebugLink op 3
// (mcu_temp_deci_c stays the sensor's). An older firmware leaves both 0.
constexpr uint8_t kStateMcuHot = 0x10, kStateMcuInjected = 0x20;
constexpr uint8_t kStateOver6a = 0x40, kStateOver10a = 0x80;   // the current warnings (k2/core/current_warn.hpp); an older firmware leaves both 0
constexpr uint8_t kStatePdDetached = 0x80;   // in StateInfo::survey_flags (link_flags is full): detached by `pd detach`
constexpr uint8_t kStateCableKept3a = 0x04;  // there too: asked as a 5 A cable, the charger kept 3 A on this attach
constexpr uint8_t kLinkStale = 1 << 0, kLinkWaiting = 1 << 1, kLinkInline = 1 << 2,
                  kLinkCableStale = 1 << 3, kLinkCableScanned = 1 << 4,
                  kLinkCrossed = 1 << 5,    // crossed CC through the K2 (pd::Link::cc_cross == Crossed): flip one cable
                  kLinkFlipHint = 1 << 6,   // Rp-vs-Ra on one line, nothing on the other (cc_cross == Hint): "Flip a cable?"
                  kLinkNoPd = 1 << 7;       // the settled "PD present" verdict is None this attach (ROADMAP 2026-11-10, Row C)
// GET_STATE part 1 (session): the chrome and the derived session facts the screens show (Ui::Session, field for field).
// sel = 0xFF and count = 0 when the page has no list; open_cc_mv = 0xFFFF when there is no standby reading.
constexpr size_t kSessionLen = 33;
struct SessionInfo {
    int32_t mah = 0;
    uint32_t elapsed_s = 0;
    uint8_t proto_kind = 0;
    uint16_t limit_ma = 0, max_mv = 0, typec_ma = 0;
    uint8_t busy = 0, fc_release = 0, topology = 0, wait_kind = 0, pd_none_why = 0;
    uint16_t open_cc_mv = 0xFFFF;
    uint8_t depth = 0;
    std::array<uint8_t, 3> stack{0xFF, 0xFF, 0xFF};
    uint8_t sub = 0, sel = 0xFF, count = 0, home_window = 0, flags = 0;
    uint8_t pc_link = 0;   // pclink::State: none / power / host / shell
    uint8_t ring_target = 0;   // the ring overlay aims at this ring::Pos + 1; 0 = no overlay
};
size_t encode_session(std::span<uint8_t> out, const SessionInfo&);
// GET_STATE part 2 (diag): the counters the Diag page prints. poll_gap_max_ms is the longest main-loop gap since the last
// [USB] heartbeat line (the driver zeroes it there), exactly what the page shows.
// The loop byte is the HID-cable loop guard (k2/core/loop_guard.hpp): the lock reason (loopguard::Reason, bits 1:0) and the host
// signal it reads (bit 3); bit 2 is reserved (0).
constexpr size_t kDiagLen = 52;
constexpr uint8_t kLoopCertain = 1, kLoopSuspected = 2, kLoopReasonMask = 3, kLoopHost = 8;
struct DiagInfo {
    uint8_t fusb_id = 0;
    uint32_t pd_rx = 0, usb_resets = 0, usb_isrs = 0, log_sent = 0, log_dropped = 0, poll_gap_max_ms = 0;
    uint8_t usb_configured = 0;
    uint8_t loop = 0;
    uint16_t loop_events = 0;   // locks since boot (wraps)
    uint16_t collisions = 0, alerts = 0, rx_full = 0, retry_fail = 0, tx_timeout = 0;   // fusb302::error_counts()
    uint8_t vconn_ocp = 0, vconn_ovrtemp = 0;
    uint8_t vconn_fault = 0, cable_fault = 0;   // pd::VconnFault: the last trip, the last cable read's
    uint16_t i2c_nacks = 0, i2c_stretch = 0;    // i2c::stats(Bus::Fusb)
    uint8_t i2c_speed = 0;                      // i2c::FusbSpeed
    uint16_t i2c_nack_fail = 0;                 // i2c::Stats::nack_fail: NACKs whose one retry failed too
    uint16_t i2c_ina_nacks = 0;                 // i2c::stats(Bus::Ina).nacks
};
size_t encode_diag(std::span<uint8_t> out, const DiagInfo&);
// GET_STATE part 4 (calibration): the boot-time status of the settings EEPROM calibration trims, followed by the three
// little-endian signed values as stored. Unknown monitor chips and a missing EEPROM both report Absent: no warning is
// raised without a complete per-chip classification.
enum class CalibrationStatus : std::uint8_t { Absent = 0, Ok = 1, Corrupt = 2 };
constexpr std::size_t kCalibrationLen = 13;
struct CalibrationInfo {
    CalibrationStatus status = CalibrationStatus::Absent;
    std::int32_t voltage_gain = 0;
    std::int32_t current_zero = 0;
    std::int32_t current_gain = 0;
};
size_t encode_calibration(std::span<uint8_t> out, const CalibrationInfo&);
// GET_STATE part 3 (keys): what the four buttons do on the page on screen (Ui::labels(), Button order Back Minus Ok Plus).
// Per button a short-press and a long-press word, NUL padded, at most kKeyChars (7) characters: the strip's own widest
// words are 7 ("Charger"), a longer one is cut. The words are the semantic labels, not the drawn text (the slot
// width drops the long word on a narrow slot; the host can tell from the strip geometry). flags: bit i = button i is dim,
// bit 4 = the page covers the strip (the QR code), so none of the four is drawn.
constexpr size_t kKeyChars = 7;
constexpr size_t kKeysLen = 1 + 4 * 2 * kKeyChars;   // 57, inside the 58 byte reply
struct KeyInfo { char shrt[kKeyChars + 1]{}; char lng[kKeyChars + 1]{}; };
struct KeysInfo { uint8_t flags = 0; KeyInfo k[4]; };
size_t encode_keys(std::span<uint8_t> out, const KeysInfo&);
struct AdcRawSnapshot {
    uint8_t ok = 0;
    std::array<uint16_t, kAdcRawAll> all{};      // channels 0..7, 16, 17
    std::array<uint16_t, kAdcScanSlots> scan{};  // aux cc1 cc2 dp dm ntc vref
};
// VCONN_Swap experiment (DebugVconn): pd::VconnState / pd::VconnWhy as bytes, `ok` = the op was accepted.
struct VconnSnapshot {
    uint8_t ok = 0, state = 0, why = 0, applied = 0, swaps_rx = 0, active_cc = 0;
    uint16_t cc1_mv = 0, cc2_mv = 0;
};
// Informational EPR_Get_Source_Cap (DebugEprInfo): `ok` = the op was accepted (a charger test is not running),
// `err` = pd::Err of the ask, `state` = pd::EprInfo (None, Pending, Got, Refused, Timeout), then the PDOs of the
// list that came back (raw words by position; EPR PDOs from position 8) when state is Got.
constexpr size_t kEprInfoPdos = 11;
// held = 1: no live list (state != Got), the words are the EPR list the Offers page still shows (k2/core/held.hpp), sent
// after the words so older readers stop before it.
struct EprInfoSnapshot {
    uint8_t ok = 0, err = 0, state = 0, num_pdos = 0;
    std::array<uint32_t, kEprInfoPdos> pdos{};
    uint8_t held = 0;
};
// LCD DMA state (DebugLcd): flags bit0 build option on, bit1 DMA still trusted (no stalled transfer). Behind it the paint
// totals since boot (k2/core/paint_meter.hpp): pixels sent to the panel, ms inside the lcd stream calls (wire wait and the
// service rounds served inside them included), ms inside the file-system flash writes; then the SPI3 clock divider
// (4 at every boot, 8 or 2 after the lab switch `lcd spi <n>`); last the longest time the charger-test page sat blocked from
// painting in the current or last run (k2/core/gap_meter.hpp BlockMeter), u16 ms, 0 = never. Then the flash store ops since
// boot or the last reset (k2::flash::stats, on the cycle counter, so erases count in full): erases u32, their total ms u32,
// the slowest erase us u32, half-words programmed u32, their total ms u32, the slowest program call us u32; then the
// interrupts-during-wait switch u8 (bit0 erase, bit1 program) and the store register set u8 (2, 1, 0 = unknown); then the ms
// SysTick missed under masked erases since the reset u32 (k2::flash::Stats::lost_ms); then the half-words of prog_hw that went
// out as 32-bit word programs u32 (Stats::prog_words).
struct LcdSnapshot {
    uint8_t flags = 0;
    uint32_t transfers = 0, stalls = 0;
    uint32_t paint_px = 0, paint_ms = 0, fs_ms = 0;
    uint8_t spi_div = 4;
    uint16_t blocked_ms = 0;
    uint32_t erases = 0, erase_ms = 0, erase_max_us = 0, prog_hw = 0, prog_ms = 0, prog_max_us = 0;
    uint32_t lost_ms = 0, prog_words = 0;   // erases..prog_words in the order of flash::Stats, copied as one block
    uint8_t irq_wait = 0, bank = 0;
};
// Main-loop stall counters (DebugLcd op 1, k2/core/loop_stats.hpp) since boot or the last reset: elapsed ms, the gap between
// main-loop passes and between 1 ms PD services as max + 8 buckets (<=1 2 5 10 20 50 100 >100 ms, counts saturate at 65535),
// the asked page's longest pass with the pixels it sent, and the longest pass on any page. 58 bytes, the whole reply payload.
inline constexpr size_t kLoopBuckets = 8;
struct LoopSnapshot {
    uint32_t elapsed_ms = 0;
    uint16_t loop_max_ms = 0;
    std::array<uint16_t, kLoopBuckets> loop_hist{};
    uint16_t svc_max_ms = 0;
    std::array<uint16_t, kLoopBuckets> svc_hist{};
    uint8_t page = 0;
    uint32_t page_us = 0, page_px = 0;
    uint8_t worst_page = 0;
    uint32_t worst_us = 0, worst_px = 0;
};
inline constexpr size_t kLoopSnapshotBytes = 4 + 2 * (2 + 2 * kLoopBuckets) + 2 * 9;
static_assert(kLoopSnapshotBytes <= kMaxRspPayload);
// Which main-loop stage stalled (DebugLcd op 2, k2/core/stage_meter.hpp), since boot or the last reset of this window: the longest
// non-idle stage (id u8, us u32), the stalls over kStallUs since boot (u32), then n u8 and, per stage id 0..n-1, its passes over
// 20 ms (u8, saturating). Ids name k2::stage::Id (tools/k2_remote.py STAGE_NAMES).
// Then idle_ms u32: the main loop's wfi time in the loop window (op 1's elapsed_ms; with the reset flag the window that op 1's
// reset just closed), so 1 - idle / elapsed is the CPU's busy share.
inline constexpr size_t kStageSlots = 44;
struct StageSnapshot {
    uint32_t idle_ms = 0;
    uint8_t peak_id = 0;
    uint32_t peak_us = 0, stalls = 0;
    uint8_t n = 0;
    std::array<uint8_t, kStageSlots> over20{};
};
inline constexpr size_t kStageSnapshotHead = 10;
static_assert(kStageSnapshotHead + kStageSlots + 4 <= kMaxRspPayload);
// The flash ops (DebugLcd op 3 [3, op, flags]): reset the store totals of the LcdSnapshot (op 0), set the interrupts-during-wait
// switch (op 1, flags = k2::flash::kIrqErase | kIrqProgram, RAM only, off at boot), or run the bench (k2::fs::flash_bench)
// on one blank debug-ring sector: program 256 half-words or 128 words (the word-programming trial), then erase it back. The
// bench writes flash: flags bit0 is its confirm (NeedConfirm without it); Busy while a test or a port owner runs. Reply
// [op, err (fs::BenchErr: 0 ok, 1 rings not up, 2 busy, 3 no blank sector, 4 program failed, 5 erase failed), flash status
// (flash::Status), sector (ring index, 255 none), irq_wait, prog_us u32, erase_us u32, lost_ms u32 (SysTick missed in the erase),
// units u16, bad u16, wait_spins u32 (flash::last_wait_spins of the erase)].
inline constexpr uint8_t kFlashOpReset = 0, kFlashOpIrq = 1, kFlashOpBenchHalf = 2, kFlashOpBenchWord = 3;
struct FlashSnapshot {
    uint8_t op = 0, err = 0, status = 0, sector = 0xFF, irq_wait = 0;
    uint32_t prog_us = 0, erase_us = 0, lost_ms = 0;
    uint16_t units = 0, bad = 0;
    uint32_t wait_spins = 0;
};
constexpr bool flash_op_known(uint8_t op) { return op <= kFlashOpBenchWord; }
constexpr bool flash_flags_ok(uint8_t op, uint8_t flags) { return op == kFlashOpIrq ? flags <= 3 : (flags & ~1u) == 0; }
constexpr bool flash_op_writes(uint8_t op) { return op == kFlashOpBenchHalf || op == kFlashOpBenchWord; }
struct RippleInfo {
    uint32_t period_ns = 0;
    uint16_t count = 0, min = 0, max = 0, mean = 0;
};
struct FcResult { uint8_t proto = 0, outcome = 0; uint16_t mv = 0; };
struct FcInfo {
    uint8_t state = 0, proto = 0, fail = 0;      // fc::State, fc::Proto, fc::Fail
    uint8_t scan_flags = 0;                      // bit0 scan running, bit1 scan done
    uint8_t scan_step = 0;
    uint16_t target_mv = 0, vbus_mv = 0;
    uint8_t num_results = 0;
    std::array<FcResult, kFcMaxResults> results{};
};
struct FactoryWipeInfo {   // k2::factory_wipe::Result on the wire (14 bytes)
    uint8_t err = 0;           // 0 wiped and verified (DFU follows), 1 erase failed, 2 verify failed
    uint16_t sectors = 0;      // sectors in the wipe list
    uint16_t erased = 0;       // erases that succeeded
    uint16_t verified = 0;     // sectors that read back all 0xFF
    uint16_t failed = 0;       // sectors that did not
    uint32_t first_fail = 0;   // address of the first failing sector, 0 when none
    uint8_t status = 0;        // k2::flash::Status of the failing erase
};
struct StoreInfo {
    uint8_t err = 0;       // k2::store::Err of the operation just run (0 for list)
    uint8_t count = 0;     // e-marker records in the library
    uint8_t flags = 0;     // kStoreFlag*
    uint8_t slot = 0;      // slot written by save-emarker
    uint16_t log_len = 0;  // bytes of saved log text
    uint8_t bank = 0;      // flash register set in use (2, 1, 0 = unknown)
    uint8_t native = 0;    // records in the native-format library page (read only), 0 = none
};
struct UfcsInfo {
    uint8_t state = 0;                  // 0 idle, 1 probe running, 2 probe done
    uint8_t verdict = 0;                // ufcs::ProbeVerdict
    uint8_t hs_class = 0;               // ufcs::HsClass
    uint8_t start = 0;                  // ufcs::ProbeStart of the last probe op (0 = started)
    uint16_t blob_len = 0;              // bytes the read op serves
};
// ---- PD Stress ----
struct PdStressInfo {
    uint8_t state = 0;                  // 0 idle (no result), 1 waiting to resume after a reboot, 2 running, 3 finished
    uint8_t stop = 0;                   // pdstress::Stop (0 while running)
    uint8_t start = 0;                  // pdstress::StartResult of the last start op (0 = started)
    uint8_t seq_idx = 0, seq_total = 0; // position in the run order (0-based), sequences in the run
    uint8_t seq_cur = 0;                // pdstress::Seq id of the sequence in progress
    uint8_t reboots = 0;
    uint16_t transitions = 0;
    uint32_t elapsed_ms = 0;
    uint32_t score_cp = 0;              // hundredths of a penalty point per 100 transitions
    uint16_t blob_len = 0;              // bytes the read op serves
};
// The start op's options as sent; a 0 in a numeric field means the default.
struct PdStressStart {
    uint16_t mask = 0;
    uint16_t cycles_pct = 0;
    uint8_t pace = 0;
    uint16_t max_s = 0;
    uint16_t max_trans = 0;
    uint8_t flags = 0;
};
// ---- end PD Stress ----
// ---- PD Spec Check ----
struct PdSpecInfo {
    uint8_t state = 0;                  // 0 idle (no result), 1 running, 2 finished
    uint8_t stop = 0;                   // pdspec::Stop (0 while running)
    uint8_t start = 0;                  // pdspec::StartResult of the last start op (0 = started)
    uint8_t family = 0, item = 0, items = 0;   // the family running and the position in it
    uint8_t families = 0;               // the family mask in force
    uint8_t fails = 0, passes = 0, skips = 0;  // checks by verdict
    uint8_t flags = 0;                  // bit0: the end-of-run 5 V restore was not confirmed
    uint16_t score = 0;                 // penalty points, 0 = ideal
    uint16_t elapsed_s = 0;
    uint16_t blob_len = 0;              // bytes the read op serves
    uint8_t save = 0;                   // the finished run on its card (PdSpecSession::kSave*)
    uint8_t seen = 0;                   // save 3 (same as saved): how often its outcome was seen
    uint8_t chained = 0;                // bit0: the charger test's Then PD Spec started this run
};
struct PdSpecSeen {                     // op 5: a saved run's repeat count and last repeat, and the K2's now
    uint16_t no = 0, times = 0, boots = 0;
    uint32_t uptime_s = 0;
    uint16_t now_boots = 0;
    uint32_t now_uptime_s = 0;
};
struct PdSpecStart {
    uint16_t families = 0;              // the family mask (pdspec kFam*; a plain unit mask when below 0x100), 0 = all
    uint8_t flags = 0;
    uint8_t cable = 0;                  // the cable the run presents (pdspec kPick*), 0 = the default
};
// ---- end PD Spec Check ----
struct LabResult {
    uint8_t status = 0;                 // remote::Status the backend reports (0 = Ok)
    uint8_t reason = 0, duty = 0;
    uint16_t ms = 0;
    int16_t idle_ma = 0, peak_ma = 0;
    uint16_t min_vbus_mv = 0, vbus_before_mv = 0;
    int16_t temp_before_dc = 0, temp_after_dc = 0;
    uint8_t pin_high_pct = 0;
};
// Why a `lab sniff arm` was refused: the one payload byte of its Busy reply (0 = no reason sent).
enum class SniffRefusal : uint8_t { None = 0, Ports = 1, NoRam = 2, Svooc = 3 };   // a trigger / scan / test owns D+/D-; the shared RAM is held; the SuperVOOC trigger drives D-
struct SniffInfo {
    uint8_t status = 0;                 // remote::Status the backend reports (0 = Ok)
    uint8_t refusal = 0;                // SniffRefusal of a refused arm, sent as the Busy reply's one byte
    uint8_t state = 0;                  // 0 idle, 1 armed, 2 recording
    uint8_t reason = 0;                 // edges::End of the last session
    uint8_t flags = 0;                  // bit0 buffer overflowed, bit1 a Black Box capture was stored
    uint16_t edges = 0;
};
struct ListenInfo {
    uint8_t status = 0;                 // remote::Status the backend reports (0 = Ok)
    uint8_t refusal = 0;                // pd::ListenRefusal of a refused start, sent as the Busy reply's one byte
    uint8_t state = 0;                  // 0 idle, 1 listening, 2 dropping Rd (the detach wait before the window)
    uint8_t end = 0;                    // pd::ListenEnd of the last window
    uint8_t secs = 0, left_s = 0, port = 0;
    uint16_t frames = 0;                // frames heard in the current or last window
};
struct PdoRec {
    uint8_t type = 0;
    uint32_t raw = 0;
    uint16_t min_mv = 0, max_mv = 0, max_ma = 0;
    uint32_t max_mw = 0;
};
struct PdoSnapshot {
    uint8_t valid = 0, spec_rev = 0, num_pdos = 0;
    std::array<PdoRec, kMaxPdos> pdo{};
    // The tail (every reply): the Max PDP the caps rules use, its source, the SCEDB's EPR PDP and the message header.
    uint8_t pdp_w = 0, pdp_src = 0, epr_pdp_w = 0;   // pdp_src kPdpNone / kPdpSce / kPdpDerived
    uint16_t raw_header = 0;
};
inline constexpr uint8_t kPdpNone = 0, kPdpSce = 1, kPdpDerived = 2;
inline constexpr size_t kPdoHead = 4, kPdoRecBytes = 15, kPdoTail = 5;
struct EmarkerSnapshot {
    uint8_t valid = 0, is_active = 0;
    uint16_t vid = 0, pid = 0;
    uint32_t xid = 0;
    uint8_t hw_rev = 0, fw_rev = 0, max_a = 0, max_v = 0;
    uint16_t max_w = 0;
    uint8_t num_vdos = 0;
    std::string_view vendor{}, speed{};
    std::array<uint32_t, kMaxVdos> vdo{};
    // Part 2: cable detail.
    uint8_t sop = 0, spec_rev = 0, vdo_version = 0, latency_code = 0, termination = 0;
    uint8_t flags = 0;                       // kEmFlag* bits
    uint8_t max_temp_c = 0, shutdown_temp_c = 0, u3_power = 0, usb_lanes = 0;
    // Part 2 tail (bytes 10..13, appended): how the cable answered the read. Orientation 0 none / 1 A (CC1 BMC, CC2
    // VCONN) / 2 B; PD header revision 1 PD 2.0 / 2 PD 3.x; SVDM 1 / 2; attempt 1-based within the orientation.
    uint8_t answered_orientation = 0, answered_hdr_rev = 0, answered_svdm = 0, answered_attempt = 0;
    // Part 2 read tail (bytes 14..15, appended after the answered tail): how the last read of this attach ran (0 none,
    // 1 cable alone, 2 source attached with the K2's Rd kept) and how many query variants the chip acknowledged. Set
    // even when no cable was found: "silent alone" and "silent with the source attached" differ.
    uint8_t read_mode = 0, read_acks = 0;
    // Part 2 pull-down verdict (byte 16, appended after the read tail): what the Ra probe made of the chip's pull-down
    // after a cable-alone read that found nothing (0 not probed, 1 none, 2 on CC1, 3 on CC2, 4 unclear;
    // k2::raclass::PullDown).
    uint8_t pull_down = 0;
    // Parts 3 and 4: what the full read (Discover SVIDs / Modes on SOP', identity and SVIDs on SOP'') collected.
    cable_full::Full full{};
};

constexpr uint8_t kEmFlagTypeC = 1 << 0, kEmFlagVconn = 1 << 1, kEmFlagEpr = 1 << 2,
                  kEmFlagVdo2 = 1 << 3, kEmFlagUsb4 = 1 << 4, kEmFlagGen2 = 1 << 5,
                  kEmFlagOptical = 1 << 6, kEmFlagThunderbolt = 1 << 7;

constexpr size_t kMaxIdSvids = 8;
constexpr uint8_t kIdFlagEpr = 1 << 0, kIdFlagEprPartial = 1 << 1, kIdFlagCuktech = 1 << 2,
                  kIdFlagXiaomi = 1 << 3;
constexpr unsigned kIdLoginShift = 4;   // flags bits 4..7: how the Motorola / Richtek question went (pd::vauth::End)

struct IdentitySnapshot {
    uint8_t flags = 0, valid = 0;
    uint16_t vid = 0, pid = 0, bcd = 0;
    uint8_t num_svids = 0;
    std::array<uint16_t, kMaxIdSvids> svids{};
    std::string_view vendor{}, model{};
};

// Result of a trigger operation: the status the dispatcher answers with and the pd::Err value.
// `why` (pd::BusyWhy, 0 = none) is the optional second PD_REQUEST / PD_ATTACH payload byte of a Busy refusal.
struct PdOpResult { Status status = Status::Ok; uint8_t err = 0; uint8_t why = 0; };
// Result of the lab hand-back: the verdict (pd::HandbackVerdict) rides the reply payload, allowed or refused.
struct HandbackResult { Status status = Status::Ok; uint8_t verdict = 0; };
struct PdTriggerSnapshot {
    uint8_t state = 0, result = 0, held = 0, epr = 0, pos = 0;
    uint16_t mv = 0, ma = 0;
    uint32_t hard_resets = 0;          // Hard Resets the K2 sent
    uint32_t source_hard_resets = 0;   // Hard Resets the source sent (appended: clients that read 13 bytes ignore it)
    uint8_t pin = 0;                   // fusb302::pin_rd(): 1 / 2 = an Rd is pinned on CC1 / CC2, 0 = none (appended: clients that read 17 bytes ignore it)
    uint8_t trial_line = 0;            // fusb302::line_trial(): the line (1 / 2) our single Rd is trying while the direct-plug schedule is live, else 0 (appended: clients that read 18 bytes ignore it)
    uint8_t trial_moves = 0;           // how often the direct-plug fallback moved the Rd this attach (appended after trial_line)
    uint8_t auto_hold = 0;             // SinkStatus::auto_hold: the hold is the driver's own PDO 1 answer (appended after trial_moves)
    // Inline the K2 is not the sink: the contract it sniffed between charger and sink (appended after auto_hold).
    uint8_t obs_flags = 0;             // bit0: a sniffed Request (pos/mv/ma valid), bit1: its PS_RDY seen
    uint8_t obs_pos = 0;
    uint16_t obs_mv = 0, obs_ma = 0;
    // fusb302::contract() whoever owns it (our sink or, inline, the sniffed one): valid, mv, op_ma (appended after obs_ma).
    uint8_t con_valid = 0;
    uint16_t con_mv = 0, con_ma = 0;
    uint8_t cut_line = 0;              // fusb302::line_trial().cut: our Rd held on CC1 / CC2 after the source cut VBUS, Rp kept (appended after con_ma)
    uint8_t detached = 0;              // fusb302::cmd_detached(): 1 = detached by `pd detach` (appended after cut_line)
    uint8_t cable = 0;                 // port_cable::shown(): 0 none, n = built-in identity n - 1, 0xFF = an armed identity that is not one (appended after detached)
    uint8_t cable_asked = 0;           // fusb302::cable_asked(): the source sent SOP' on this attach (appended after cable)
    // result = SinkResult::NotOffered: the level `pd attach` was asked (mA 0 = any current) and the most the offers have at that
    // voltage, 0 = they do not have the voltage (appended after cable_asked).
    uint16_t asked_mv = 0, asked_ma = 0, offered_ma = 0;
    uint16_t cable_seq = 0;            // port_cable::saved_seq(): the library id behind cable 0xFF, 0 = not a saved clone `pd attach` set (appended after offered_ma)
};
// PD_DETACH: result = pd::CmdDetach; 0 and 1 carry t_ms and vbus_mv, any other is a refusal (Busy + the byte).
struct PdDetachResult { uint8_t result = 0; uint32_t t_ms = 0; uint16_t vbus_mv = 0; };
// Result of PD_ATTACH: Ok carries the trigger snapshot; any other status is a refusal (err = pd::Err) and the
// snapshot is not sent. `raised` (not on the wire): the attach actually started or holds a contract above 5 V (a request
// above 5 V was accepted by the sink engine). An attach that only presented Rd, found no PDO, or whose request failed
// raised nothing, so the dead-man lease must not arm for it.
struct PdAttachResult { Status status = Status::Ok; uint8_t err = 0; PdTriggerSnapshot snapshot{}; bool raised = false; uint8_t why = 0; };
// PD_MATCH payload (ui_match.hpp verdict): [caps_seen, request_seen, sink_ok, flags, verdict, rows,
// want_pos, want_mv u16, want_ma u16, need_ma u16, have_ma u16, src_max_mv u16, src_max_w u16 (watts),
// row state per PDO (rows bytes)]. Row states: 0 unknown, 1 selected, 2 selected low, 3 ok, 4 low, 5 no,
// 6 gone (seen earlier from this source, not in its latest caps).
constexpr size_t kMatchMaxRows = 11;
// USB_LINK payload (k2/pd/usb_link.hpp): [family, tbt, confidence, source, flags (b0 cable limited, b1 DP 4-lane,
// b2 billboard), mbps u32, text...]. family: 0 unknown 1 low speed 2 full speed 3 USB2 4 USB3.2 5 USB4 6 USB4v2;
// tbt 0..3 = none / TBT3 / TBT4 / TBT5; confidence 0..3 = none / hint / advertised / negotiated; source 0 none
// 1 D+/D- 2 identity 3 cable 4 Enter_USB 5 Enter_Mode TBT 6 DP alt 7 Data_Reset; text is the short UI line.
// Request byte 1 asks for the detail block instead (older firmware: BadLength): [tbt_seen, dp_seen (usblink::AltSeen:
// 0 none 1 listed 2 NAK 3 busy 4 no reply 5 read 6 entered), cable (b0 e-marker seen, b1 active, b4:2 USB speed code),
// adv (b0 Thunderbolt listed, b1 DisplayPort listed), tbt_mode u32, dp_mode u32, cable_tbt u32, ufp_vdo u32,
// dfp_vdo u32]: the words as sent, 0 = not read.
struct UsbLinkSnapshot {
    uint8_t family = 0, tbt = 0, conf = 0, source = 0, flags = 0;
    uint32_t mbps = 0;
    std::array<char, 28> text{};
    uint8_t text_len = 0;
    uint8_t tbt_seen = 0, dp_seen = 0, cable = 0, adv = 0;
    uint32_t tbt_mode = 0, dp_mode = 0, cable_tbt = 0, ufp_vdo = 0, dfp_vdo = 0;
};
constexpr size_t kUsbLinkDetail = 4 + 5 * 4;
static_assert(kUsbLinkDetail <= kMaxRspPayload);
// MEMORY payload: the memstat::Snapshot on the wire (see the 0x36 block above).
using MemorySnapshot = memstat::Snapshot;
constexpr size_t kMemoryPayload = 11 * 4 + 2 + 1 + 1 + 4 + 6;
static_assert(kMemoryPayload <= kMaxRspPayload);
// POWER (0x37): the idle state on the wire and the set request (see the 0x37 block above).
struct PowerSnapshot {
    uint8_t state = 0, force = 0, bright_now = 100, bright = 100, dim_bright = 30;
    uint16_t dim_after_s = 0, off_after_s = 0;
    uint8_t hclk_div = 1, force_div = 0, blocked = 0, panel = 0, wake_remote = 1;
    uint32_t idle_s = 0;
    uint8_t clock_src = 0;     // crm::ClockSrc
    uint16_t hext_wait = 0;    // crm::hext_wait()
};
constexpr size_t kPowerPayload = 5 + 4 + 5 + 4 + 1 + 2;
static_assert(kPowerPayload <= kMaxRspPayload);
constexpr uint8_t kPowerBright = 1 << 0, kPowerDimBright = 1 << 1, kPowerDimAfter = 1 << 2, kPowerOffAfter = 1 << 3,
                  kPowerForce = 1 << 4, kPowerForceDiv = 1 << 5, kPowerWake = 1 << 6, kPowerMaskAll = 0x7F;
// The decoded set request: every field is applied only when its mask bit is set. Values are already range checked.
struct PowerSet {
    uint8_t mask = 0, bright = 0, dim_bright = 0, force = 0, force_div = 0, wake_remote = 0;
    uint16_t dim_after_s = 0, off_after_s = 0;
};
// The payload length a mask asks for (mask byte included).
constexpr size_t power_set_len(uint8_t mask) {
    size_t n = 1;
    if (mask & kPowerBright) n += 1;
    if (mask & kPowerDimBright) n += 1;
    if (mask & kPowerDimAfter) n += 2;
    if (mask & kPowerOffAfter) n += 2;
    if (mask & kPowerForce) n += 1;
    if (mask & kPowerForceDiv) n += 1;
    if (mask & kPowerWake) n += 1;
    return n;
}
// Whether a request counts as activity for the idle machine (wakes the screen). The read-only
// queries do not: a monitoring script polling the K2 must not keep its screen lit. Everything not listed does count,
// so a new command is conservative by default. POWER with no payload is a read; any POWER with a payload is a change.
constexpr bool wakes_screen(Cmd cmd, size_t payload_len) {
    switch (cmd) {
    case Cmd::Ping: case Cmd::GetState: case Cmd::GetPdos: case Cmd::GetEmarker: case Cmd::GetIdentity:
    case Cmd::FlashDump: case Cmd::BootInfo: case Cmd::Memory: case Cmd::UsbLink: case Cmd::PdMatch: case Cmd::Log:
    case Cmd::Events:
        return false;
    case Cmd::Power:
        return payload_len != 0;
    case Cmd::Settings:   // [] and [0] read
        return payload_len > 1;
    default:
        return true;
    }
}
// Whether a request DRIVES the K2 rather than reads it: only those make the PC-link icon show the hourglass (k2/core/shell_toast.hpp).
// One row per command id (shell_rules_cover_all() is a static_assert, so a new id must pick a side). Ops rows: control when
// the first payload byte is in `ops`, a request with no payload reads; ops of 32 and above count as control.
enum class ShellKind : uint8_t { Read, Control, Ops, ChargerTest, Fc };
struct [[gnu::packed]] ShellRule {   // packed: 6 B a row, not 8 (72 rows in flash)
    Cmd cmd;
    ShellKind kind;
    uint32_t ops = 0;
};
template <class... Op>
constexpr uint32_t shell_ops(Op... op) { return ((uint32_t{1} << op) | ... | 0u); }
inline constexpr uint32_t kShellAnyOp = ~uint32_t{0};
inline constexpr ShellRule kShellRules[] = {
    {Cmd::Ping, ShellKind::Read}, {Cmd::GetState, ShellKind::Read}, {Cmd::GetPdos, ShellKind::Read},
    {Cmd::GetEmarker, ShellKind::Read}, {Cmd::GetIdentity, ShellKind::Read}, {Cmd::Log, ShellKind::Read},
    {Cmd::Screenshot, ShellKind::Read}, {Cmd::FlashDump, ShellKind::Read}, {Cmd::BootInfo, ShellKind::Read},
    {Cmd::Memory, ShellKind::Read}, {Cmd::UsbLink, ShellKind::Read}, {Cmd::PdMatch, ShellKind::Read},
    {Cmd::PdTriggerStatus, ShellKind::Read}, {Cmd::AdcRaw, ShellKind::Read}, {Cmd::ChargerHunt, ShellKind::Read},
    {Cmd::Diagnose, ShellKind::Read}, {Cmd::LoopProbe, ShellKind::Read}, {Cmd::TraceHid, ShellKind::Read},
    {Cmd::DebugLcd, ShellKind::Ops, shell_ops(3)},   // op 3: the flash stats reset and bench
    {Cmd::Button, ShellKind::Control}, {Cmd::Action, ShellKind::Control}, {Cmd::SetPage, ShellKind::Control},
    {Cmd::Reboot, ShellKind::Control}, {Cmd::DfuEnter, ShellKind::Control}, {Cmd::FactoryWipe, ShellKind::Control},
    {Cmd::DebugFault, ShellKind::Control}, {Cmd::DebugPdos, ShellKind::Control}, {Cmd::DebugLink, ShellKind::Control},
    {Cmd::DebugPdMsg, ShellKind::Control}, {Cmd::DebugCcMatrix, ShellKind::Control}, {Cmd::DebugCcProbe, ShellKind::Control},
    {Cmd::Ripple, ShellKind::Control}, {Cmd::EmarkerProbe, ShellKind::Control},
    {Cmd::PdRequest, ShellKind::Control}, {Cmd::PdReset, ShellKind::Control}, {Cmd::PdRelease, ShellKind::Control},
    {Cmd::PdAttach, ShellKind::Control}, {Cmd::PdDetach, ShellKind::Control}, {Cmd::PdHandback, ShellKind::Control}, {Cmd::Stop, ShellKind::Control},
    {Cmd::Lab, ShellKind::Control}, {Cmd::ChargerUnits, ShellKind::Control},
    {Cmd::Power, ShellKind::Ops, kShellAnyOp}, {Cmd::ChargerCable, ShellKind::Ops, kShellAnyOp},
    {Cmd::ChargerSvoocCap, ShellKind::Ops, kShellAnyOp}, {Cmd::ChargerSweep, ShellKind::Ops, kShellAnyOp},
    {Cmd::ChargerAvsSweep, ShellKind::Ops, kShellAnyOp}, {Cmd::ChargerLevel, ShellKind::Ops, kShellAnyOp},
    {Cmd::ChargerScpSweep, ShellKind::Ops, kShellAnyOp},
    {Cmd::ChargerSweepDepth, ShellKind::Ops, kShellAnyOp},
    {Cmd::Settings, ShellKind::Ops, shell_ops(setwire::kOpWrite)},
    {Cmd::ChargerTest, ShellKind::ChargerTest}, {Cmd::Fc, ShellKind::Fc},
    {Cmd::IdentifyDevice, ShellKind::Ops, ~(uint32_t{1} | uint32_t{1} << kIdentifyOpExt)}, {Cmd::PdReread, ShellKind::Ops, ~(uint32_t{1} | uint32_t{1} << kRereadAnswers)},
    {Cmd::AppleRead, ShellKind::Ops, ~uint32_t{1}}, {Cmd::OppoProbe, ShellKind::Ops, ~uint32_t{1}},
    {Cmd::PdLimit, ShellKind::Ops, shell_ops(1, 2, 3)}, {Cmd::Lease, ShellKind::Ops, ~uint32_t{1}},
    {Cmd::MiCableAuth, ShellKind::Ops, ~uint32_t{1}}, {Cmd::DebugVconn, ShellKind::Ops, ~uint32_t{1}},
    {Cmd::DebugEprInfo, ShellKind::Ops, ~uint32_t{1}}, {Cmd::DebugEeprom, ShellKind::Ops, shell_ops(2, 3)},
    {Cmd::Store, ShellKind::Ops, shell_ops(kStoreSaveEmarker, kStoreSaveLog, kStoreScrub)},
    {Cmd::Cards, ShellKind::Ops, shell_ops(kCardsRename, kCardsDelete, kCardsSetId)},
    {Cmd::EmLib, ShellKind::Ops, shell_ops(kEmSave, kEmDelete, kEmRename, kEmSpoof, kEmLearn)},
    {Cmd::Twin, ShellKind::Ops, shell_ops(kTwLearn, kTwRename, kTwDelete, kTwRun, kTwCancel, kTwInline, kTwImport)},
    {Cmd::BlackBox, ShellKind::Ops, shell_ops(kBbClear, kBbFreeze, kBbCapClear)},
    {Cmd::TransCap, ShellKind::Ops, shell_ops(kTcArm, kTcTrigger, kTcDisarm, kTcSave, kTcClear)},
    {Cmd::Ufcs, ShellKind::Ops, shell_ops(kUfcsSet, kUfcsReset, kUfcsProbe, kUfcsStop)},
    {Cmd::QRTest, ShellKind::Ops, shell_ops(kQrTestShow, kQrTestStop)},
    {Cmd::PdStress, ShellKind::Ops, shell_ops(kPdStressStart, kPdStressStop)},
    {Cmd::PdSpec, ShellKind::Ops, shell_ops(kPdSpecStart, kPdSpecStop)},
    {Cmd::Guard, ShellKind::Ops, shell_ops(1, 2, 3, 4, 5, 6, 7)},
    {Cmd::Battery, ShellKind::Ops, shell_ops(1, 2, 3, 4, 5, 8)},   // wire ops: start, end phase, next, finish, config, continue
    {Cmd::CdcStream, ShellKind::Read},   // the CDC streams and the log tap only read the K2 out
    {Cmd::Events, ShellKind::Read},      // change events: a page's keepalive, never a control
};
constexpr bool shell_rules_cover_all() {
    for (const Cmd c : kCmdIds) {
        int n = 0;
        for (const ShellRule &r : kShellRules) n += r.cmd == c;
        if (n != 1) return false;
    }
    for (const ShellRule &r : kShellRules) {
        bool known = false;
        for (const Cmd c : kCmdIds) known = known || c == r.cmd;
        if (!known) return false;
    }
    return true;
}
static_assert(shell_rules_cover_all(), "every remote command id needs exactly one shell-access rule (kShellRules)");
// What the device keeps of kShellRules (the source table stays the one to edit): 2 bits a command id for the kind (0 read,
// 1 control or no row, 2 ops, 3 charger test / FC) and the ops rows' masks, 438 B of rows down to ~190 B.
inline constexpr size_t kShellSlots = 0x80;
constexpr unsigned shell_kind_bits(ShellKind k) {
    return k == ShellKind::Read ? 0 : k == ShellKind::Control ? 1 : k == ShellKind::Ops ? 2 : 3;
}
inline constexpr auto kShellKindBits = [] {
    std::array<uint8_t, kShellSlots / 4> a{};
    for (size_t id = 0; id < kShellSlots; id++) {
        unsigned k = 1;
        for (const ShellRule &r : kShellRules) if (static_cast<uint8_t>(r.cmd) == id) k = shell_kind_bits(r.kind);
        a[id / 4] |= static_cast<uint8_t>(k << (2 * (id % 4)));
    }
    return a;
}();
inline constexpr size_t kShellOpsRows = [] {
    size_t n = 0;
    for (const ShellRule &r : kShellRules) n += r.kind == ShellKind::Ops;
    return n;
}();
struct ShellOps { std::array<uint8_t, kShellOpsRows> cmd; std::array<int16_t, kShellOpsRows> ops; };
inline constexpr ShellOps kShellOps = [] {
    ShellOps o{};
    size_t i = 0;
    for (const ShellRule &r : kShellRules) {
        if (r.kind != ShellKind::Ops) continue;
        o.cmd[i] = static_cast<uint8_t>(r.cmd);
        o.ops[i++] = static_cast<int16_t>(r.ops);
    }
    return o;
}();
constexpr bool shell_rules_fit() {
    for (const ShellRule &r : kShellRules) {
        if (static_cast<uint8_t>(r.cmd) >= kShellSlots) return false;
        if (shell_kind_bits(r.kind) == 3 && r.cmd != Cmd::ChargerTest && r.cmd != Cmd::Fc) return false;
        if (r.kind == ShellKind::Ops &&
            static_cast<uint32_t>(static_cast<int32_t>(static_cast<int16_t>(r.ops))) != r.ops)
            return false;
    }
    return true;
}
static_assert(shell_rules_fit(), "kShellKindBits: ids below 0x80, kind 3 only for the charger test and FC, ops fit int16_t");
// The charger test shares one id between its reads and START / CANCEL; these mirror handle_charger's own conditions, so the
// legacy 9-byte rows read (which can begin with the same byte values) stays a read.
constexpr bool shell_control(Cmd cmd, std::span<const uint8_t> p) {
    const auto id = static_cast<uint8_t>(cmd);
    if (id >= kShellSlots) return true;   // an id outside the table cannot happen (static_assert above); a stray one counts as driving
    switch ((kShellKindBits[id / 4] >> (2 * (id % 4))) & 3u) {
    case 0: return false;
    case 1: return true;
    case 2:
        for (size_t i = 0; i < kShellOpsRows; i++)
            if (kShellOps.cmd[i] == id)
                return !p.empty() && (p[0] >= 32 || ((static_cast<uint32_t>(static_cast<int32_t>(kShellOps.ops[i])) >> p[0]) & 1u));
        return true;
    default:
        if (cmd == Cmd::ChargerTest)
            return (!p.empty() && p[0] == kChargerTestStartReq && p.size() <= 2) || (p.size() == 1 && p[0] == kChargerTestCancelReq);
        // FC: status, the VOOC monitor read and the SVOOC status / log read; the rest drive
        if (p.empty()) return false;
        if (p[0] == kFcVooc) return p.size() == 3;   // [4, page, on]: switches the monitor
        if (p[0] == kFcSvooc) return p.size() > 1 && (p[1] == kSvoocStart || p[1] == kSvoocStop);
        return p[0] != kFcStatus;
    }
}
struct MatchSnapshot {
    uint8_t caps_seen = 0, request_seen = 0, sink_ok = 0, flags = 0, verdict = 0, rows = 0, want_pos = 0;
    uint16_t want_mv = 0, want_ma = 0, need_ma = 0, have_ma = 0, src_max_mv = 0, src_max_w = 0;
    std::array<uint8_t, kMatchMaxRows> row{};
};
constexpr size_t kMaxSinkPdos = 7;
struct IdentifyProgress {
    uint8_t state = 0, step = 0, ok_mask = 0, skipped_mask = 0, retries = 0, num_sink_pdos = 0;
    std::array<uint32_t, kMaxSinkPdos> sink_pdos{};
    uint32_t revision = 0;
    // Op 3 (the first part's 38 B plus these would overflow kMaxRspPayload): the full step masks (bits past 7), the
    // dual-role reasons (pd::kIdDrp*) and the Sink_Capabilities_Extended block.
    uint16_t ok_full = 0, skipped_full = 0;
    uint8_t dual_role = 0, sink_ext_len = 0;
    std::array<uint8_t, 24> sink_ext{};
};
struct IdentifyResult { Status status = Status::Ok; uint8_t err = 0; IdentifyProgress progress{}; };   // err: pd::Err of a refusal, sent as the one-byte payload
constexpr uint8_t kRereadMaxMask = 31;   // five steps (pd::kRereadMaskAll)
constexpr uint8_t kSinkCapExtMaxMode = 2;   // pd::SinkCapExtMode: 0 Silent, 1 Skedb, 2 NotSupported
struct RereadInfo {
    uint8_t state = 0, step = 0, mask = 0, ok_mask = 0, skipped_mask = 0, pdos_before = 0, pdos_last = 0, caps_rx = 0, flags = 0;
};
struct RereadResult { Status status = Status::Ok; RereadInfo info{}; std::span<const uint8_t> read{}; };   // read: op 9's record

// Lab-only Apple charger readout (SVID 0x05AC, k2/pd/apple_readout.hpp). why/reads/ok mirror
// pd::AppleInfo; the six strings are NUL-terminated on the wire (the serial is a result field only -
// it never goes into a binlog %s).
struct AppleReadInfo {
    uint8_t armed = 0, why = 0, reads = 0, ok = 0;
    std::string_view maker{}, product{}, fw{}, hw{}, field90{}, serial{};
};
struct AppleReadResult { Status status = Status::Ok; uint8_t refusal = 0; AppleReadInfo info{}; };   // refusal: pd::AppleRefusal as the one-byte payload

// PD limiter (Cmd::PdLimit). The view points at the driver's own status (never copied).
constexpr uint8_t kLimitStatus = 0, kLimitArm = 1, kLimitOff = 2, kLimitArmCfg = 3;
constexpr uint8_t kLimitConfig = 4;   // reply: the armed config in pd::lim_pack's form (the no-limit default while off)
constexpr size_t kLimitCfgBytes = 1 + pd::kLimPackBytes;   // op, then pd::lim_pack's form
constexpr size_t kLimitRspBytes = 20 + 4 * 7;   // 7 bytes of state, limit / request mW and RDO as u32, then seven forged PDO slots
static_assert(kLimitRspBytes <= kMaxRspPayload);
struct LimitView { Status status = Status::Ok; uint8_t refusal = 0; const pd::LimStatus* s = nullptr; };

#if K2_OPPO_PROBE
// Lab-only OPPO / OnePlus probe (Cmd::OppoProbe). The result is the sink's own record (never copied: `r` points at it).
constexpr uint8_t kOppoStatus = 0, kOppoStart = 1, kOppoStop = 2, kOppoPower = 3;
constexpr uint8_t kOppoFlagSkipSwap = 1;   // start flags
constexpr uint8_t kOppoParts = 6;          // part 0 the header, 1..3 the Auth / Power / Exapdo answers, 4 caps before, 5 caps after
struct OppoView { Status status = Status::Ok; uint8_t refusal = 0; bool running = false; const pd::oppo::Result* r = nullptr; };
// `pd oppo-power`: err = pd::Err of the trigger, why = pd::oppo::Refusal, pos / mv / ma = the advertised point asked for.
struct OppoPowerResult { Status status = Status::Ok; uint8_t err = 0, why = 0, pos = 0; uint16_t mv = 0, ma = 0; };
#endif   // K2_OPPO_PROBE

// STOP reply: what was active before (stop::kTest | kFc | kPd | kSpoof), the latest VBUS sample after the actions, and
// whether the measured FC release window is still open (the VBUS then may not have settled yet).
using StopInfo = k2::stop::Report;
// LEASE reply: the host dead-man lease (k2/core/lease.hpp): armed, seconds left (rounded up), the length, why the last one ended.
using LeaseInfo = k2::lease::Info;

// Screenshot request option byte (optional payload) and the transport byte the reply carries after the format: with
// kShotOptCdc the host asks for the stream on the CDC bulk pipe (it must have the port open), with kShotOptCdcPacked it
// also accepts compact bulk chunk headers instead of 64-byte HID frames. Without the option, or when the port is not
// open, the stream uses HID reports.
constexpr uint8_t kShotOptCdc = 1, kShotOptCdcPacked = 2;
// The one payload byte of a refused Screenshot (Busy): a bare Busy is a second capture in flight (worth a retry); this one
// is a PD timing run on the wire (charger test, PD Spec, PD Stress...), which a 2.4 s capture would stall. Append-only.
constexpr uint8_t kShotRefusedTiming = 1;
constexpr uint8_t kShotViaHid = 0, kShotViaCdc = 1, kShotViaCdcBulk = 2;
constexpr uint8_t kShotBulkMagic[3] = {0xA6, 0x4B, 0x8A};
constexpr size_t kShotBulkHeader = 8;
constexpr size_t kShotBulkChunk = 512;

inline void build_bulk_header(std::span<uint8_t> out, uint8_t seq, uint8_t strip, uint8_t flags, uint16_t len) {
    if (out.size() < kShotBulkHeader) return;
    out[0] = kShotBulkMagic[0]; out[1] = kShotBulkMagic[1]; out[2] = kShotBulkMagic[2];
    out[3] = seq; out[4] = strip; out[5] = flags;
    out[6] = static_cast<uint8_t>(len & 0xFF);
    out[7] = static_cast<uint8_t>(len >> 8);
}

struct ScreenInfo { uint16_t width = 240, height = 240; uint8_t strip_rows = 4; uint8_t num_strips = 60; uint8_t transport = kShotViaHid; };

// Writes one stream frame of a screenshot into `out` (zero padded).
size_t build_stream_frame(std::span<uint8_t, kFrameSize> out, uint8_t seq, uint8_t strip, uint8_t flags,
                          std::span<const uint8_t> rle = {});

// Writes one stream frame of a ripple capture into `out` (zero padded): the index of the first
// sample, then up to kRippleChunk samples. Returns the number of meaningful bytes.
size_t build_ripple_frame(std::span<uint8_t, kFrameSize> out, uint8_t seq, uint16_t offset,
                          std::span<const uint16_t> samples);

// Payload encoders: return the number of bytes written (never more than out.size()).
size_t encode_ping(std::span<uint8_t> out, const PingInfo &p);
size_t encode_ping_hw(std::span<uint8_t> out, const PingInfo &p);
size_t encode_charger_test(std::span<uint8_t> out, const ChargerTestSnapshot&, uint8_t start, bool rows,
                           uint8_t schema = kChargerTestSchema);
size_t encode_state(std::span<uint8_t> out, const StateInfo &s);
size_t encode_pdo(std::span<uint8_t> out, const PdoSnapshot &s, uint8_t index);
size_t encode_screen_info(std::span<uint8_t> out, const ScreenInfo &i);
size_t encode_emarker(std::span<uint8_t> out, const EmarkerSnapshot &e, uint8_t part);
size_t encode_identity(std::span<uint8_t> out, const IdentitySnapshot &s);
size_t encode_pd_trigger(std::span<uint8_t> out, const PdTriggerSnapshot &s);
size_t encode_match(std::span<uint8_t> out, const MatchSnapshot &s);
size_t encode_usb_link(std::span<uint8_t> out, const UsbLinkSnapshot &s, bool detail);
size_t encode_memory(std::span<uint8_t> out, const MemorySnapshot &s);
size_t encode_fs_check(std::span<uint8_t> out, const FsCheckInfo &c);
size_t encode_fs_scrub(std::span<uint8_t> out, const FsScrubInfo &s);
size_t encode_power(std::span<uint8_t> out, const PowerSnapshot &s);
size_t encode_identify_progress(std::span<uint8_t> out, const IdentifyProgress &p);
size_t encode_identify_ext(std::span<uint8_t> out, const IdentifyProgress &p);
size_t encode_reread(std::span<uint8_t> out, const RereadInfo &i);
size_t encode_pd_detach(std::span<uint8_t> out, const PdDetachResult &r);
size_t encode_apple_read(std::span<uint8_t> out, const AppleReadInfo &i, uint8_t part);   // part 0 header, 1..6 one field each
#if K2_OPPO_PROBE
size_t encode_oppo(std::span<uint8_t> out, const OppoView &v, uint8_t part);   // part 0 header, 1..5 one word list each
#endif
size_t encode_stop(std::span<uint8_t> out, const StopInfo &s);   // 6 bytes: active, vbus_mv i32 LE, fc_release_busy
#if K2_PDLIMIT
size_t encode_pd_limit(std::span<uint8_t> out, const LimitView &v);   // kLimitRspBytes: armed, state, why, injections, rejects, ignores, forged_n, req_pos | u32 limit_mw, req_mw, req_rdo | 7 x u32 forged PDOs (unused slots 0)
#endif
size_t encode_lease(std::span<uint8_t> out, const LeaseInfo &l);   // 6 bytes: armed, left_s u16 LE, length_s u16 LE, ended
size_t encode_adc_raw(std::span<uint8_t> out, const AdcRawSnapshot &a);
size_t encode_vconn(std::span<uint8_t> out, const VconnSnapshot &v);
size_t encode_epr_info(std::span<uint8_t> out, const EprInfoSnapshot &s);
size_t encode_lcd(std::span<uint8_t> out, const LcdSnapshot &s);
size_t encode_loop(std::span<uint8_t> out, const LoopSnapshot &s);   // kLoopSnapshotBytes, the layout of LoopSnapshot
size_t encode_stages(std::span<uint8_t> out, const StageSnapshot &s);
size_t encode_flash(std::span<uint8_t> out, const FlashSnapshot &s);   // 25 bytes   // kStageSnapshotHead + n, the layout of StageSnapshot
// DebugCcProbe reply: flags(1) n(1) sw0(1) sw1(1) pc(1) modes(2) of the snapshot that was restored, then n samples of
// t_us(4) cc1_raw(2) cc2_raw(2) vbus_mv(2) st0_cc1(1) st0_cc2(1). At most 7 + 4 * 12 = 55 bytes.
size_t encode_cc_probe(std::span<uint8_t> out, const ccprobe::Result &r);
// EmarkerProbe reply: refusal(1) flags(1) n(1) sw0(1) sw1(1) pc(1) vconn_pc(1) vbus_max_mv(2) of the snapshot that was
// restored (flags bit0 aborted by VBUS, bit1 restored), then n samples of cc1_raw(2) cc2_raw(2); raw ADC counts, 0xFFFF =
// no reading. Phase order: idle x3, VCONN on CC1 x3, VCONN on CC2 x3. At most 9 + 9 * 4 = 45 bytes.
size_t encode_ra_probe(std::span<uint8_t> out, const raprobe::Result &r);
size_t encode_fc(std::span<uint8_t> out, const FcInfo &i);
size_t encode_store(std::span<uint8_t> out, const StoreInfo &i);
size_t encode_factory_wipe(std::span<uint8_t> out, const FactoryWipeInfo &i);
size_t encode_lab(std::span<uint8_t> out, const LabResult &r);
size_t encode_sniff(std::span<uint8_t> out, const SniffInfo &r);
size_t encode_listen(std::span<uint8_t> out, const ListenInfo &r);
size_t encode_lab_tune(std::span<uint8_t> out, uint8_t knob, uint32_t value);   // Lab op 3: knob, value u32 LE
size_t encode_vooc(std::span<uint8_t> out, const VoocSnapshot &v, uint8_t page);   // vooc-monitor: FC op 4, one page
size_t encode_svooc(std::span<uint8_t> out, const SvoocSnapshot &v);   // svooc-trigger: FC op 5, the summary
size_t encode_svooc_timing(std::span<uint8_t> out, const SvoocSnapshot &v);   // op 5 / 0 page 1: stall and D- release counts
size_t encode_svooc_asks(std::span<uint8_t> out, const SvoocSnapshot &v);     // op 5 / 0 page 2: the 0x86 asks and the ceiling
size_t encode_svooc_log(std::span<uint8_t> out, uint16_t kept, uint16_t from, std::span<const svooc::PairRow> rows);   // op 5 / 3
size_t encode_ufcs(std::span<uint8_t> out, const UfcsInfo &i);   // status block: state verdict class start blob_len(2) nfields
// One tuner field: field(1) value(4) lo(4) hi(4) default(4); lo / hi / default come from ufcs::kFields.
size_t encode_ufcs_field(std::span<uint8_t> out, uint8_t field, uint32_t value);
size_t encode_pdstress(std::span<uint8_t> out, const PdStressInfo &i);   // the 19-byte status block (PD Stress)
size_t encode_pdspec(std::span<uint8_t> out, const PdSpecInfo &i);       // the 17-byte status block (PD Spec Check)
size_t encode_ripple(std::span<uint8_t> out, uint8_t code, const RippleInfo &r);

// Cmd::ChargerCable: the backend's status and the identity state after the (optional) set.
struct ChargerCableReply {
    Status status = Status::Ok;
    ctcable::Info info;
};
size_t encode_charger_cable(std::span<uint8_t> out, const ctcable::Info &i);

// Cmd::ChargerSvoocCap: the stage's mode for the next run and the result of the latest one (charger_test::Evidence).
struct ChargerSvoocCap {
    uint8_t mode = 0;     // svooc_ceiling::Mode
    uint8_t end = 0;      // svooc_ceiling::End (0 = the stage did not run)
    uint8_t why = 0;      // the svooc::Refusal (End::Refused) or svooc::Abort (End::Aborted) behind the end
    uint8_t asks = 0;     // 0x86 asks the K2 made
    uint16_t word = 0;    // the highest ask the session went on under, 100 mA per count (0 = none)
    uint16_t vmax_mv = 0; // the highest VBUS the trigger saw (appended)
    uint16_t stop_ms = 0; // the adapter's last D+/D- edge, ms after the wake: "stopped at" (appended)
    uint8_t ident = 0;    // the VOOC family's ident command of the run's detection row, 0 = none heard (appended 2026-11-15)
    uint8_t oppo_cable = 0;   // reserved, always 0 (older firmware: 1 = the VOOC family wore the OnePlus cable, 2 = with no PD link)
    uint16_t oppo_auth = 0;   // reserved, always 0 (older firmware: the unanswered SOP' challenges 0x22D9A11F)
};
struct ChargerSvoocCapReply {
    Status status = Status::Ok;
    ChargerSvoocCap info;
};
struct ChargerSweepDepthReply {
    Status status = Status::Ok;
    uint8_t depth = 0;
};
constexpr size_t kChargerSvoocCapLen = 14;
size_t encode_charger_svooc_cap(std::span<uint8_t> out, const ChargerSvoocCap &c);

// Cmd::ChargerHunt: request [slot]; reply run_id(4), count(1) = refused hunt rows held, then the slot's evidence when slot < count:
// step, cause, answer, last_step, caps, pos, type (u8 each), flags, apdo_ma, req_mv, req_ma, cable_ma, authed_ms, answer_ms (u16
// each), apdo, rdo (u32 each). charger_test::HuntEvidence field for field; a slot at or past the count returns the header only.
inline constexpr size_t kHuntSlotBytes = 7 + 7 * 2 + 2 * 4;   // 29
static_assert(5 + kHuntSlotBytes <= kMaxRspPayload);
struct ChargerHuntReply {
    Status status = Status::Ok;
    uint32_t run_id = 0;
    uint8_t count = 0;
    charger_test::HuntEvidence slot;   // valid when the asked slot < count
};
size_t encode_charger_hunt(std::span<uint8_t> out, const ChargerHuntReply &r, bool with_slot);

// What the firmware (or a test fake) provides to the dispatcher. A duck-typed seam rather than
// a virtual class: no vtables, no __cxa_pure_virtual in the image.
template <class B>
concept Backend = requires(B &b, uint8_t u8, uint16_t u16, bool on) {
    { b.ping() } -> std::same_as<PingInfo>;
    { b.charger_test_results() } -> std::same_as<ChargerTestSnapshot>;
    { b.charger_test_view() } -> std::same_as<ChargerTestView>;   // 0x0B req [3]: the wizard / run chrome (a read, never moves anything)
    { b.charger_test_start(u8) } -> std::same_as<ChargerTestStartReply>;   // 0x0B req [4, flags]: the device's own START (confirmed)
    { b.charger_test_cancel() } -> std::same_as<uint8_t>;                  // 0x0B req [5]: the device's own stop; kCtStop*
    { b.charger_units(std::span<const uint8_t>{}) } -> std::same_as<Status>;   // unit order of the next run (empty = default)
    { b.charger_sweep(true) } -> std::same_as<Status>;       // retired PPS deep sweep: off = Ok, on = BadArg (PD Spec sweeps)
    { b.charger_avs_sweep(true) } -> std::same_as<Status>;   // retired AVS deep sweep: off = Ok, on = BadArg
    { b.charger_scp_sweep(true) } -> std::same_as<Status>;   // the SCP deep sweep of the next run (the level sets it; on below Deep = BadArg)
    { b.charger_sweep_depth(static_cast<const uint8_t *>(nullptr)) } -> std::same_as<ChargerSweepDepthReply>;   // the sweep step of the next run; null = read
    { b.charger_level(u8) } -> std::same_as<Status>;         // the level of the next run (charger_test::Level; sets the sweeps)
    { b.charger_cable(static_cast<const ctcable::Choice *>(nullptr)) } -> std::same_as<ChargerCableReply>;   // null = read only
    { b.charger_svooc_cap(static_cast<const uint8_t *>(nullptr)) } -> std::same_as<ChargerSvoocCapReply>;   // the SVOOC ceiling stage; null = read only
    { b.charger_hunt(u8) } -> std::same_as<ChargerHuntReply>;   // evidence of refused hunt row `u8`
    { b.press(u8, u16) } -> std::same_as<Status>;
    { b.state() } -> std::same_as<StateInfo>;
    { b.session() } -> std::same_as<SessionInfo>;   // 0x03 req [1]: the session chrome (a read, never moves anything)
    { b.diag() } -> std::same_as<DiagInfo>;         // 0x03 req [2]: the Diag page counters (a read)
    { b.keys() } -> std::same_as<KeysInfo>;         // 0x03 req [3]: the strip labels (a read)
    { b.calibration_info() } -> std::same_as<CalibrationInfo>; // 0x03 req [4]: boot-time settings EEPROM trims
    { b.pdos() } -> std::same_as<PdoSnapshot>;
    { b.emarker() } -> std::same_as<EmarkerSnapshot>;
    { b.identity() } -> std::same_as<IdentitySnapshot>;
    { b.action(u8, true) } -> std::same_as<Status>;
    { b.link_reset(true) } -> std::same_as<uint8_t>;   // ACTION 8: Ui::LinkResetResult (confirm = the second press)
    { b.epr_read() } -> std::same_as<uint8_t>;          // ACTION 9: Ui::PresentResult
    { b.settings() } -> std::same_as<setwire::Values>;   // 0x38: every Settings row, a read
    { b.settings_write(u8, u16, true) } -> std::same_as<Status>;   // 0x38 [1, ...]: one row (checked by the dispatcher); confirm
    { b.set_page(u8) } -> std::same_as<Status>;
    { b.reboot() } -> std::same_as<void>;
    { b.debug_fault(u8) } -> std::same_as<void>;  // the fault follows the response
    { b.dfu_enter(u8) } -> std::same_as<void>;    // reset mode; the reset follows the response
    { b.factory_wipe(u8) } -> std::same_as<FactoryWipeInfo>;   // runs the wipe now; on success DFU follows the response
    { b.flash_read(uint32_t{}, std::span<uint8_t>{}) } -> std::same_as<void>;   // copies memory-mapped flash; the dispatcher checks the window
    { b.boot_text(on) } -> std::same_as<uint16_t>;   // renders the K2B1 text when true (offset 0) and returns its length
    { b.boot_text_read(u16, std::span<uint8_t>{}) } -> std::same_as<void>;   // copies bytes of the held text from the offset
    { b.boot_sample_count() } -> std::same_as<uint16_t>;
    { b.boot_sample(u16) } -> std::same_as<bootinfo::PowerSample>;
    { b.screenshot() } -> std::same_as<Status>;
    { b.screen_info() } -> std::same_as<ScreenInfo>;
    { b.debug_fake_pdos(u8) } -> std::same_as<Status>;
    { b.debug_pd_msg(u8, u16, std::span<const uint8_t>{}) } -> std::same_as<Status>;
    { b.debug_cc_matrix(u8, u16) } -> std::same_as<Status>;
    { b.debug_vconn(u8) } -> std::same_as<VconnSnapshot>;
    { b.debug_epr_info(u8) } -> std::same_as<EprInfoSnapshot>;
    { b.debug_lcd() } -> std::same_as<LcdSnapshot>;
    { b.debug_loop(u8, on) } -> std::same_as<LoopSnapshot>;   // page whose longest pass to report, reset after the read
    { b.ra_probe(std::declval<const raprobe::Args &>(), std::declval<raprobe::Result &>()) } -> std::same_as<Status>;
#if K2_EEPROM_READ
    { b.eeprom_probe(u8, std::declval<eeprom::Probe &>()) } -> std::same_as<eeprom::Err>;   // lab-only: address-only probes of 0x50..0x57 + sample reads, read-only
    { b.eeprom_read(u8, std::declval<const eeprom::Addr &>(), std::span<uint8_t>{}) } -> std::same_as<eeprom::Err>;   // random-address read, never a write
#endif
#if K2_EEPROM_WRITE
    { b.eeprom_page_cas(uint16_t{}, std::declval<const eeprom::Page &>(), std::declval<const eeprom::Page &>()) } -> std::same_as<eeprom::PageResult>;   // the restore's page write (compare-and-swap)
#endif
#if K2_EEPROM_CAL_CLEAR
    { b.eeprom_cal_clear(std::declval<std::span<const uint8_t, eeprom::kCalLen>>()) } -> std::same_as<eeprom::CalResult>;   // the one write: compare-and-swap of 12 fixed bytes
#endif
    { b.debug_link(on) } -> std::same_as<Status>;
    { b.debug_vbus_glitch() } -> std::same_as<Status>;   // DebugLink op 2: the running charger test's next VBUS sample reads 0 mV
    { b.debug_mcu_temp(std::int16_t{}) } -> std::same_as<Status>;   // DebugLink op 3 [deci-C i16]: the heat warning's lab reading (-32768 off)
    { b.log_enabled() } -> std::same_as<bool>;
    { b.set_log(on) } -> std::same_as<void>;
    { b.adc_raw() } -> std::same_as<AdcRawSnapshot>;
    { b.ripple(u8) } -> std::same_as<Status>;     // runs the capture, keeps the samples
    { b.ripple_info() } -> std::same_as<RippleInfo>;
    { b.identify_device(u8) } -> std::same_as<IdentifyResult>;
    { b.reread(u8, u8) } -> std::same_as<RereadResult>;   // op (0 status, 1 start, 2 abort), step mask
#if K2_PDLIMIT
    { b.pd_limit(u8, std::declval<const pd::LimConfig &>()) } -> std::same_as<LimitView>;   // op 0 status, 1/3 arm, 2 off
#endif
    { b.apple_read(u8) } -> std::same_as<AppleReadResult>;   // lab-only: op 0 status, 1 arm + re-request the current contract
#if K2_OPPO_PROBE
    { b.oppo_probe(u8, std::declval<const pd::oppo::Config &>()) } -> std::same_as<OppoView>;   // lab-only: op 0 status, 1 start, 2 stop
    { b.oppo_power(u16, u16, on) } -> std::same_as<OppoPowerResult>;   // lab-only: mv, ma (0 = the slot's maximum), confirm
#endif
    { b.pd_request(u8, u16, u16, on, on) } -> std::same_as<PdOpResult>;   // pos, mv, ma, confirm, over_load (lab only)
    { b.pd_release() } -> std::same_as<PdOpResult>;
    { b.pd_detach() } -> std::same_as<PdDetachResult>;
    { b.stop() } -> std::same_as<StopInfo>;   // the one-call stop (k2/core/stop.hpp)
    { b.lease_touch() } -> std::same_as<void>;   // any valid request from the host refreshes a running lease
    { b.lease_arm() } -> std::same_as<void>;   // an accepted command that can hold the output above 5 V arms it
    { b.lease(u8, u16) } -> std::same_as<LeaseInfo>;   // op 0 status, op 1 set the length (seconds); returns the state
    { b.pd_hard_reset(u8) } -> std::same_as<PdOpResult>;   // flags byte: kPdFlagConfirm | kPdFlagResetInline (0 for the shell/UI paths)
    { b.pd_handback(u8) } -> std::same_as<HandbackResult>;  // flags byte: kPdFlagConfirm only; the verdict is the reply payload
    { b.pd_attach(u16, u16, on, std::declval<port_cable::Want>()) } -> std::same_as<PdAttachResult>;   // mv, ma, confirm, cable (port_cable::kKeep = none sent): refusal = status + err, no snapshot
    { b.pd_trigger() } -> std::same_as<PdTriggerSnapshot>;
    { b.match_info() } -> std::same_as<MatchSnapshot>;
    { b.usb_link() } -> std::same_as<UsbLinkSnapshot>;
    { b.memory() } -> std::same_as<MemorySnapshot>;   // the cached memstat figures, no scan
    { b.power() } -> std::same_as<PowerSnapshot>;   // the idle machine and its settings, nothing changes
    { b.power_set(std::declval<const PowerSet &>()) } -> std::same_as<void>;   // apply the masked fields (range checked by the dispatcher)
    { b.fc_cmd(u8, u8, u16, u8) } -> std::same_as<Status>;   // op, proto, mV, flags (kFcConfirm | kFcAllowInline)
    { b.fc_info() } -> std::same_as<FcInfo>;
    { b.vooc_monitor(u8) } -> std::same_as<VoocSnapshot>;   // vooc-monitor: 0 off, 1 on, 2 keep; then the summary
    { b.svooc_start(u8, on, std::declval<const svooc::Params &>()) } -> std::same_as<svooc::Refusal>;   // svooc-trigger: cap seconds (0 = 20), USB-A waiver, responder parameters (unclamped); the confirm is checked first
    { b.svooc_stop() } -> std::same_as<void>;
    { b.svooc_info() } -> std::same_as<SvoocSnapshot>;
    { b.svooc_pairs(u16, std::declval<std::span<svooc::PairRow>>()) } -> std::same_as<size_t>;   // pair rows from an index; returns the count written
    // The SuperVOOC trigger holds D+/D- (or watches VBUS come back): the dispatcher answers Busy to every op that drives or
    // claims D+/D-, the sniffer or the output load (fc scan / trigger, vooc switch, lab sniff 0/1/3, lab load, UFCS probe,
    // the FcScan action) before the backend sees it.
    { b.lines_locked() } -> std::same_as<bool>;
    { b.store_cmd(u8, u8) } -> std::same_as<StoreInfo>;   // op (list / save-emarker / save-log), slot unused
    { b.lab_load(uint8_t{}, uint16_t{}) } -> std::same_as<LabResult>;   // PA8 load probe
    { b.lab_sniff(uint8_t{}) } -> std::same_as<SniffInfo>;               // D+/D- edge capture
    { b.lab_listen(uint8_t{}, uint8_t{}, uint8_t{}, uint8_t{}) } -> std::same_as<ListenInfo>;   // listen attach: sub, secs, port, flags
    { b.ufcs_info() } -> std::same_as<UfcsInfo>;
    { b.ufcs_get(u8) } -> std::same_as<std::uint32_t>;                   // field index (checked by the dispatcher)
    { b.ufcs_set(u8, std::uint32_t{}) } -> std::same_as<Status>;         // field, value (range checked); Busy while a probe runs
    { b.ufcs_op(u8) } -> std::same_as<Status>;                           // kUfcsReset / kUfcsProbe / kUfcsStop
    { b.ufcs_ask(u8) } -> std::same_as<Status>;                          // the live session asks its first n questions; Busy without one
    { b.ufcs_read(uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // blob bytes from off, returns how many
    { b.ufcs_msgs(std::span<uint8_t>{}) } -> std::same_as<size_t>;                // live(1) + ufcs::Answers
    { b.pdstress_info() } -> std::same_as<PdStressInfo>;                  // PD Stress status block
    { b.loopprobe_len() } -> std::same_as<uint16_t>;                      // bytes of the stored loop probe file, 0 = none
    { b.loopprobe_read(uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // file bytes from off, returns how many
    { b.hostreport_len() } -> std::same_as<uint16_t>;                     // bytes of the stored Host report file, 0 = none
    { b.hostreport_read(uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;
    { b.pdstress_start(PdStressStart{}) } -> std::same_as<Status>;        // Busy when another tool owns the ports; other refusals are in info().start
    { b.pdstress_stop() } -> std::same_as<void>;                          // never refused
    { b.pdstress_read(uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // result blob bytes from off, returns how many
    { b.pdspec_info() } -> std::same_as<PdSpecInfo>;                      // PD Spec Check status block
    { b.pdspec_start(PdSpecStart{}) } -> std::same_as<Status>;            // Busy when another tool owns the ports; other refusals are in info().start
    { b.pdspec_stop() } -> std::same_as<void>;                            // never refused
    { b.pdspec_read(uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;     // result blob bytes from off, returns how many
    { b.pdspec_saved_len(uint16_t{}) } -> std::same_as<uint16_t>;                   // the saved run file of card no (0 = the newest), 0 = none
    { b.pdspec_saved_read(uint16_t{}, uint16_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // its bytes from off
    { b.pdspec_seen(uint16_t{}) } -> std::same_as<PdSpecSeen>;                       // the seen record of card no's run (0 = the newest)
    { b.qrtest_show(u8, u8, u8) } -> std::same_as<Status>;   // version, px, quiet: open the full-screen test QR page
    { b.qrtest_stop() } -> std::same_as<bool>;               // pop the test page when it is showing
    { b.blackbox(u8, std::uint32_t{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // op, arg, out; returns the payload size
    { b.timing_busy() } -> std::same_as<bool>;   // a PD timing run owns the link: store_read commands answer Busy
    { b.shot_busy() } -> std::same_as<bool>;     // a PD timing run is on the wire now: Screenshot answers Busy + kShotRefusedTiming
    { b.ports_busy() } -> std::same_as<bool>;   // a charger test or an FC release owns the link (Ui::ports_busy)
    { b.emlib(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // whole request payload (checked), out; returns the payload size
    { b.cards(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape as emlib
    { b.twin(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;    // same shape as emlib (Cmd::Twin, validated by the dispatcher)
    { b.transcap(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape as emlib
    { b.diagnose(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape (Cmd::Diagnose)
    { b.trace_hid(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape (Cmd::TraceHid, validated by the dispatcher)
    { b.battery(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;    // same shape (Cmd::Battery)
    { b.guard(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;      // same shape (Cmd::Guard)
    { b.mi_cable_auth(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape (Cmd::MiCableAuth, validated by the dispatcher)
    { b.cdc_stream(std::span<const uint8_t>{}, std::span<uint8_t>{}) } -> std::same_as<size_t>;   // same shape (Cmd::CdcStream, validated by the dispatcher)
};

namespace detail {
static_assert(std::endian::native == std::endian::little);
inline uint16_t rd16(const uint8_t *p) { uint16_t v; __builtin_memcpy(&v, p, 2); return v; }
inline uint32_t rd32(const uint8_t *p) { uint32_t v; __builtin_memcpy(&v, p, 4); return v; }
inline void wr16(uint8_t *p, uint16_t v) { __builtin_memcpy(p, &v, 2); }
inline void wr32(uint8_t *p, uint32_t v) { __builtin_memcpy(p, &v, 4); }

// Compact 2-register request context: `buf` aliases `out.data() + kRspHeader` directly (zero-copy, saves 58 B stack).
struct Req {
    const uint8_t *p;
    uint8_t *buf;
    uint8_t len;
    Cmd cmd;
    std::span<const uint8_t> payload() const { return {p, len}; }
    std::span<uint8_t> span() const { return {buf, kMaxRspPayload}; }
};

// Handler return encoding:
//   >= 0: Status::Ok with payload length `r` already written at `buf[0..r-1]`.
//   < 0:  `u = uint32_t(-r)`: Status = Status(u & 0xFF), payload length = u >> 8.
constexpr int32_t rsp_err(Status st, size_t len = 0) {
    return -static_cast<int32_t>(static_cast<uint32_t>(st) | (static_cast<uint32_t>(len) << 8));
}
inline constexpr int32_t kErrBadLen  = rsp_err(Status::BadLength);
inline constexpr int32_t kErrBadArg  = rsp_err(Status::BadArg);
inline constexpr int32_t kErrBusy    = rsp_err(Status::Busy);
inline constexpr int32_t kErrConfirm = rsp_err(Status::NeedConfirm);
inline constexpr int32_t kErrUnknown = rsp_err(Status::UnknownCmd);

[[gnu::noinline]] int32_t rsp_buf(Status st, size_t len);
[[gnu::noinline]] int32_t rsp_byte(uint8_t *buf, Status st, uint8_t v);
[[gnu::noinline]] int32_t rsp_ok_byte(uint8_t *buf, uint8_t v);
[[gnu::noinline]] int32_t rsp_status_or_byte(uint8_t *buf, Status st, uint8_t v);
[[gnu::noinline]] int32_t rsp_copy_ok(uint8_t *buf, const uint8_t *src, size_t n);
[[gnu::noinline]] int32_t rsp_opt_refusal(uint8_t *buf, uint8_t st, uint8_t refusal);

using ChunkReader = size_t (*)(void *ctx, uint16_t off, std::span<uint8_t> dst);
struct ChunkSpec { uint8_t *buf; uint16_t off; uint16_t total; uint8_t hdr_off; uint8_t max_chunk; };

[[gnu::noinline]] bool finish_reply(uint8_t *out, uint8_t cmd, uint8_t seq, int32_t res);
[[gnu::noinline]] int32_t chunk_hdr(uint8_t *buf, size_t hdr_off, uint16_t off, uint16_t total, size_t n, size_t stride = 1);
[[gnu::noinline]] int32_t chunk_read(const ChunkSpec &c, ChunkReader reader, void *ctx);
[[gnu::noinline]] int32_t spec_read_empty(uint8_t *buf, uint32_t run, uint16_t off);

#if K2_EEPROM_WRITE || K2_EEPROM_CAL_CLEAR
struct CasRsp { uint8_t err, flags, len; const uint8_t *before, *after; };
[[gnu::noinline]] int32_t eeprom_cas_rsp(uint8_t *buf, const CasRsp &r);
#endif

[[gnu::noinline]] int parse_magic_reset(std::span<const uint8_t> p, uint32_t magic);
[[gnu::noinline]] Status check_sub_len(std::span<const uint8_t> p, size_t want);
[[gnu::noinline]] Status parse_power_set(std::span<const uint8_t> p, PowerSet &s);

[[gnu::noinline]] Status validate_charger_units(std::span<const uint8_t> p);
[[gnu::noinline]] Status validate_reread(std::span<const uint8_t> p);
[[gnu::noinline]] Status validate_fc_basic(std::span<const uint8_t> p);
[[gnu::noinline]] Status validate_svooc_start(std::span<const uint8_t> p, svooc::Params &sp);
[[gnu::noinline]] Status validate_emlib(std::span<const uint8_t> p, bool &needs_write);
[[gnu::noinline]] Status validate_cards(std::span<const uint8_t> p, bool &needs_write);
[[gnu::noinline]] Status validate_twin(std::span<const uint8_t> p, bool &needs_write);
[[gnu::noinline]] Status validate_blackbox(std::span<const uint8_t> p, uint32_t &arg);
[[gnu::noinline]] Status validate_transcap(std::span<const uint8_t> p);
[[gnu::noinline]] Status validate_trace_hid(std::span<const uint8_t> p);

template <Backend B>
[[gnu::noinline]] int32_t handle_control(const Req &q, B &backend) {
    const auto p = q.payload();
    switch (q.cmd) {
    case Cmd::Button: {
        const uint16_t ms = rd16(&p[1]);
        if (p[0] > 3 || ms < kMinPressMs || ms > kMaxPressMs) return kErrBadArg;
        const Status st = backend.press(p[0], ms);
        if (st != Status::Ok) return rsp_err(st);
        return rsp_copy_ok(q.buf, p.data(), 3);
    }
    case Cmd::Action: {
        const bool confirm = p.size() == 2 && p[1] != 0;
        if (p[0] == kActionLinkReset) {
            const uint8_t r = backend.link_reset(confirm);
            return r == kLinkResetNeedConfirm ? kErrConfirm : rsp_ok_byte(q.buf, r);
        }
        if (p[0] == kActionEprRead) return rsp_ok_byte(q.buf, backend.epr_read());
        if (action_needs_confirm(p[0]) && !confirm) return kErrConfirm;
        if (p[0] == kActionFcScan && backend.lines_locked()) return kErrBusy;
        const Status st = backend.action(p[0], confirm);
        if (st != Status::Ok) return rsp_err(st);
        if (p[0] == kActionFcScan) backend.lease_arm();
        return rsp_ok_byte(q.buf, p[0]);
    }
    case Cmd::SetPage:
        return rsp_status_or_byte(q.buf, backend.set_page(p[0]), p[0]);
    case Cmd::Reboot:
        backend.reboot();
        return 0;
    case Cmd::DfuEnter: {
        const int mode = parse_magic_reset(p, kDfuMagic);
        if (mode < 0) return mode == -1 ? kErrBadLen : kErrBadArg;
        backend.dfu_enter(static_cast<uint8_t>(mode));
        return 0;
    }
    case Cmd::Log:
        if (p.size() == 1) backend.set_log(p[0] != 0);
        return rsp_ok_byte(q.buf, backend.log_enabled() ? 1 : 0);
    case Cmd::Events:
        if constexpr (requires { backend.events(uint8_t{}, std::span<uint8_t>{}); }) {
            if (p[0] > events::kOpOff) return kErrBadArg;
            return static_cast<int32_t>(backend.events(p[0], q.span()));
        }
        return kErrUnknown;
    default:
        return kErrUnknown;
    }
}

// Keep keys() (part 3, calls Ui::labels() -> page virtuals) in its own frame so other snapshots never sit on its path.
template <Backend B>
[[gnu::noinline]] int32_t state_get_keys(uint8_t *buf, B &backend) {
    return static_cast<int32_t>(encode_keys(std::span<uint8_t>(buf, kMaxRspPayload), backend.keys()));
}

template <Backend B>
[[gnu::noinline]] int32_t state_get_snap(uint8_t part, uint8_t *buf, B &backend) {
    const std::span<uint8_t> o(buf, kMaxRspPayload);
    switch (part) {
    case 0: return static_cast<int32_t>(encode_state(o, backend.state()));
    case 1: return static_cast<int32_t>(encode_session(o, backend.session()));
    case 2: return static_cast<int32_t>(encode_diag(o, backend.diag()));
    case 4: return static_cast<int32_t>(encode_calibration(o, backend.calibration_info()));
    default: return kErrBadArg;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t state_get(const Req &q, B &backend) {
    const uint8_t part = q.len == 0 ? 0 : q.p[0];
    if (part == 3) return state_get_keys(q.buf, backend);
    return state_get_snap(part, q.buf, backend);
}

template <Backend B>
[[gnu::noinline]] int32_t state_pdos(const Req &q, B &backend) {
    const uint8_t index = q.len == 0 ? 0 : q.p[0];
    const PdoSnapshot snap = backend.pdos();
    if (index >= kMaxPdos || (index > 0 && index >= snap.num_pdos)) return kErrBadArg;
    return static_cast<int32_t>(encode_pdo(q.span(), snap, index));
}

template <Backend B>
[[gnu::noinline]] int32_t state_boot_info(const Req &q, B &backend) {
    const uint8_t part = q.p[0];
    const uint16_t off = rd16(&q.p[1]);
    if (part == kBootInfoText) {
        q.buf[0] = part;
        return chunk_read({q.buf, off, backend.boot_text(off == 0), 1, kBootInfoChunk},
            [](void *c, uint16_t o, std::span<uint8_t> d) -> size_t {
                static_cast<B *>(c)->boot_text_read(o, d);
                return d.size();
            }, &backend);
    }
    if (part == kBootInfoSamplePart) {
        const uint16_t total = backend.boot_sample_count();
        if (off > total) return kErrBadArg;
        const size_t n = std::min<size_t>(kBootInfoSamples, total - off);
        q.buf[0] = part;
        for (size_t i = 0; i < n; i++) {
            const bootinfo::PowerSample s = backend.boot_sample(uint16_t(off + i));
            uint8_t *d = &q.buf[6 + i * kBootInfoSampleBytes];
            wr16(d, s.vbus_mv); wr16(d + 2, s.cc1_mv); wr16(d + 4, s.cc2_mv); wr16(d + 6, s.aux_mv);
            d[8] = s.plus ? 1 : 0;
        }
        return chunk_hdr(q.buf, 1, off, total, n, kBootInfoSampleBytes);
    }
    return kErrBadArg;
}

template <Backend B>
[[gnu::noinline]] int32_t state_screenshot(const Req &q, B &backend) {
    if (backend.shot_busy()) return rsp_byte(q.buf, Status::Busy, kShotRefusedTiming);   // refused, never queued
    if constexpr (requires { backend.screenshot_opts(uint8_t{}); }) backend.screenshot_opts(q.len == 0 ? uint8_t{0} : q.p[0]);
    const Status st = backend.screenshot();
    if (st != Status::Ok) return rsp_err(st);
    return static_cast<int32_t>(encode_screen_info(q.span(), backend.screen_info()));
}

template <Backend B>
[[gnu::noinline]] int32_t state_power(const Req &q, B &backend) {
    if (q.len != 0) {
        PowerSet s;
        const Status vst = parse_power_set(q.payload(), s);
        if (vst != Status::Ok) return rsp_err(vst);
        backend.power_set(s);
    }
    return static_cast<int32_t>(encode_power(q.span(), backend.power()));
}

template <Backend B>
[[gnu::noinline]] int32_t state_settings(const Req &q, B &backend) {
    const auto p = q.payload();
    if (!p.empty() && p[0] == setwire::kOpWrite && p.size() == setwire::kWriteLen) {
        if (p[1] >= setwire::kCount || (p[4] & ~setwire::kFlagConfirm) ||
            !setwire::valid(static_cast<setwire::Id>(p[1]), rd16(&p[2])))
            return kErrBadArg;
        const Status st = backend.settings_write(p[1], rd16(&p[2]), (p[4] & setwire::kFlagConfirm) != 0);
        if (st != Status::Ok) return rsp_err(st);
    } else if (p.size() > 1 || (p.size() == 1 && p[0] != setwire::kOpRead)) {
        return kErrBadLen;
    }
    return static_cast<int32_t>(setwire::encode(q.span(), backend.settings()));
}

template <Backend B>
[[gnu::noinline]] int32_t state_other(const Req &q, B &backend) {
    const auto p = q.payload();
    const auto o = q.span();
    switch (q.cmd) {
    case Cmd::Ping: {
        if (!p.empty() && p[0] != 1) return kErrBadArg;
        const PingInfo info = backend.ping();
        return static_cast<int32_t>(p.empty() ? encode_ping(o, info) : encode_ping_hw(o, info));
    }
    case Cmd::GetEmarker: {
        const uint8_t part = p.empty() ? 0 : p[0];
        if (part > 4) return kErrBadArg;
        return static_cast<int32_t>(encode_emarker(o, backend.emarker(), part));
    }
    case Cmd::GetIdentity:
        return static_cast<int32_t>(encode_identity(o, backend.identity()));
    case Cmd::FactoryWipe: {
        const int mode = parse_magic_reset(p, kFactoryWipeMagic);
        if (mode < 0) return mode == -1 ? kErrBadLen : kErrBadArg;
        return static_cast<int32_t>(encode_factory_wipe(o, backend.factory_wipe(static_cast<uint8_t>(mode))));
    }
    case Cmd::FlashDump: {
        const uint32_t addr = rd32(p.data());
        const uint8_t n = p[4];
        if (n == 0 || n > kFlashDumpMax || addr < kFlashDumpBase || addr > kFlashDumpEnd - n)
            return kErrBadArg;
        __builtin_memcpy(q.buf, p.data(), 5);
        backend.flash_read(addr, std::span<uint8_t>(q.buf + 5, n));
        return static_cast<int32_t>(5 + n);
    }
    case Cmd::Memory:
        return static_cast<int32_t>(encode_memory(o, backend.memory()));
    case Cmd::UsbLink:
        if (!p.empty() && p[0] != 1) return kErrBadArg;
        return static_cast<int32_t>(encode_usb_link(o, backend.usb_link(), !p.empty()));
    case Cmd::PdMatch:
        return static_cast<int32_t>(encode_match(o, backend.match_info()));
    default:
        return kErrUnknown;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_state(const Req &q, B &backend) {
    switch (q.cmd) {
    case Cmd::GetState:   return state_get(q, backend);
    case Cmd::GetPdos:    return state_pdos(q, backend);
    case Cmd::BootInfo:   return state_boot_info(q, backend);
    case Cmd::Screenshot: return state_screenshot(q, backend);
    case Cmd::Power:      return state_power(q, backend);
    case Cmd::Settings:   return state_settings(q, backend);
    default:              return state_other(q, backend);
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_charger(const Req &q, B &backend) {
    const auto p = q.payload();
    switch (q.cmd) {
    case Cmd::ChargerTest: {
        if (!p.empty() && p[0] == kChargerTestStartReq && p.size() <= 2) {
            if (p.size() < 2 || !(p[1] & kCtStartConfirm)) return kErrConfirm;
            if (p[1] & ~(kCtStartConfirm | kCtStartAllTests)) return kErrBadArg;
            const auto s = backend.charger_test_start(p[1]);
            if (s.status != Status::Ok) return rsp_err(s.status);
            q.buf[0] = s.result; q.buf[1] = s.reason;
            wr16(q.buf + 2, s.refusal_mv);
            return static_cast<int32_t>(kChargerTestStartLen);
        }
        if (p.size() == 1 && p[0] == kChargerTestCancelReq) return rsp_ok_byte(q.buf, backend.charger_test_cancel());
        if (p.size() == 1 && p[0] == kChargerTestNowReq) return static_cast<int32_t>(encode_charger_test_now(q.span(), backend.charger_test_results()));
        if (p.size() == 2 && (p[0] == kChargerTestSpecReq || p[0] == kChargerTestSpecDetailReq || p[0] == kChargerTestSpecDetailTailReq)) {
            if (p[1] > 0) return kErrBadArg;   // retired with the PD spec stage: a run has no section (total 0)
            return static_cast<int32_t>(encode_charger_test_spec(q.span(), backend.charger_test_results(), p[0], p[1]));
        }
        // The ranges form (9) and the rows form (8) are retired with the PD spec stage: a run has none (total 0), the PD Spec tool's
        // blob (Cmd 0x5A) has them all.
        if (p.size() == 3 && (p[0] == kChargerTestSpecApdoReq
#if K2_SPECROWS
                              || p[0] == kChargerTestSpecRowsReq
#endif
                              )) {
            return spec_read_empty(q.buf, backend.charger_test_results().run_id, rd16(&p[1]));
        }
        if (!p.empty() && p.size() != 1 && p.size() != 9 && p.size() != 10) return kErrBadLen;
        if (p.size() == 1 && p[0] == kChargerTestViewReq) return static_cast<int32_t>(encode_charger_test_view(q.span(), backend.charger_test_view()));
        const bool modern = p.size() == 1 || p.size() == 10;
        if (modern && p[0] != kChargerTestSchema2) return kErrBadArg;
        const uint8_t schema = modern ? kChargerTestSchema2 : kChargerTestSchema;
        const bool rows = p.size() > 1;
        const auto s_p = modern ? p.subspan(1) : p;
        const auto s = backend.charger_test_results();
        const uint8_t start = rows ? s_p[0] : 0;
        if (rows && (rd32(&s_p[1]) != s.run_id || rd32(&s_p[5]) != s.revision)) return kErrBusy;
        if (start > charger_test_count(s, schema)) return kErrBadArg;
        return static_cast<int32_t>(encode_charger_test(q.span(), s, start, rows, schema));
    }
    case Cmd::ChargerUnits: {
        const Status vst = validate_charger_units(p);
        if (vst != Status::Ok) return rsp_err(vst);
        return rsp_status_or_byte(q.buf, backend.charger_units(p.subspan(1)), p[0]);
    }
    case Cmd::ChargerCable: {
        ctcable::Choice choice;
        if (!p.empty()) {
            if (p[0] > static_cast<uint8_t>(ctcable::Kind::Saved)) return kErrBadArg;
            choice = {static_cast<ctcable::Kind>(p[0]), rd16(&p[1])};
            if (!ctcable::valid(choice)) return kErrBadArg;
        }
        const auto r = backend.charger_cable(p.empty() ? nullptr : &choice);
        if (r.status != Status::Ok) return rsp_err(r.status);
        return static_cast<int32_t>(encode_charger_cable(q.span(), r.info));
    }
    case Cmd::ChargerSvoocCap: {
        if (!p.empty() && p[0] >= svooc_ceiling::kModeCount) return kErrBadArg;
        const auto r = backend.charger_svooc_cap(p.empty() ? nullptr : &p[0]);
        if (r.status != Status::Ok) return rsp_err(r.status);
        return static_cast<int32_t>(encode_charger_svooc_cap(q.span(), r.info));
    }
    case Cmd::ChargerHunt: {
        if (p[0] >= charger_test::kHuntSlots) return kErrBadArg;
        const auto r = backend.charger_hunt(p[0]);
        if (r.status != Status::Ok) return rsp_err(r.status);
        return static_cast<int32_t>(encode_charger_hunt(q.span(), r, p[0] < r.count));
    }
    case Cmd::ChargerSweep:
        if (p[0] > 1) return kErrBadLen;
        return rsp_status_or_byte(q.buf, backend.charger_sweep(p[0] != 0), p[0]);
    case Cmd::ChargerAvsSweep:
        if (p[0] > 1) return kErrBadLen;
        return rsp_status_or_byte(q.buf, backend.charger_avs_sweep(p[0] != 0), p[0]);
    case Cmd::ChargerScpSweep:
        if (p[0] > 1) return kErrBadLen;
        return rsp_status_or_byte(q.buf, backend.charger_scp_sweep(p[0] != 0), p[0]);
    case Cmd::ChargerLevel:
        if (p[0] >= charger_test::kLevelCount) return kErrBadArg;
        return rsp_status_or_byte(q.buf, backend.charger_level(p[0]), p[0]);
    case Cmd::ChargerSweepDepth: {
        if (!p.empty() && p[0] >= ctsweep::kDepthCount) return kErrBadArg;   // Phone (2, retired 2026-12-19): the backend refuses it
        const auto r = backend.charger_sweep_depth(p.empty() ? nullptr : &p[0]);
        return rsp_status_or_byte(q.buf, r.status, r.depth);
    }
    case Cmd::MiCableAuth:
        if ((p[0] == 0 && p.size() == 1) || (p[0] == 1 && p.size() == 10)) {
            if (p[0] == 1 && (p[1] > 1 || p[2] >= 10 || p[7] > 1 || p[8] > 1 || p[9] > 1)) return kErrBadArg;
            return static_cast<int32_t>(backend.mi_cable_auth(p, q.span()));
        }
        if ((p[0] == 2 && p.size() == 1) || (p[0] == 3 && p.size() == 2)) {
            if (p[0] == 3 && p[1] >= 10) return kErrBadArg;
            return static_cast<int32_t>(backend.mi_cable_auth(p, q.span()));
        }
        return kErrBadLen;
    default:
        return kErrUnknown;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_pd(const Req &q, B &backend) {
    const auto p = q.payload();
    switch (q.cmd) {
    case Cmd::IdentifyDevice: {
        if (p[0] > kIdentifyOpExt) return kErrBadArg;
        const bool ext = p[0] == kIdentifyOpExt;
        const IdentifyResult res = backend.identify_device(ext ? uint8_t{0} : p[0]);
        if (res.status != Status::Ok) return rsp_byte(q.buf, res.status, res.err);
        return static_cast<int32_t>(ext ? encode_identify_ext(q.span(), res.progress) : encode_identify_progress(q.span(), res.progress));
    }
    case Cmd::PdReread: {
        const Status vst = validate_reread(p);
        if (vst != Status::Ok) return rsp_err(vst);
        const RereadResult res = backend.reread(p[0], p.size() == 2 ? p[1] : uint8_t{0});
        if (res.status != Status::Ok) return rsp_err(res.status);
        if (p[0] == kRereadAnswers) {
            const auto part = res.read.subspan(std::min<size_t>(res.read.size(), p[1] * kMaxRspPayload));
            const size_t n = std::min<size_t>(part.size(), kMaxRspPayload);
            std::copy_n(part.data(), n, q.span().data());
            return static_cast<int32_t>(n);
        }
        return static_cast<int32_t>(encode_reread(q.span(), res.info));
    }
    case Cmd::AppleRead: {
        if (p[0] > 1) return kErrBadArg;
        if ((p[0] == 1 && p.size() != 1) || (p[0] == 0 && p.size() != 2)) return kErrBadLen;
        const uint8_t part = p[0] == 0 ? p[1] : uint8_t{0};
        if (part > 6) return kErrBadArg;
        const AppleReadResult res = backend.apple_read(p[0]);
        if (res.status != Status::Ok) return rsp_byte(q.buf, res.status, res.refusal);
        return static_cast<int32_t>(encode_apple_read(q.span(), res.info, part));
    }
    case Cmd::PdLimit: {
#if !K2_PDLIMIT
        return kErrUnknown;   // the PD limiter is built only with K2_PDLIMIT=1
#else
        const uint8_t op = p[0];
        if (op > kLimitConfig) return kErrBadArg;
        const size_t want_len = op == kLimitArm ? 5u : op == kLimitArmCfg ? kLimitCfgBytes : 1u;
        if (p.size() != want_len) return kErrBadLen;
        if (op == kLimitConfig) {
            const LimitView v = backend.pd_limit(kLimitStatus, pd::LimConfig{});
            if (v.status != Status::Ok) return rsp_byte(q.buf, v.status, v.refusal);
            pd::lim_pack(v.s->state != pd::LimState::Off ? v.s->cfg : pd::LimConfig{}, q.span().first<pd::kLimPackBytes>());
            return static_cast<int32_t>(pd::kLimPackBytes);
        }
        pd::LimConfig cfg{};
        if (op == kLimitArm) {
            const uint32_t mw = rd32(&p[1]);
            if (mw < pd::kLimMinMw || mw > pd::kLimMaxMw) return kErrBadArg;
            cfg = pd::lim_config_watts(mw);
        } else if (op == kLimitArmCfg && !pd::lim_unpack(p.subspan(1).first<pd::kLimPackBytes>(), cfg)) {
            return kErrBadArg;
        }
        const LimitView v = backend.pd_limit(op, cfg);
        if (v.status != Status::Ok) return rsp_byte(q.buf, v.status, v.refusal);
        return static_cast<int32_t>(encode_pd_limit(q.span(), v));
#endif
    }
    case Cmd::OppoProbe: {
#if !K2_OPPO_PROBE
        return kErrUnknown;
#else
        if (p.empty()) return kErrBadLen;
        const uint8_t op = p[0];
        if (op == kOppoPower) {
            if (p.size() != 6) return kErrBadLen;
            if (p[1] & ~kPdFlagConfirm) return kErrBadArg;
            const OppoPowerResult res = backend.oppo_power(rd16(&p[2]), rd16(&p[4]), (p[1] & kPdFlagConfirm) != 0);
            if (res.status == Status::Ok && res.mv > kFcSafeMv) backend.lease_arm();
            q.buf[0] = res.err; q.buf[1] = res.why; q.buf[2] = res.pos;
            wr16(q.buf + 3, res.mv); wr16(q.buf + 5, res.ma);
            return rsp_buf(res.status, 7);
        }
        if (op > kOppoStop) return kErrBadArg;
        if ((op == kOppoStatus && p.size() != 2) || (op == kOppoStart && p.size() != 19) || (op == kOppoStop && p.size() != 1))
            return kErrBadLen;
        const uint8_t part = op == kOppoStatus ? p[1] : uint8_t{0};
        if (part >= kOppoParts) return kErrBadArg;
        pd::oppo::Config cfg;
        if (op == kOppoStart) {
            if ((p[1] & ~kOppoFlagSkipSwap) || p[2] == 0 || (p[2] & ~pd::oppo::kStepsAll)) return kErrBadArg;
            cfg.skip_swap = (p[1] & kOppoFlagSkipSwap) != 0;
            cfg.steps = p[2];
            for (size_t i = 0; i < cfg.challenge.size(); i++) cfg.challenge[i] = rd32(&p[3 + 4 * i]);
        }
        const OppoView v = backend.oppo_probe(op, cfg);
        if (v.status != Status::Ok) return rsp_byte(q.buf, v.status, v.refusal);
        return static_cast<int32_t>(encode_oppo(q.span(), v, part));
#endif
    }
    case Cmd::PdRequest: {
        const PdOpResult res = backend.pd_request(p[0], rd16(&p[2]), rd16(&p[4]),
                                                  (p[1] & kPdFlagConfirm) != 0, (p[1] & kPdFlagOverLoad) != 0);
        if (res.status == Status::Ok && (p[0] != 1 || rd16(&p[2]) > kFcSafeMv)) backend.lease_arm();
        q.buf[0] = res.err;
        q.buf[1] = res.why;
        return rsp_buf(res.status, res.why != 0 ? 2u : 1u);
    }
    case Cmd::PdReset: {
        const uint8_t flags = p.empty() ? uint8_t{0} : p[0];
        if (flags & ~uint8_t(kPdFlagConfirm | kPdFlagResetInline)) return kErrBadArg;
        const PdOpResult res = backend.pd_hard_reset(flags);
        return rsp_byte(q.buf, res.status, res.err);
    }
    case Cmd::PdRelease: {
        const PdOpResult res = backend.pd_release();
        return rsp_byte(q.buf, res.status, res.err);
    }
    case Cmd::Stop:
        return static_cast<int32_t>(encode_stop(q.span(), backend.stop()));
    case Cmd::Lease: {
        if (p[0] > 1) return kErrBadArg;
        if (p.size() != (p[0] == 0 ? 1u : 3u)) return kErrBadLen;
        const uint16_t secs = p[0] == 1 ? rd16(&p[1]) : uint16_t{0};
        if (secs > k2::lease::kMaxSeconds) return kErrBadArg;
        return static_cast<int32_t>(encode_lease(q.span(), backend.lease(p[0], secs)));
    }
    case Cmd::PdAttach: {
        if (p.size() == 7 || p.size() > 8) return kErrBadLen;
        const uint8_t flags = p.size() >= 5 ? p[4] : uint8_t{0};
        if (flags & ~uint8_t(kPdFlagConfirm)) return kErrBadArg;
        port_cable::Want cable{p.size() >= 6 ? p[5] : port_cable::kKeep};
        if (p.size() == 6 && cable.cable > port_cable::kLast) return kErrBadArg;
        if (p.size() == 8) {   // a saved clone: kSaved and its library id
            cable.seq = rd16(&p[6]);
            if (cable.cable != port_cable::kSaved || cable.seq == 0) return kErrBadArg;
        }
        const uint16_t target_mv = rd16(&p[0]);
        const uint16_t target_ma = p.size() >= 4 ? rd16(&p[2]) : 0;
        const PdAttachResult res = backend.pd_attach(target_mv, target_ma, (flags & kPdFlagConfirm) != 0, cable);
        if (res.status != Status::Ok) {   // as pd request: [pd::Err] and, for a Busy, its [pd::BusyWhy]
            q.buf[0] = res.err;
            q.buf[1] = res.why;
            return rsp_buf(res.status, res.why != 0 ? 2u : 1u);
        }
        if (res.raised) backend.lease_arm();
        return static_cast<int32_t>(encode_pd_trigger(q.span(), res.snapshot));
    }
    case Cmd::PdHandback: {
        const uint8_t flags = p.empty() ? uint8_t{0} : p[0];
        if (flags & ~uint8_t(kPdFlagConfirm)) return kErrBadArg;
        const HandbackResult res = backend.pd_handback(flags);
        return rsp_byte(q.buf, res.status, res.verdict);
    }
    case Cmd::PdTriggerStatus:
        return static_cast<int32_t>(encode_pd_trigger(q.span(), backend.pd_trigger()));
    case Cmd::PdDetach: {
        const PdDetachResult res = backend.pd_detach();
        if (res.result > 1) return rsp_byte(q.buf, Status::Busy, res.result);
        return static_cast<int32_t>(encode_pd_detach(q.span(), res));
    }
    default:
        return kErrUnknown;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_fc(const Req &q, B &backend) {
    const auto p = q.payload();
    if (p[0] == kFcVooc) {
        if (p.size() != 2 && p.size() != 3) return kErrBadLen;
        if (p[1] >= kVoocPages || (p.size() == 3 && p[2] > 1)) return kErrBadArg;
        if (p.size() == 3 && backend.lines_locked()) return kErrBusy;
        return static_cast<int32_t>(encode_vooc(q.span(), backend.vooc_monitor(p.size() == 3 ? p[2] : 2), p[1]));
    }
    if (p[0] == kFcSvooc) {
        if (p.size() < 2) return kErrBadLen;
        Status svooc_st = Status::Ok;
        switch (p[1]) {
        case kSvoocStatus:
            if (p.size() != 3) return kErrBadLen;
            if (p[2] > 2) return kErrBadArg;
            if (p[2] == 1) return static_cast<int32_t>(encode_svooc_timing(q.span(), backend.svooc_info()));
            if (p[2] == 2) return static_cast<int32_t>(encode_svooc_asks(q.span(), backend.svooc_info()));
            break;
        case kSvoocStart: {
            svooc::Params sp;
            const Status vst = validate_svooc_start(p, sp);
            if (vst != Status::Ok) return rsp_err(vst);
            const svooc::Refusal r = backend.svooc_start(p[3], (p[2] & kSvoocUsbA) != 0, sp);
            if (r != svooc::Refusal::None) svooc_st = Status::Busy;
            else backend.lease_arm();
            break;
        }
        case kSvoocStop:
            if (p.size() != 2) return kErrBadLen;
            backend.svooc_stop();
            break;
        case kSvoocLog: {
            if (p.size() != 4) return kErrBadLen;
            const uint16_t from = rd16(&p[2]);
            const uint16_t kept = backend.svooc_info().log.n;
            std::array<svooc::PairRow, kSvoocRowsPerPage> rows{};
            const size_t want = from < kept ? std::min<size_t>(kSvoocRowsPerPage, kept - from) : 0;
            const size_t got = want ? std::min(want, backend.svooc_pairs(from, std::span<svooc::PairRow>(rows.data(), want))) : 0;
            return static_cast<int32_t>(encode_svooc_log(q.span(), kept, from, std::span<const svooc::PairRow>(rows.data(), got)));
        }
        default:
            return kErrBadArg;
        }
        return rsp_buf(svooc_st, encode_svooc(q.span(), backend.svooc_info()));
    }
    const Status vst = validate_fc_basic(p);
    if (vst != Status::Ok) return rsp_err(vst);
    if ((p[0] == kFcScan || p[0] == kFcTrigger) && backend.lines_locked()) return kErrBusy;
    if (p[0] != kFcStatus) {
        const bool trig = p[0] == kFcTrigger;
        const Status st = backend.fc_cmd(p[0], trig ? p[1] : 0, trig ? rd16(&p[2]) : 0,
                                         p[0] == kFcScan ? p[1] : trig ? p[4] : 0);
        if (st != Status::Ok) return rsp_err(st);
        if (p[0] == kFcScan || (trig && rd16(&p[2]) > kFcSafeMv)) backend.lease_arm();
    }
    return static_cast<int32_t>(encode_fc(q.span(), backend.fc_info()));
}

template <Backend B>
[[gnu::noinline]] int32_t handle_debug(const Req &q, B &backend) {
    const auto p = q.payload();
    switch (q.cmd) {
    case Cmd::DebugFault:
        if (rd32(p.data()) != kFaultMagic || p[4] > 2) return kErrBadArg;
        backend.debug_fault(p[4]);
        return 0;
    case Cmd::DebugPdos:
        if (p[0] > kMaxPdos) return kErrBadArg;
        return rsp_status_or_byte(q.buf, backend.debug_fake_pdos(p[0]), p[0]);
    case Cmd::DebugLink:
        if (p[0] > 3) return kErrBadArg;
        if (p.size() != (p[0] == 3 ? 3u : 1u)) return kErrBadLen;
        if (p[0] == 3) {
            const int16_t deci = static_cast<int16_t>(rd16(&p[1]));
            if (deci != mcuheat::kNoInject && (deci < mcuheat::kMinInjectDeciC || deci > mcuheat::kMaxInjectDeciC)) return kErrBadArg;
            return rsp_status_or_byte(q.buf, backend.debug_mcu_temp(deci), p[0]);
        }
        if (p[0] == 2) return rsp_status_or_byte(q.buf, backend.debug_vbus_glitch(), p[0]);
        return rsp_status_or_byte(q.buf, backend.debug_link(p[0] != 0), p[0]);
    case Cmd::DebugPdMsg: {
        const uint16_t header = rd16(&p[1]);
        const size_t body = ((header >> 12) & 7) * 4u;
        if (p.size() != 3 + body) return kErrBadLen;
        if (p[0] > 2) return kErrBadArg;
        return rsp_buf(backend.debug_pd_msg(p[0], header, p.subspan(3)), 0);
    }
    case Cmd::DebugCcMatrix: {
        if (p.size() < 1 || p.size() > 3 || p[0] > 7) return kErrBadArg;
        const uint16_t modes = p.size() == 3 ? rd16(&p[1]) : 0x333u;
        return rsp_buf(backend.debug_cc_matrix(p[0], modes), 0);
    }
    case Cmd::DebugVconn:
        if (p[0] > 4) return kErrBadArg;
        return static_cast<int32_t>(encode_vconn(q.span(), backend.debug_vconn(p[0])));
    case Cmd::DebugEprInfo:
        if (p[0] > 2) return kErrBadArg;
        return static_cast<int32_t>(encode_epr_info(q.span(), backend.debug_epr_info(p[0])));
    case Cmd::DebugLcd:
        if (p.empty()) return static_cast<int32_t>(encode_lcd(q.span(), backend.debug_lcd()));
        if constexpr (requires { backend.debug_stages(true); }) {
            if (p[0] == 2 && p[1] == 0 && !(p[2] & ~1u)) return static_cast<int32_t>(encode_stages(q.span(), backend.debug_stages((p[2] & 1) != 0)));
        }
        if (p[0] == 3) {   // K2_DIAG_CMDS: a backend without it answers as for any command this image does not have
            if constexpr (requires { backend.debug_flash(uint8_t{}, uint8_t{}); }) {
                if (!flash_op_known(p[1]) || !flash_flags_ok(p[1], p[2])) return kErrBadArg;
                if (flash_op_writes(p[1]) && !(p[2] & 1)) return kErrConfirm;
                const FlashSnapshot s = backend.debug_flash(p[1], p[2]);
                if (s.err == 2) return kErrBusy;
                return static_cast<int32_t>(encode_flash(q.span(), s));
            }
            return kErrUnknown;
        }
        if (p[0] != 1 || (p[2] & ~1u)) return kErrBadArg;
        return static_cast<int32_t>(encode_loop(q.span(), backend.debug_loop(p[1], (p[2] & 1) != 0)));
    case Cmd::CdcStream: {
        if (p[0] > kCdcLog) return kErrBadArg;
        if (p.size() != (p[0] == kCdcStart ? 5u : p[0] == kCdcLog ? 2u : 1u)) return kErrBadLen;
        if (p[0] == kCdcStart && (p[1] == 0 || p[1] > kCdcMaskAll || rd16(&p[2]) > kCdcMaxHz || p[4] > 1)) return kErrBadArg;
        if (p[0] == kCdcLog && p[1] > 1) return kErrBadArg;
        return static_cast<int32_t>(backend.cdc_stream(p, q.span()));
    }
    case Cmd::DebugCcProbe: {
        if constexpr (requires(const ccprobe::Args &args, ccprobe::Result &res) { backend.debug_cc_probe(args, res); }) {
            ccprobe::Args a;
            a.sw0 = p[0]; a.pc = p[1]; a.ms = rd16(&p[2]);
            if (p.size() == 6) a.modes = rd16(&p[4]);
            if (ccprobe::check_args(a) != ccprobe::ArgError::None) return kErrBadArg;
            ccprobe::Result res;
            const Status st = backend.debug_cc_probe(a, res);
            if (st != Status::Ok) return rsp_err(st);
            return static_cast<int32_t>(encode_cc_probe(q.span(), res));
        }
        return kErrUnknown;
    }
    case Cmd::DebugEeprom: {
#if K2_EEPROM_WRITE
        if (!p.empty() && p[0] == 3) {   // [3, off u16, expected[16], next[16]] -> [err, flags, before[16], after[16]]; flags bit0 before read, bit1 readback read
            if (p.size() != 3 + 2 * eeprom::kPage) return kErrBadLen;
            const uint16_t off = rd16(&p[1]);
            if (!eeprom::page_ok(off)) return kErrBadArg;
            eeprom::Page exp, next;
            __builtin_memcpy(exp.data(), p.data() + 3, eeprom::kPage);
            __builtin_memcpy(next.data(), p.data() + 3 + eeprom::kPage, eeprom::kPage);
            const eeprom::PageResult pr = backend.eeprom_page_cas(off, exp, next);
            if (pr.err == eeprom::PageErr::Busy) return kErrBusy;
            const uint8_t flags = static_cast<uint8_t>((pr.before_valid ? 1 : 0) | (pr.after_valid ? 2 : 0));
            return eeprom_cas_rsp(q.buf, {uint8_t(pr.err), flags, uint8_t(eeprom::kPage), pr.before.data(), pr.after.data()});
        }
#endif
#if K2_EEPROM_CAL_CLEAR
        if (!p.empty() && p[0] == 2) {   // the one write [2, 12 expected old bytes] -> [err, flags, before[12], after[12]]; flags bit0 before read, bit1 readback read
            if (p.size() != 1 + eeprom::kCalLen) return kErrBadLen;
            const eeprom::CalResult cr = backend.eeprom_cal_clear(std::span<const uint8_t, eeprom::kCalLen>(p.data() + 1, eeprom::kCalLen));
            if (cr.err == eeprom::CalErr::Busy) return kErrBusy;
            const uint8_t flags = static_cast<uint8_t>((cr.before_valid ? 1 : 0) | (cr.after_valid ? 2 : 0));
            return eeprom_cas_rsp(q.buf, {uint8_t(cr.err), flags, uint8_t(eeprom::kCalLen), cr.before, cr.after});
        }
#endif
#if K2_EEPROM_READ
        if (p.empty() || p[0] > 1) return p.empty() ? kErrBadLen : kErrBadArg;
        if (p.size() != (p[0] ? 7u : 2u)) return kErrBadLen;
        if (p[1] > 1) return kErrBadArg;
        eeprom::Err err;
        if (p[0] == 0) {
            eeprom::Probe pr;
            err = backend.eeprom_probe(p[1], pr);
            if (err != eeprom::Err::Ok) return kErrBusy;
            q.buf[0] = p[1]; q.buf[1] = pr.ack_mask; q.buf[2] = pr.dev7;
            __builtin_memcpy(q.buf + 3, pr.sample, sizeof pr.sample);
            return static_cast<int32_t>(3 + sizeof pr.sample);
        }
        eeprom::Addr a;
        const uint16_t off = rd16(&p[4]);
        const size_t n = p[6];
        if (!eeprom::locate(p[2], p[3], off, n, a)) return kErrBadArg;
        err = backend.eeprom_read(p[1], a, std::span<uint8_t>(q.buf + 4, n));
        if (err == eeprom::Err::Busy) return kErrBusy;
        q.buf[0] = uint8_t(err); q.buf[1] = p[4]; q.buf[2] = p[5]; q.buf[3] = err == eeprom::Err::Ok ? uint8_t(n) : 0;
        return static_cast<int32_t>(4 + (err == eeprom::Err::Ok ? n : 0));
#else
        return kErrUnknown;
#endif
    }
    case Cmd::EmarkerProbe: {
        raprobe::Args a;
        if (!p.empty()) a.vconn_pc = p[0];
        if (const raprobe::ArgError e = raprobe::check_args(a); e != raprobe::ArgError::None)
            return rsp_byte(q.buf, Status::BadArg, static_cast<uint8_t>(e));
        raprobe::Result res;
        const Status st = backend.ra_probe(a, res);
        if (st != Status::Ok) return rsp_byte(q.buf, st, res.refusal);
        return static_cast<int32_t>(encode_ra_probe(q.span(), res));
    }
    case Cmd::AdcRaw:
        return static_cast<int32_t>(encode_adc_raw(q.span(), backend.adc_raw()));
    case Cmd::Ripple: {
        const uint8_t code = p.empty() ? 0 : p[0];
        if (code > 7) return kErrBadArg;
        const Status st = backend.ripple(code);
        if (st != Status::Ok) return rsp_err(st);
        return static_cast<int32_t>(encode_ripple(q.span(), code, backend.ripple_info()));
    }
    default:
        return kErrUnknown;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_tools(const Req &q, B &backend) {
    const auto p = q.payload();
    switch (q.cmd) {
    case Cmd::Store:
        if constexpr (requires { backend.fs_check(); backend.fs_scrub(); backend.fs_busy(); }) {
            if (p[0] == kStoreCheck || p[0] == kStoreScrub) {
                if (p.size() != 1) return kErrBadLen;
                if (backend.fs_busy()) return kErrBusy;   // the stores' work area is leased (a stream)
                if (p[0] == kStoreCheck) return static_cast<int32_t>(encode_fs_check(q.span(), backend.fs_check()));
                if (backend.ports_busy()) return kErrBusy;
                return static_cast<int32_t>(encode_fs_scrub(q.span(), backend.fs_scrub()));
            }
        }
        if constexpr (requires { backend.fs_put(p); }) {
            if (p[0] == kStorePut) {
                if (p.size() < 2) return kErrBadLen;
                if (p[1] > kPutCommit) return kErrBadArg;
                if (p[1] != kPutBegin && p.size() < 7) return kErrBadLen;
                if (backend.ports_busy() || backend.fs_busy()) return kErrBusy;
                return rsp_ok_byte(q.buf, backend.fs_put(p));
            }
        }
        if constexpr (requires { backend.saved_log_len(); }) {
            if (p[0] == kStoreReadLog) {
                if (p.size() != 3) return kErrBadLen;
                return chunk_read({q.buf, rd16(&p[1]), backend.saved_log_len(), 0, kStoreLogChunk},
                    [](void *c, uint16_t o, std::span<uint8_t> d) { return static_cast<B *>(c)->saved_log_read(o, d); }, &backend);
            }
        }
        if (p[0] != kStoreList && p[0] != kStoreSaveEmarker && p[0] != kStoreSaveLog) return kErrBadArg;
        if (p.size() != 1) return kErrBadLen;
        if (p[0] != kStoreList && backend.ports_busy()) return kErrBusy;
        return static_cast<int32_t>(encode_store(q.span(), backend.store_cmd(p[0], 0)));
    case Cmd::Lab: {
        if (p[0] == kLabSniff) {
            if (p.size() != 2 && p.size() != 3) return kErrBadLen;
            if (p[1] > 3) return kErrBadArg;
            if (p[1] == 3 && (p.size() != 3 || p[2] != 1)) return kErrConfirm;
            if (p[1] != 2 && backend.lines_locked())
                return rsp_byte(q.buf, Status::Busy, static_cast<uint8_t>(SniffRefusal::Svooc));
            const SniffInfo r = backend.lab_sniff(p[1]);
            if (r.status != static_cast<uint8_t>(Status::Ok)) return rsp_opt_refusal(q.buf, r.status, r.refusal);
            return static_cast<int32_t>(encode_sniff(q.span(), r));
        }
        if (p[0] == kLabListen) {
            if (p.size() < 2) return kErrBadLen;
            if (p[1] != 0 && p[1] != 1 && p[1] != 2) return kErrBadArg;
            if (p[1] == 1 ? (p.size() != 4 && p.size() != 5) : p.size() != 2) return kErrBadLen;
            const uint8_t flags = p[1] == 1 && p.size() == 5 ? p[4] : uint8_t{0};   // bit 0: no detach
            if (p[1] == 1) {
                if (p[2] > 30 || p[3] > 2 || (flags & ~uint8_t{1}) != 0) return kErrBadArg;
                if (backend.lines_locked()) return rsp_byte(q.buf, Status::Busy, uint8_t{2});   // pd::ListenRefusal::Busy
            }
            const ListenInfo r = backend.lab_listen(p[1], p[1] == 1 ? p[2] : uint8_t{0}, p[1] == 1 ? p[3] : uint8_t{0}, flags);
            if (r.status != static_cast<uint8_t>(Status::Ok)) return rsp_opt_refusal(q.buf, r.status, r.refusal);
            return static_cast<int32_t>(encode_listen(q.span(), r));
        }
        if (p[0] == kLabTune) {
            if (p.size() != 2 && p.size() != 6) return kErrBadLen;
            if (p[1] >= static_cast<uint8_t>(charger_test::LegacyKnob::Count)) return kErrBadArg;
            if (p.size() == 6 && !charger_test::legacy_tune_set(p[1], rd32(&p[2]))) return kErrBadArg;
            const uint32_t v = charger_test::legacy_tune(static_cast<charger_test::LegacyKnob>(p[1]));
            return static_cast<int32_t>(encode_lab_tune(q.span(), p[1], v));
        }
        if (p[0] != kLabLoad) return kErrBadArg;
        if (p.size() != 5) return kErrBadLen;
        if (p[4] != 1) return kErrConfirm;
        if (backend.lines_locked()) return kErrBusy;
        const LabResult r = backend.lab_load(p[1], rd16(&p[2]));
        if (r.status != static_cast<uint8_t>(Status::Ok)) return rsp_err(static_cast<Status>(r.status));
        return static_cast<int32_t>(encode_lab(q.span(), r));
    }
    case Cmd::Ufcs: {
        switch (p[0]) {
        case kUfcsStatus: case kUfcsReset: case kUfcsProbe: case kUfcsStop:
            if (p.size() != 1) return kErrBadLen;
            break;
        case kUfcsSet: {
            if (p.size() != 6) return kErrBadLen;
            if (p[1] >= ufcs::kFieldCount) return kErrBadArg;
            const uint32_t v = rd32(&p[2]);
            const ufcs::FieldDef &d = ufcs::kFields[p[1]];
            if (v < d.lo || v > d.hi) return kErrBadArg;
            const Status st = backend.ufcs_set(p[1], v);
            if (st != Status::Ok) return rsp_err(st);
            [[fallthrough]];
        }
        case kUfcsGet:
            if (p[0] == kUfcsGet && p.size() != 2) return kErrBadLen;
            if (p[1] >= ufcs::kFieldCount) return kErrBadArg;
            return static_cast<int32_t>(encode_ufcs_field(q.span(), p[1], backend.ufcs_get(p[1])));
        case kUfcsInfo:
            if (p.size() > 2) return kErrBadLen;
            if (p.size() == 2) {
                if (!p[1] || p[1] > ufcs::kAsks) return kErrBadArg;
                if (const Status st = backend.ufcs_ask(p[1]); st != Status::Ok) return rsp_err(st);
            }
            return static_cast<int32_t>(backend.ufcs_msgs(q.span()));
        case kUfcsRead:
            if (p.size() != 3) return kErrBadLen;
            return chunk_read({q.buf, rd16(&p[1]), backend.ufcs_info().blob_len, 0, kUfcsChunk},
                [](void *c, uint16_t o, std::span<uint8_t> d) { return static_cast<B *>(c)->ufcs_read(o, d); }, &backend);
        default:
            return kErrBadArg;
        }
        if (p[0] == kUfcsProbe && backend.lines_locked()) return kErrBusy;
        if (p[0] != kUfcsStatus) {
            const Status st = backend.ufcs_op(p[0]);
            if (st != Status::Ok) return rsp_err(st);
        }
        return static_cast<int32_t>(encode_ufcs(q.span(), backend.ufcs_info()));
    }
    case Cmd::LoopProbe: {
#if !K2_LOOPPROBE
        return kErrUnknown;
#else
        if (p.size() != 2 && p.size() != 3) return kErrBadLen;
        const uint8_t sel = p.size() == 3 ? p[2] : 0;
        if (sel > 1) return kErrBadArg;
        struct Ctx { B *b; uint8_t sel; } ctx{&backend, sel};
        return chunk_read({q.buf, rd16(&p[0]), sel ? backend.hostreport_len() : backend.loopprobe_len(), 0, kLoopProbeChunk},
            [](void *c, uint16_t o, std::span<uint8_t> d) {
                auto *x = static_cast<Ctx *>(c);
                return x->sel ? x->b->hostreport_read(o, d) : x->b->loopprobe_read(o, d);
            }, &ctx);
#endif
    }
    case Cmd::PdStress: {
#if !K2_PDSTRESS
        return kErrUnknown;
#else
        if (p.empty()) return kErrBadLen;
        switch (p[0]) {
        case kPdStressStatus:
            if (p.size() != 1) return kErrBadLen;
            break;
        case kPdStressStop:
            if (p.size() != 1) return kErrBadLen;
            backend.pdstress_stop();
            break;
        case kPdStressStart: {
            if (p.size() != kPdStressStartArgs) return kErrBadLen;
            PdStressStart s{rd16(&p[1]), rd16(&p[3]), p[5], rd16(&p[6]), rd16(&p[8]), p[10]};
            if (s.pace > 2 || (s.flags & ~kPdStressFlagMask)) return kErrBadArg;
            if (!(s.flags & kPdFlagConfirm)) return kErrConfirm;
            const Status st = backend.pdstress_start(s);
            if (st != Status::Ok) return rsp_err(st);
            break;
        }
        case kPdStressRead:
            if (p.size() != 3) return kErrBadLen;
            return chunk_read({q.buf, rd16(&p[1]), backend.pdstress_info().blob_len, 0, kPdStressChunk},
                [](void *c, uint16_t o, std::span<uint8_t> d) { return static_cast<B *>(c)->pdstress_read(o, d); }, &backend);
        default:
            return kErrBadArg;
        }
        return static_cast<int32_t>(encode_pdstress(q.span(), backend.pdstress_info()));
#endif
    }
    case Cmd::PdSpec: {
#if !K2_PDSPEC
        return kErrUnknown;
#else
        if (p.empty()) return kErrBadLen;
        switch (p[0]) {
        case kPdSpecStatus:
            if (p.size() != 1) return kErrBadLen;
            break;
        case kPdSpecStop:
            if (p.size() != 1) return kErrBadLen;
            backend.pdspec_stop();
            break;
        case kPdSpecStart: {
            if (p.size() != kPdSpecStartArgs && p.size() != kPdSpecStartArgsX) return kErrBadLen;
            PdSpecStart s{p[1], p[2]};
            const bool x = p.size() == kPdSpecStartArgsX;
            if (x) { s.families = static_cast<uint16_t>(s.families | p[3] << 8); s.cable = p[4]; }
            if ((s.families & ~(x ? kPdSpecFamilyMaskX : uint16_t{kPdSpecFamilyMask})) || (s.flags & ~kPdSpecFlagMask)) return kErrBadArg;
            if (!(s.flags & kPdFlagConfirm)) return kErrConfirm;
            const Status st = backend.pdspec_start(s);
            if (st != Status::Ok) return rsp_err(st);
            break;
        }
        case kPdSpecRead: {
            if (p.size() != 3) return kErrBadLen;
            const uint16_t ram = backend.pdspec_info().blob_len;
            if (ram != 0)
                return chunk_read({q.buf, rd16(&p[1]), ram, 0, kPdSpecChunk},
                    [](void *c, uint16_t o, std::span<uint8_t> d) { return static_cast<B *>(c)->pdspec_read(o, d); }, &backend);
            // no run in RAM (a reboot, a flash, the charger test took the pool): the newest saved run
            return chunk_read({q.buf, rd16(&p[1]), backend.pdspec_saved_len(0), 0, kPdSpecChunk},
                [](void *c, uint16_t o, std::span<uint8_t> d) { return static_cast<B *>(c)->pdspec_saved_read(0, o, d); }, &backend);
        }
        case kPdSpecSaved: {
            if (p.size() != 5) return kErrBadLen;
            struct Ctx { B *b; uint16_t no; } c{&backend, rd16(&p[1])};
            return chunk_read({q.buf, rd16(&p[3]), backend.pdspec_saved_len(c.no), 0, kPdSpecChunk},
                [](void *x, uint16_t o, std::span<uint8_t> d) { const Ctx &k = *static_cast<Ctx *>(x); return k.b->pdspec_saved_read(k.no, o, d); }, &c);
        }
        case kPdSpecSeen: {
            if (p.size() != 3) return kErrBadLen;
            const PdSpecSeen s = backend.pdspec_seen(rd16(&p[1]));
            uint8_t *o = q.buf;
            wr16(o, s.no); wr16(o + 2, s.times); wr16(o + 4, s.boots); wr32(o + 6, s.uptime_s); wr16(o + 10, s.now_boots); wr32(o + 12, s.now_uptime_s);
            return static_cast<int32_t>(kPdSpecSeenBytes);
        }
        default:
            return kErrBadArg;
        }
        return static_cast<int32_t>(encode_pdspec(q.span(), backend.pdspec_info()));
#endif
    }
    case Cmd::QRTest: {
        switch (p[0]) {
        case kQrTestList: {
            if (p.size() != 1 && p.size() != 3) return kErrBadLen;
            const uint16_t off = p.size() == 3 ? rd16(&p[1]) : 0;
            if (off > qrtest::list_total()) return kErrBadArg;
            return static_cast<int32_t>(qrtest::list_chunk(off, q.span()));
        }
        case kQrTestShow: {
            if (p.size() != 4) return kErrBadLen;
            static_assert(qrtest::kReasonMax <= kMaxRspPayload);
            const int rn = qrtest::check_show(p[1], p[2], p[3], reinterpret_cast<char *>(q.buf));
            if (rn != 0) return rsp_err(Status::BadArg, static_cast<size_t>(rn));
            const Status st = backend.qrtest_show(p[1], p[2], p[3]);
            if (st != Status::Ok) return rsp_err(st);
            return rsp_copy_ok(q.buf, &p[1], 3);
        }
        case kQrTestStop:
            if (p.size() != 1) return kErrBadLen;
            return rsp_ok_byte(q.buf, backend.qrtest_stop() ? 1 : 0);
        default:
            return kErrBadArg;
        }
    }
    default:
        return kErrUnknown;
    }
}

template <Backend B>
[[gnu::noinline]] int32_t handle_records(const Req &q, B &backend) {
    const auto p = q.payload();
    bool writes = false;
    Status vst = Status::Ok;
    switch (q.cmd) {
    case Cmd::EmLib:
        if ((vst = validate_emlib(p, writes)) != Status::Ok) return rsp_err(vst);
        if (writes && backend.ports_busy()) return rsp_byte(q.buf, Status::Busy, kEmErrBusy);
        return static_cast<int32_t>(backend.emlib(p, q.span()));
    case Cmd::Cards:
        if ((vst = validate_cards(p, writes)) != Status::Ok) return rsp_err(vst);
        if (writes && backend.ports_busy()) return rsp_ok_byte(q.buf, kCardsErrBusy);
        return static_cast<int32_t>(backend.cards(p, q.span()));
    case Cmd::Twin: {
#if !K2_TWIN
        return kErrUnknown;
#else
        if ((vst = validate_twin(p, writes)) != Status::Ok) return rsp_err(vst);
        if (writes && backend.ports_busy()) return rsp_byte(q.buf, Status::Busy, kTwErrBusy);
        const size_t n = backend.twin(p, q.span());
        if (p[0] == kTwRun && n > 0 && q.buf[0] == 0) backend.lease_arm();
        return static_cast<int32_t>(n);
#endif
    }
    case Cmd::BlackBox: {
        uint32_t arg = 0;
        if ((vst = validate_blackbox(p, arg)) != Status::Ok) return rsp_err(vst);
        return static_cast<int32_t>(backend.blackbox(p[0], arg, q.span()));
    }
    case Cmd::TransCap:
        if ((vst = validate_transcap(p)) != Status::Ok) return rsp_err(vst);
        return static_cast<int32_t>(backend.transcap(p, q.span()));
    case Cmd::Diagnose:
        if ((vst = check_sub_len(p, p[0] == 0 ? 1u : p[0] == 1 ? 3u : p[0] == 2 ? 2u : 0u)) != Status::Ok) return rsp_err(vst);
        return static_cast<int32_t>(backend.diagnose(p, q.span()));
    case Cmd::TraceHid:
        if ((vst = validate_trace_hid(p)) != Status::Ok) return rsp_err(vst);
        return static_cast<int32_t>(backend.trace_hid(p, q.span()));
    case Cmd::Battery:
        if ((vst = check_sub_len(p, k2::battery::wire::req_len(p[0]))) != Status::Ok) return rsp_err(vst);
        return static_cast<int32_t>(backend.battery(p, q.span()));
    case Cmd::Guard: {
        if ((vst = check_sub_len(p, k2::guard::wire::req_len(p[0]))) != Status::Ok) return rsp_err(vst);
        const size_t n = backend.guard(p, q.span());
        if (p[0] == k2::guard::wire::kSupplySet && q.buf[1] == 0) backend.lease_arm();   // a supply the host switched on dies with it
        return static_cast<int32_t>(n);
    }
    default:
        return kErrUnknown;
    }
}

enum class CmdGroup : uint8_t { Unknown = 0, Control, State, Charger, Pd, Fc, Debug, Tools, Records };

constexpr CmdGroup cmd_group_of(Cmd cmd) {
    switch (cmd) {
    case Cmd::Button: case Cmd::Action: case Cmd::SetPage: case Cmd::Reboot: case Cmd::DfuEnter: case Cmd::Log:
    case Cmd::Events:
        return CmdGroup::Control;
    case Cmd::Ping: case Cmd::GetState: case Cmd::GetPdos: case Cmd::GetEmarker: case Cmd::GetIdentity:
    case Cmd::FactoryWipe: case Cmd::FlashDump: case Cmd::BootInfo: case Cmd::Screenshot:
    case Cmd::Memory: case Cmd::Power: case Cmd::UsbLink: case Cmd::PdMatch: case Cmd::Settings:
        return CmdGroup::State;
    case Cmd::ChargerTest: case Cmd::ChargerUnits: case Cmd::ChargerCable: case Cmd::ChargerSvoocCap:
    case Cmd::ChargerHunt: case Cmd::ChargerSweep: case Cmd::ChargerAvsSweep: case Cmd::ChargerLevel:
    case Cmd::ChargerSweepDepth: case Cmd::MiCableAuth: case Cmd::ChargerScpSweep:
        return CmdGroup::Charger;
    case Cmd::IdentifyDevice: case Cmd::PdReread: case Cmd::AppleRead: case Cmd::OppoProbe: case Cmd::PdRequest:
    case Cmd::PdReset: case Cmd::PdRelease: case Cmd::Stop: case Cmd::Lease:
    case Cmd::PdAttach: case Cmd::PdHandback: case Cmd::PdTriggerStatus: case Cmd::PdLimit: case Cmd::PdDetach:
        return CmdGroup::Pd;
    case Cmd::Fc:
        return CmdGroup::Fc;
    case Cmd::CableR:   // retired in 1.4: UnknownCmd
        return CmdGroup::Unknown;
    case Cmd::DebugFault: case Cmd::DebugPdos: case Cmd::DebugLink: case Cmd::DebugPdMsg:
    case Cmd::DebugCcMatrix: case Cmd::DebugVconn: case Cmd::DebugEprInfo: case Cmd::DebugLcd:
    case Cmd::DebugCcProbe: case Cmd::EmarkerProbe: case Cmd::AdcRaw: case Cmd::Ripple: case Cmd::DebugEeprom:
    case Cmd::CdcStream:
        return CmdGroup::Debug;
    case Cmd::Store: case Cmd::Lab: case Cmd::Ufcs: case Cmd::LoopProbe:
    case Cmd::PdStress: case Cmd::PdSpec: case Cmd::QRTest:
        return CmdGroup::Tools;
    case Cmd::EmLib: case Cmd::Cards: case Cmd::Twin: case Cmd::BlackBox:
    case Cmd::TransCap: case Cmd::Diagnose: case Cmd::TraceHid: case Cmd::Battery: case Cmd::Guard:
        return CmdGroup::Records;
    }
    return CmdGroup::Unknown;
}

inline constexpr size_t kCmdGroupTableSlots = 0x74;
constexpr std::array<uint8_t, kCmdGroupTableSlots / 2> make_cmd_group_table() {
    std::array<uint8_t, kCmdGroupTableSlots / 2> t{};
    for (const Cmd c : kCmdIds) {
        const uint8_t v = static_cast<uint8_t>(c);
        t[v >> 1] |= static_cast<uint8_t>(static_cast<uint8_t>(cmd_group_of(c)) << ((v & 1) * 4));
    }
    return t;
}
inline constexpr auto kCmdGroupTable = make_cmd_group_table();

constexpr CmdGroup lookup_cmd_group(uint8_t c) {
    if (c >= kCmdGroupTableSlots) return CmdGroup::Unknown;
    return static_cast<CmdGroup>((kCmdGroupTable[c >> 1] >> ((c & 1) * 4)) & 0xFu);
}

constexpr bool cmd_groups_valid() {
    for (const Cmd c : kCmdIds) {
        if (static_cast<uint8_t>(c) >= kCmdGroupTableSlots) return false;
        const CmdGroup g = cmd_group_of(c);
        if (g == CmdGroup::Unknown || lookup_cmd_group(static_cast<uint8_t>(c)) != g) return false;
    }
    return true;
}
static_assert(cmd_groups_valid(), "all kCmdIds must fit in kCmdGroupTable");

// The payload lengths a command takes, checked before its handler runs (BadLength otherwise): bit n = length n (0..6),
// bit 7 = 7 and up. 0xFF = the handler checks for itself: commands that look at a byte first, answer another status for a
// bad length, or whose body is compiled out in some builds (UnknownCmd there for any length).
constexpr uint8_t cmd_len_mask(Cmd cmd) {
    switch (cmd) {
    case Cmd::Reboot: case Cmd::GetIdentity: case Cmd::Memory: case Cmd::PdMatch:
    case Cmd::PdRelease: case Cmd::Stop: case Cmd::PdTriggerStatus: case Cmd::AdcRaw: case Cmd::PdDetach:
        return 0x01;   // none
    case Cmd::SetPage: case Cmd::ChargerHunt: case Cmd::ChargerSweep: case Cmd::ChargerAvsSweep: case Cmd::ChargerScpSweep:
    case Cmd::ChargerLevel: case Cmd::IdentifyDevice: case Cmd::DebugPdos: case Cmd::DebugVconn:
    case Cmd::DebugEprInfo: case Cmd::Events:
        return 0x02;   // 1
    case Cmd::Log: case Cmd::Ping: case Cmd::GetState: case Cmd::GetPdos: case Cmd::GetEmarker: case Cmd::Screenshot:
    case Cmd::ChargerSvoocCap: case Cmd::ChargerSweepDepth: case Cmd::PdReset: case Cmd::PdHandback: case Cmd::EmarkerProbe:
    case Cmd::Ripple: case Cmd::UsbLink:
        return 0x03;   // 0 or 1
    case Cmd::Action: case Cmd::AppleRead: return 0x06;              // 1 or 2
    case Cmd::Button: case Cmd::BootInfo: return 0x08;               // 3
    case Cmd::DebugLink: return 0x0A;                                // 1, or 3 (op 3)
    case Cmd::ChargerCable: case Cmd::DebugLcd: return 0x09;         // 0 or 3
    case Cmd::FlashDump: case Cmd::DebugFault: return 0x20;          // 5
    case Cmd::PdAttach: return 0xF4;                                 // 2, 4, 5, 6 (the cable byte) or 8 (a saved cable)
    case Cmd::PdRequest: return 0x40;                                // 6
#if K2_DIAG_CMDS
    case Cmd::DebugCcProbe: return 0x50;                             // 4 or 6
#endif
    case Cmd::DebugPdMsg: return 0xF8;                               // 3 and up
    case Cmd::MiCableAuth: case Cmd::PdLimit: case Cmd::Lease: case Cmd::CdcStream: case Cmd::Store: case Cmd::Lab:
    case Cmd::Ufcs: case Cmd::QRTest: case Cmd::Diagnose: case Cmd::Battery: case Cmd::Fc: case Cmd::Guard:
        return 0xFE;   // any but none
    default:
        return 0xFF;
    }
}

// The distinct masks (index 0 = 0xFF), and one 4-bit index per command id.
struct CmdLenTable {
    std::array<uint8_t, 16> masks{};
    std::array<uint8_t, kCmdGroupTableSlots / 2> idx{};
    size_t n = 1;
};
constexpr CmdLenTable make_cmd_len_table() {
    CmdLenTable t;
    t.masks[0] = 0xFF;
    for (const Cmd c : kCmdIds) {
        const uint8_t m = cmd_len_mask(c);
        size_t i = 0;
        while (i < t.n && t.masks[i] != m) i++;
        if (i == t.n) { if (t.n == t.masks.size()) return {}; t.masks[t.n++] = m; }
        const uint8_t v = static_cast<uint8_t>(c);
        t.idx[v >> 1] |= static_cast<uint8_t>(i << ((v & 1) * 4));
    }
    return t;
}
inline constexpr CmdLenTable kCmdLenTable = make_cmd_len_table();
static_assert(kCmdLenTable.n > 1, "more than 16 distinct length masks");
inline constexpr auto kCmdLenMasks = kCmdLenTable.masks;
inline constexpr auto kCmdLenIdx = kCmdLenTable.idx;

constexpr bool cmd_len_ok(uint8_t c, size_t n) {
    if (c >= kCmdGroupTableSlots) return true;
    const uint8_t m = kCmdLenMasks[(kCmdLenIdx[c >> 1] >> ((c & 1) * 4)) & 0xFu];
    return (m >> (n < 7 ? n : 7)) & 1u;
}

}  // namespace detail

// The commands that read the flash store (littlefs) or walk the capture ring. One card chunk held the K2's main loop 15-42 ms
// (UGREEN 65W, 2026-12-10) and pushed PD Spec's message reads past their deadlines, so while a PD timing run owns the link
// (Backend::timing_busy) these answer Busy and the host retries after it. RAM reads stay open; the writes keep their own
// refusals (Ok + kCardsErrBusy, Busy + kEmErrBusy / kTwErrBusy, Store Busy). The Black Box is RAM.
constexpr bool store_read(Cmd c, std::span<const uint8_t> p) {
    const uint8_t op = p.empty() ? 0xFF : p[0];
    switch (c) {
    case Cmd::Store: case Cmd::LoopProbe: return true;   // list, check, read log; the loop probe and Host report files
    case Cmd::Battery: return true;                       // every op's status block lists the saved records
    case Cmd::Cards: return op == kCardsList || op == kCardsGet || (op >= kCardsSteps && op <= kCardsIdent);
    case Cmd::EmLib: return op == kEmList || op == kEmGet || op == kEmRecord;
    case Cmd::Twin: return op == kTwList || op == kTwGet || op == kTwPredict || op == kTwUsb;
    case Cmd::PdSpec: return op == kPdSpecSaved || op == kPdSpecSeen;
    case Cmd::TransCap: return op == kTcSave || op == kTcList || op == kTcStored || op == kTcClear;   // the ring: walked per chunk
    default: return false;
    }
}

// Parses `raw`, runs the command on `backend` and writes the response into `out`.
// Returns false when the report is not a request (no response is due); a valid header with a
// bad body (truncated / oversize / wrong length / unknown command) still gets an error response.
template <Backend B>
bool handle_request(std::span<const uint8_t> raw, B &backend, std::span<uint8_t, kFrameSize> out) {
    const ParseResult r = parse_request(raw);
    if (!r.header_valid) return false;
    backend.lease_touch();   // any request from a live host (malformed ones too) keeps its lease; it arms nothing

    int32_t res = detail::kErrBadLen;
    if (r.error == ParseError::None) {
        const Cmd cmd = static_cast<Cmd>(r.cmd);
        const std::span<const uint8_t> p = r.payload;
        // The idle machine wants to know before the command runs (a wake repaints).
        if constexpr (requires { backend.request_seen(true); }) backend.request_seen(wakes_screen(cmd, p.size()));
        if (shell_control(cmd, p)) {
            if constexpr (requires { backend.shell_control_seen(); }) backend.shell_control_seen();
            if constexpr (requires { backend.port_command(); }) { if (cmd != Cmd::Lease) backend.port_command(); }
        }
        if (detail::cmd_len_ok(r.cmd, p.size())) {
            if (store_read(cmd, p) && backend.timing_busy()) {
                res = detail::kErrBusy;
            } else {
                const detail::Req q{p.data(), out.data() + kRspHeader, static_cast<uint8_t>(p.size()), cmd};
                switch (detail::lookup_cmd_group(r.cmd)) {
                case detail::CmdGroup::Control: res = detail::handle_control(q, backend); break;
                case detail::CmdGroup::State:   res = detail::handle_state(q, backend); break;
                case detail::CmdGroup::Charger: res = detail::handle_charger(q, backend); break;
                case detail::CmdGroup::Pd:      res = detail::handle_pd(q, backend); break;
                case detail::CmdGroup::Fc:      res = detail::handle_fc(q, backend); break;
                case detail::CmdGroup::Debug:   res = detail::handle_debug(q, backend); break;
                case detail::CmdGroup::Tools:   res = detail::handle_tools(q, backend); break;
                case detail::CmdGroup::Records: res = detail::handle_records(q, backend); break;
                default:                        res = detail::kErrUnknown; break;
                }
            }
        }
    }
    return detail::finish_reply(out.data(), r.cmd, r.seq, res);
}

}  // namespace k2::remote
