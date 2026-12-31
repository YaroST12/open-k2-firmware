#!/usr/bin/env python3
# SPDX-License-Identifier: GPL-3.0-or-later
# Copyright (C) 2026 Yaraslau Furman
"""Remote control of an Open-K2 over the USB HID interface.

Protocol: include/k2/core/remote_proto.hpp (requests A5 4B, responses A6 4B, 64-byte reports).
Device discovery and the HID transport come from tools/k2_flasher.py.
"""
import argparse
import base64
import functools
import json
import os
import struct
import sys
import time
import zlib
from pathlib import Path

sys.path.insert(0, str(Path(__file__).resolve().parent))
import k2_flasher  # noqa: E402
import k2_lock  # noqa: E402
import k2_select  # noqa: E402
import k2_usb  # noqa: E402
import cable_r  # noqa: E402
import charger_summary  # noqa: E402
import eeprom_dump  # noqa: E402
import step_label  # noqa: E402
import report_card  # noqa: E402
import ripple_scope  # noqa: E402
import twin_proto  # noqa: E402
from k2_flasher import FRAME_SIZE, LinuxHidTransport  # noqa: E402

REQ_MAGIC = b"\xA5\x4B"
RSP_MAGIC = b"\xA6\x4B"
REQ_HEADER, RSP_HEADER = 5, 6
MAX_REQ_PAYLOAD = FRAME_SIZE - REQ_HEADER

CMD_PING, CMD_BUTTON, CMD_GET_STATE, CMD_GET_PDOS, CMD_GET_EMARKER = 1, 2, 3, 4, 5
CMD_ACTION, CMD_SET_PAGE, CMD_REBOOT, CMD_LOG = 6, 7, 8, 9
CMD_SCREENSHOT = 10
CMD_CHARGER_TEST = 0x0B  # read-only RAM suite metadata / paged results
CMD_CHARGER_UNITS = 0x0C  # [n, unit...] the test units of the next run, in order (n = 0: default order)
CMD_CHARGER_CABLE = 0x0D  # [kind, seq(2)] the cable identity of the next START (no payload reads it back)
CMD_CHARGER_HUNT = 0x0E   # [slot] read-only: the evidence of one refused 6 A hunt row
CMD_CHARGER_SWEEP = 0x0F  # [on(1)] retired PPS deep sweep: off = ok, on = BadArg since 2026-12-19 (older firmware: the switch)
CMD_CHARGER_AVS_SWEEP = 0x54  # [on(1)] retired AVS deep sweep: off = ok, on = BadArg since 2026-12-19 (older firmware: the switch)
CMD_CHARGER_SCP_SWEEP = 0x5E  # [on(1)] the SCP deep sweep of the next charger run (off at Light/Medium; Deep turns it on)
CMD_CHARGER_SVOOC_CAP = 0x59  # [mode(1)] SuperVOOC ceiling stage of the next charger run; no payload reads mode + result
CMD_GET_IDENTITY = 0x24  # source identity: VID/PID/bcd, SVIDs, vendor, Apple model
CMD_DEBUG_LINK = 0x25     # debug: 1 hold the link attached, 0 detached (until the next rescan), 2 charger-test VBUS glitch, 3 [deci-C i16] heat warning lab reading
CMD_DEBUG_PD_MSG = 0x23   # debug: feed one PD message (sop, header, data objects) to the parser
CMD_DEBUG_CC_MATRIX = 0x26  # debug: set the CC switch matrix PC13/14/15
CMD_DEBUG_VCONN = 0x27      # debug: VCONN_Swap experiment [op] 0 status, 1 swap, 2 off
CMD_DEBUG_EPR_INFO = 0x28   # debug: [op] 0 status, 1 ask EPR_Get_Source_Cap (gated), 2 ask regardless of the EPR bit
CMD_DEBUG_LCD = 0x29        # debug: LCD DMA state -> [flags, transfers u32, stalls u32]
CMD_DEBUG_CC_PROBE = 0x2A   # debug: [sw0, pc, ms u16 (, modes u16)] hold a SWITCHES0 value on a waiting charger, sample CC
CMD_DEBUG_EEPROM = 0x2B     # lab-only 24Cxx dump (firmware K2_EEPROM_READ=1): [0, bus] probe, [1, bus, abytes, sel, off u16, len] read; [2, 12 expected bytes] cal-clear (K2_EEPROM_CAL_CLEAR=1); [3, off u16, old[16], new[16]] page compare-and-swap (K2_EEPROM_WRITE=1); tools/eeprom_dump.py
CMD_DEBUG_PDOS = 0x20    # debug: load N synthetic PDOs into the PD state (0 = clear)
CMD_ADC_RAW = 0x21        # raw ADC dump (10 channels + the 7 scan slots)
CMD_IDENTIFY_DEVICE = 0x40  # [op] 0 status, 1 start, 2 start + confirm
CMD_PD_REQUEST = 0x41       # [pos, flags (bit0 confirm, bit1 over-load lab-only), mv u16, ma u16] -> [pd::Err]
CMD_PD_RESET = 0x42         # optional [flags]: bit0 confirm, bit1 inline lab-only -> [pd::Err]
CMD_PD_TRIGGER_STATUS = 0x43
CMD_PD_MATCH = 0x45  # passive wants-vs-offers verdict
CMD_USB_LINK = 0x46  # USB / Thunderbolt link from sniffed PD
CMD_PD_REREAD = 0x47  # [op, mask] source-cap re-read (PD mode): 0 status, 1 start + mask, 2 abort, 5 Ra mode on/off, 9 answers, 10 start + every question
CMD_PD_RELEASE = 0x44       # back to 5 V
CMD_PD_DETACH = 0x4F       # no payload: Rd and Ra off, held until `pd attach` -> [result, t_ms u32, vbus_mv u16]; refused = Busy + [result]
CMD_PD_ATTACH = 0x48       # [target_mv u16] [target_ma u16] [flags: bit0 confirm] [cable u8, optional: 0 none, n built-in n-1; absent = keep] -> trigger snapshot; default 5000 mV, above that needs the flag; refused inline / busy = status + [pd::Err] [+ pd::BusyWhy of a busy]
CMD_PD_HANDBACK = 0x49     # optional [flags]: bit0 confirm -> [HandbackVerdict]; lab hand-back (arms the automatic one early)
CMD_APPLE_READ = 0x4A      # lab-only Apple charger readout (SVID 0x05AC): [1] arm + re-request the current contract, [0, part] header (part 0) or one field (1..6)
CMD_STOP = 0x4B            # no payload, no confirm: cancel a charger test, stop FC (measured 5 V release), release PD, disarm a spoof -> [active mask, vbus_mv i32, fc_release_busy]
CMD_OPPO_PROBE = 0x4D      # lab-only OPPO / OnePlus probe (SVID 0x22D9): [0, part] status, [1, flags, steps, 4 x u32] start, [2] stop, [3, flags, mv u16, ma u16] request an advertised point
CMD_PD_LIMIT = 0x4E       # PD limiter (inline): [0] status, [1, limit_mw u32] arm, [2] off, [3, cfg] arm per kind -> 48-byte status; [4] config (k2/pd/pd_limiter.hpp)
CMD_LEASE = 0x4C           # host dead-man lease: [0] status, [1, seconds u16] set the length (0 = default 30 s, max 600) -> [armed, left_s u16, length_s u16, ended]
CMD_DFU_ENTER = 0x30      # clear the app marker and reset into the bootloader
CMD_DEBUG_FAULT = 0x31    # debug: provoke a CPU fault to exercise the [FAULT] handler
FAULT_MAGIC = b"BOOM"
FAULT_KINDS = {"udf": 0, "read": 1, "stack": 2}   # undefined instruction / read of SRAM above the first 96 KB / recursion into the stack guard
DFU_MAGIC = b"DFU!"       # confirm payload (u32 0x21554644 little endian)
CMD_FACTORY_WIPE = 0x33   # erase the file system + our own legacy pages, clear our backup registers, then DFU
FACTORY_WIPE_MAGIC = b"WIPE"   # confirm payload (u32 0x45504957 little endian)
WIPE_TIMEOUT_S = 30.0     # the sector erases block the firmware for several seconds before it replies
CMD_FLASH_DUMP = 0x34     # read-only window into the native device storage
FLASH_DUMP_BASE, FLASH_DUMP_END, FLASH_DUMP_CHUNK = 0x080E0000, 0x08100000, 48
CMD_MEMORY = 0x36         # stacks, RAM budget, littlefs and flash image figures (cached by the firmware, ~1 Hz)
CMD_POWER = 0x37          # idle power: backlight, dim / off timeouts, forced state and AHB divider (the get is read-only)
CMD_SETTINGS = 0x38       # every K2 Settings row: read all, write one by id (k2/ui/settings_wire.hpp)
MEM_FS_CAUTION_PCT, MEM_FS_ERROR_PCT = 20, 10   # file storage free share, k2::memstat kFsCautionPct / kFsErrorPct (the only warning)
CMD_BOOT_INFO = 0x35      # how this boot decided its mode: the K2B1 text line and the first-seconds power samples (RAM only)
BOOT_INFO_TEXT, BOOT_INFO_SAMPLES = 0, 1
WIPE_ERRS = ["ok", "erase failed", "verify failed"]   # k2::factory_wipe::Err
FLASH_STATUS = ["Ok", "Refused", "Busy", "KeyFail", "ProgramError", "WriteProtect", "VerifyFailed"]   # k2::flash::Status
CMD_FC = 0x32             # active fast-charge trigger (scan / trigger / reset / status)
CMD_EM_LIB = 0x61         # saved-cable library: list/get/save/delete/rename/spoof
CMD_CARDS = 0x62          # charger report cards: list / get (chunked) / rename / delete
CMD_TWIN = 0x63           # device twins: list / get (chunked) / predict / learn / rename / delete / run / status / result / usb / cancel
(TW_LIST, TW_GET, TW_PREDICT, TW_LEARN, TW_RENAME, TW_DELETE, TW_RUN, TW_STATUS, TW_RESULT, TW_USB, TW_CANCEL,
 TW_INLINE, TW_IMPORT) = range(13)
TW_RUN_CONFIRM, TW_LEARN_DRY, TW_ERR_NO_CAPS = 1, 1, 8
TW_RUN_WAIT_S = 180       # how long `twin run` follows a run before it gives up waiting (the run itself goes on)
TW_IQ_WAIT_S = 45         # `twin learn inline`: the K2 bounds the run itself (20 s of asking + the resets back), then this
CMD_STORE = 0x60         # flash store: list / save-emarker / save-log
CMD_BLACK_BOX = 0x70       # PD black box ring: read from a cursor / clear / freeze / status (tools/pd_trace.py)
BB_READ, BB_CLEAR, BB_FREEZE, BB_STATUS, BB_CAP_LIST, BB_CAP_READ, BB_CAP_CLEAR = 0, 1, 2, 3, 4, 5, 6
CMD_TRANS_CAP = 0x71      # transition capture: VBUS + CC at ~1 kHz around a PD step (tools/pd_trace.py transition)
TC_STATUS, TC_ARM, TC_TRIGGER, TC_DISARM, TC_SAVE, TC_LIVE, TC_LIST, TC_STORED, TC_CLEAR = range(9)
CMD_DIAGNOSE = 0x72       # Black Box diagnosis (read-only): status / line / finding (also tools/pd_trace.py diagnose)
DG_STATUS, DG_LINE, DG_FINDING = range(3)
CMD_CDC_STREAM = 0x2C     # the CDC port's binary stream and text log tap, driven over HID: [0] status, [1, mask, hz u16, history] start, [2] stop, [3, on] log -> [err, mask, log_on, session]
CMD_EVENTS = 0x10         # change events: [op] 0 status, 1 arm / keepalive, 2 off -> [on, seq, was_on, bits]; A8 4B reports
EV_STATUS, EV_ARM, EV_OFF = 0, 1, 2
CHANGE_BITS = ("cards", "run", "pdspec", "contract", "settings", "cables", "twins", "resync")   # bit 0 first
EVENTS_KEEPALIVE_S = 5.0
CMD_TRACE_HID = 0x73      # Black Box ring pushed over HID: stop / start / keepalive / status (tools/pd_trace.py hid-stream)
TH_STOP, TH_START, TH_KEEPALIVE, TH_STATUS = range(4)
TH_FLAG_ALL = 0x01        # start: from the oldest ring record instead of now
CMD_LAB = 0x51            # lab probes: PA8 load pulse
CMD_CABLE_R = 0x50        # retired in 1.4 (passive cable resistance): reserved, never reused; `cable-r` reads GET_STATE instead
CMD_UFCS = 0x52           # UFCS frame/timing tuner (RAM only) and the 5 V handshake + opener probe (tools/ufcs_sweep.py)
CMD_QRTEST = 0x53         # QR scan-test rig (k2/ui/ui_qrtest.hpp): fit table / full-screen test QR / stop; draws only
QRTEST_LIST, QRTEST_SHOW, QRTEST_STOP = 0, 1, 2
QRTEST_CHUNK = 48
CMD_EMARKER_PROBE = 0x56  # silent-cable-chip probe: optional [vconn_pc]; raw ADC samples of the idle and VCONN phases (k2/pd/ra_probe.hpp)
# raprobe::Refusal and raprobe::ArgError, index = the byte the K2 sends; the text is what the operator should read
RA_PROBE_REFUSALS = ["", "a sink is inline (a charger or load downstream)", "a PD contract is active",
                     "Rd is presented (a boot-mode pin or an engine holds it)", "the Ra mode is on",
                     "an identify / probe / re-read / VCONN experiment is running", "VBUS reading unavailable",
                     "VBUS is 1 V or more: something powers the port", "the chip bus did not answer",
                     "a source level sits on a CC line (a charger waiting for a sink?): VCONN was not applied"]
RA_PROBE_ARG_ERRORS = ["", "vconn_pc above 7", "vconn_pc has PC13 set (an Ra on the CC1 net, never together with VCONN)"]
RA_PROBE_PHASES = ["idle", "vconn_cc1", "vconn_cc2"]
RA_PROBE_SAMPLE_MS = [2, 10, 100]      # k2::raprobe::kSampleMs, per phase
RA_PROBE_TIMEOUT_S = 3.0               # the K2 blocks for the ~330 ms plan
# ---- PD Stress (docs/features/PD_SPEC_CHECK.md): constants ----
CMD_PD_STRESS = 0x55      # PD Stress: status / start / result (chunked) / stop (k2/core/remote_proto.hpp, tools/pd_stress.py)
PDS_STATUS, PDS_START, PDS_READ, PDS_STOP = 0, 1, 2, 3
PDS_CHUNK = 48
PDS_FLAG_CONFIRM = 1 << 0
PDS_STATES = ["idle", "resuming", "running", "finished"]
# Same order as k2::pdstress::StartResult / Stop (include/k2/pdstress/engine.hpp); tests/test_pd_stress.py checks the sync.
PDS_STARTS = ["ok", "ports busy", "no PD source", "link inline", "no sequence applies", "no record buffer", "already running",
              "no power monitor"]
PDS_STOPS = ["running", "done", "cancelled", "run time cap", "transition cap", "second source hard reset", "second K2 hard reset",
             "VBUS over the limit", "load on the output", "no recovery without a replug", "step stuck", "no PD contract",
             "link inline", "too many K2 reboots"]
# ---- end PD Stress constants ----
# ---- PD Spec Check (docs/features/PD_SPEC_CHECK.md): constants ----
CMD_PD_SPEC = 0x5A        # PD Spec Check: status / start / result (chunked) / stop (k2/core/remote_proto.hpp, tools/pd_spec.py)
CMD_CHARGER_LEVEL = 0x5B  # [level(1)] the level of the next charger run (0 medium, 1 light, 2 deep); Deep sets the SCP sweep
CMD_CHARGER_SWEEP_DEPTH = 0x5D  # [] reads, [depth(1)] sets the deep-sweep step of the next charger run (0 100 mV, 1 200 mV, 3 20 mV; 2 phone retired)
CMD_MI_CABLE_AUTH = 0x5C  # Xiaomi cable-side auth (emk_spoof::MiAuthCfg): [0] read, [1, on, key, trailing u32 LE, half, reply, payload] set; rsp [on, key, trailing(4), half, reply, payload]
PSC_STATUS, PSC_START, PSC_READ, PSC_STOP = 0, 1, 2, 3
PSC_SAVED = 4             # read card N's saved run file (no 0 = the newest); op 2 serves the newest saved run when RAM has none
PSC_SEEN = 5              # the seen record of card N's saved run (no 0 = the newest) and the K2's boot counter / uptime now
PSC_CHUNK = 48
PSC_FLAG_CONFIRM = 1 << 0
PSC_FLAG_FULL20 = 1 << 1  # PPS 20 mV steps over the whole APDO window instead of the fine zones (pdspec::kOptFull20)
PSC_FLAG_UNLOCKS = 1 << 4  # judge every unlock in turn: the plain cable, the EPR spoof, the Xiaomi 6 A cable (pdspec::kOptUnlocks)
PSC_FLAG_PHONE = 1 << 3   # PPS 20 mV over the fine zones plus 6.6-11 V and 13.6-21 V, where phones sit (pdspec::kOptPhone); full20 wins
# start flag bit2 is retired (was any-list; never reused, BadArg); status flags bit2 = held at the list warning, a second START goes past it
PSC_FAMILY_MASK = 0x9FFF  # pdspec::kFamAll: the run units, the AVS and EPR AVS walks, one caps family per PD revision, bit 15 = new form; 0 = all
PSC_UNIT_MASK = 0x3F     # the status block's u8 bits: one per k2::pdspec::Family (run unit)
# pdspec kFam*, low bit first (tools/pdspec_blob.py FAM_BITS is the reference): short names of --families
PSC_FAM_BITS = [("fixed", 0x1), ("pps", 0x2), ("pps-timeout", 0x4), ("epr-timeout", 0x8), ("reset", 0x10), ("detach", 0x20),
                ("avs", 0x40), ("epr-avs", 0x80), ("r20", 0x100), ("r30", 0x200), ("r31", 0x400), ("r32", 0x800), ("r33", 0x1000)]
PSC_FAM_GROUPS = {"caps": 0x1F00, "transitions": 0x1, "timeouts": 0x4 | 0x8, "hard-reset": 0x10 | 0x20, "pps-avs": 0x2 | 0x40,
                  "sweeps": 0x2 | 0x40 | 0x80}
PSC_CABLES = {"default": 0, "off": 1, "3a": 2, "5a": 3, "epr": 4}   # pdspec kPick*; 16 + n = built-in vendor identity n, 64 + n = saved clone n
PSC_STATES = ["idle", "running", "finished"]
# Same order as k2::pdspec::StartResult / Stop / Family (include/k2/pdspec/engine.hpp); tests/test_pd_spec.py checks the sync.
PSC_STARTS = ["ok", "ports busy", "no PD source", "link inline", "K2 powered by the charger", "no power monitor", "already running", "bad source list",
              "cable not presented"]
# Status flags bits4-6: why the picked cable was not presented (emkra::Refuse, then PdSpecSession::kCableWhyNotShown).
PSC_SAVES = ["none", "pending", "saved", "same", "summary", "failed", "partial", "kept"]   # status byte 17 (PdSpecSession::kSave*)
PSC_CHAIN = ["none", "pending", "started", "skipped", "refused", "cancelled"]   # status byte 19 bits1-3 (PdSpecSession::kChain*)
PSC_CABLE_WHY = ["", "inline", "contract", "busy", "pinned-rd", "vconn", "line", "not presented"]
PSC_STOPS = ["running", "done", "cancelled", "VBUS over the limit", "load on the output", "source did not come back", "step stuck",
             "no PD contract", "link inline", "run time cap", "source list changed"]
PSC_FAMILIES = ["Transitions", "PPS/AVS", "PPS timeout", "EPR timeout", "Hard Reset", "Detach"]
PSC_FAMILY_ALIASES = {"pps-steps": "pps"}   # older names of the PPS walk
# ---- end PD Spec Check constants ----
# ---- Loop probe (docs/features/LOOP_PROBE.md): constants ----
CMD_LOOP_PROBE = 0x57     # loop probe: the stored result file /lp/last.rec, chunked read only (k2/loopprobe/loop_probe_hw.hpp)
LOOP_CHUNK = 48           # remote::kLoopProbeChunk
CMD_GUARD = 0x5F          # power guard: fuse / charge limiter / bench supply (k2/guard, tools/k2_guard.py)
CMD_BATTERY = 0x58        # battery efficiency recorder: status / start / end / next / finish / config / list / read / continue (k2/battery)
BATTERY_CHUNK = 48        # battery::wire::kChunk
# ---- end Loop probe constants ----
UFCS_STATUS, UFCS_GET, UFCS_SET, UFCS_RESET, UFCS_PROBE, UFCS_STOP, UFCS_READ, UFCS_INFO = range(8)
# The session's information questions (k2::ufcs::Answers, include/k2/fastcharge/ufcs.hpp), in wire order.
UFCS_ASKS = ["source_info", "device_info", "cable_info", "error_info", "config_watchdog", "verify_request"]
UFCS_ASKS_INFO = 4   # the first of them: the information questions (ufcs::kAsksInfo)
UFCS_ANSWERS = ["not-asked", "pending", "answered", "refused", "no-answer", "accepted", "cut"]
UFCS_REFUSE = {1: "not recognised", 2: "not supported", 3: "busy", 4: "out of range", 5: "other"}   # table 24
UFCS_SLOTS = [(0, 8), (8, 8), (16, 10), (26, 4), (30, 0), (30, 0)]   # (offset, size) of each payload in the reply's raw bytes; 0: none kept
# Error_Information bits (table 22): 8..6 since 2024, the others only in the 2022 list.
UFCS_FAULTS = {14: "watchdog overflow (2022)", 13: "CRC output shutoff (2022)", 12: "input power lost (2022)",
               11: "leakage over 300 mA (2022)", 10: "input UVP (2022)", 9: "input OVP (2022)", 8: "D+ OVP", 7: "D- OVP",
               6: "CC OVP", 5: "internal or battery OTP (2022)", 4: "port OTP (2022)", 3: "SCP (2022)", 2: "OCP (2022)",
               1: "UVP (2022)", 0: "OVP (2022)"}
UFCS_CHUNK = 48
# Same order and ranges as k2::ufcs::kFields (include/k2/fastcharge/ufcs_tune.hpp); tests/test_k2_remote_ufcs.py checks the sync.
UFCS_FIELDS = [
    ("addr", 0, 7, 1), ("version", 0, 63, 1), ("ctl", 0, 7, 0), ("data", 0, 7, 1), ("opener", 0, 255, 0),
    ("keepalive", 0, 255, 0), ("retry", 1, 1000, 20), ("listen", 50, 5000, 500), ("crcsync", 0, 1, 0),
    ("crcinit", 0, 255, 0), ("crcpoly", 1, 255, 0x29), ("crclsb", 0, 1, 0), ("stop", 1, 2, 1),
    ("baud", 1200, 230400, 115200), ("delay", 0, 200, 10), ("dm", 0, 2, 0), ("dp", 0, 1, 0),
]
UFCS_STATES = ["idle", "running", "done"]
UFCS_VERDICTS = ["none", "no-handshake", "silent", "garbage", "answered", "overvoltage", "source-lost", "inline", "stopped"]
UFCS_CLASSES = ["none", "mirror", "delayed"]
UFCS_STARTS = ["ok", "busy", "inline", "not-5v", "no-monitor", "resetting"]
CMD_RIPPLE = 0x22         # ripple capture on PA1, samples follow as stream frames
CMD_SCREEN_DATA = 0x8A          # stream frames of a screenshot
CMD_RIPPLE_DATA = 0x8B          # stream frames of a ripple capture: offset(2) + u16 samples
SHOT_FLAG_LAST, SHOT_FLAG_ABORT = 0x01, 0x80
SHOT_FORMAT_RLE565 = 1

STATUS_OK, STATUS_UNKNOWN_CMD, STATUS_BAD_LENGTH, STATUS_BAD_ARG, STATUS_BUSY, STATUS_NEED_CONFIRM = 0, 1, 2, 3, 4, 5
STATUS_NAMES = {0: "ok", 1: "unknown command", 2: "bad length", 3: "bad argument", 4: "busy",
                5: "needs --confirm: this raises the output above 5 V or drives D+/D-"}

BUTTONS = {"back": 0, "minus": 1, "ok": 2, "plus": 3}
ACTIONS = {"pd-rescan": 1, "emarker": 2, "energy-reset": 3, "fc-scan": 4, "fc-reset": 5, "identify": 6,
           "twin-save": 7,   # Link > Sink "Save as twin" (K2_TWIN); asking the device inline resets the link: --confirm
           "link-reset": 8,  # Link's Charger and Sink pages: Reset & re-read; an inline Hard Reset asks for --confirm (the K2's second press)
           "epr-read": 9}    # Link > Charger "Ask for 5A/EPR offers": the EPR 50V 5A identity presented by a re-attach
# Actions the firmware refuses without the confirm byte (remote::action_needs_confirm): they raise VBUS above 5 V.
ACTIONS_NEED_CONFIRM = ("fc-scan",)

# Cmd::Settings (0x38): every K2 Settings row by its fixed id (include/k2/ui/settings_wire.hpp setwire::Id, same order; the
# web's tools/web/k2proto.js SETTINGS is the same table: tests/test_settings_table.py compares all three). kind: toggle,
# pick (choices = labels in value order), range (min..max), list (choices = (value, label)), usb (choices = (flags, label);
# net and webusb modes only on builds that have them).
SETTINGS_USB_MODES = [(0, "off"), (1, "HID"), (5, "HID+Net"), (8, "WebUSB"), (9, "HID+WebUSB")]   # 2 (the drive) retired in 1.4
SETTINGS = [
    {"key": "usb_link", "label": "USB Link", "kind": "usb", "min": 0, "max": 15, "choices": SETTINGS_USB_MODES},
    {"key": "autorotate", "label": "Autorotate", "kind": "pick", "min": 0, "max": 4,
     "choices": ["Auto", "Manual 0 deg", "Manual 90 deg", "Manual 180 deg", "Manual 270 deg"]},
    {"key": "rotate_buttons", "label": "Rotate buttons", "kind": "toggle", "min": 0, "max": 1, "choices": ["Off", "On"]},
    {"key": "screenshot", "label": "Screenshot", "kind": "toggle", "min": 0, "max": 1, "choices": ["Off", "On"]},   # retired 2026-12-05: present only on older firmware (build bit 0)
    {"key": "smoothing", "label": "Smoothing", "kind": "pick", "min": 0, "max": 3, "choices": ["Off", "Low", "Medium", "High"]},
    {"key": "wake_port", "label": "Wake port", "kind": "toggle", "min": 0, "max": 1, "choices": ["Off", "On"]},
    {"key": "test_level", "label": "Test level", "kind": "pick", "min": 0, "max": 2, "choices": ["Medium", "Light", "Deep"]},
    {"key": "legacy_units", "label": "Huawei/Samsung", "kind": "toggle", "min": 0, "max": 1, "choices": ["Off", "On"]},
    {"key": "sweep_resolution", "label": "Sweep step", "kind": "pick", "min": 0, "max": 3,
     "choices": ["100mV", "200mV", "Phone", "20mV"], "retired": [2]},   # Phone retired 2026-12-19: the K2 refuses it, reads it as 100mV
    {"key": "long_back", "label": "Long Back", "kind": "pick", "min": 0, "max": 6,
     "choices": ["Home", "Numbers", "Graphs", "Link", "Tools", "Log", "K2"],
     "aliases": {"Lines": 1, "Ripple": 2}},   # the old ring stops, now views of Numbers and Graphs
] + [{"key": f"home_box_{i}", "label": f"Home box {i}", "kind": "pick", "min": 0, "max": 9,
      "choices": ["Rotating", "PD Req", "Energy", "Drop", "E-Marker", "CC1/2", "D+/D-", "Battery", "Load R", "Off"]} for i in (1, 2, 3)] + [
    {"key": "brightness", "label": "Brightness", "kind": "range", "min": 10, "max": 100, "choices": None},
    {"key": "dim_after", "label": "Dim after", "kind": "list", "min": 0, "max": 300,
     "choices": [(0, "Never"), (30, "30 s"), (60, "60 s"), (120, "2 min"), (300, "5 min")]},
    {"key": "screen_off", "label": "Screen off", "kind": "list", "min": 0, "max": 1800,
     "choices": [(0, "Never"), (120, "2 min"), (300, "5 min"), (600, "10 min"), (1800, "30 min")]},
    {"key": "spec_after", "label": "Then PD Spec", "kind": "toggle", "min": 0, "max": 1, "choices": ["Off", "On"]},   # retired 2026-12-19: present only on older firmware (build bit 3)
]
SETTINGS_BUILD_SCREENSHOT, SETTINGS_BUILD_NET, SETTINGS_BUILD_WEBUSB, SETTINGS_BUILD_PDSPEC = 1, 2, 4, 8
# Retired rows keep their wire id; only an older firmware (its build bit) still has the row: key -> (build bit, retired on).
SETTINGS_RETIRED = {"screenshot": (SETTINGS_BUILD_SCREENSHOT, "2026-12-05"), "spec_after": (SETTINGS_BUILD_PDSPEC, "2026-12-19")}
# ACTION 9 (epr-read) answers Ui::PresentResult; the outcome is the K2's toast and the offers read after it.
EPR_READ_RESULTS = ["started", "comeback (the K2 reboots through the gap)", "inline: nothing sent", "busy, retry", "refused"]
# ACTION 8 (link-reset) answers Ui::LinkResetResult; 2 (needs the second press) comes back as the need-confirm status instead.
LINK_RESET_RESULTS = ["rescanning", "resetting link (Hard Reset)", "needs confirm", "power the K2 via its USB port",
                      "busy, retry", "no active link"]
SOPS = {"sop": 0, "sop1": 1, "sop2": 2}
# Rotation pages (settable with `page`; they land entered, not in the ring view), then the submenus (opened from Tools, Link or
# the K2 page): the state reports a showing submenu as 7 + its index. Connection and Diag can also be opened remotely.
PAGES = ["home", "detail", "chargertest", "lines", "settings", "graphs", "ripple", "trigger", "emarker", "pdtrigger", "cabler", "blackbox", "spoof", "usblink", "autorotate", "cards", "share", "connection", "diag", "qrtest", "twin", "loopprobe", "pdstress", "diagnosis", "battery", "memory", "display", "tools", "homeboxes", "pdspec", "compat", "ctsettings", "supply", "fuse", "chargelimit"]
ROTATION_PAGES = 7
# Names the old numbering used, still accepted by `page`: they open Connection on the matching tab. The firmware
# reads kConnTabAlias + tab (include/k2/ui/ui_types.hpp) as "open Connection on that tab"; the state itself reports a
# showing Connection as its menu index (17), whatever the tab.
CONN_ALIAS_BASE = len(PAGES)   # kConnTabAlias = kMenuPageBase + Menu::Count
CONN_TABS = ["source", "cable", "sink"]
CONN_ALIASES = {"source": CONN_ALIAS_BASE, "pd": CONN_ALIAS_BASE,
                "cable": CONN_ALIAS_BASE + 1, "emarker": CONN_ALIAS_BASE + 1,
                "sink": CONN_ALIAS_BASE + 2, "identify": CONN_ALIAS_BASE + 2}
CABLE_LIBRARY = "cables"   # Tools > Cable library: its menu name, emarker, opens Connection's Cable tab since the old numbering
# Menu pages `page` can open directly: every menu but Share (needs a record), QrTest (needs its params) and the retired Cable R
# ("cabler", 1.4: the slot stays so later numbers hold), as Ui::goto_page refuses those (tests/test_page_names.py pins them).
RETIRED_MENUS = {"cabler": "1.4", "blackbox": "1.4.3 (captures: k2_remote blackbox, the web)"}
OPENABLE_MENUS = tuple(m for m in PAGES[ROTATION_PAGES:] if m not in ("share", "qrtest") and m not in RETIRED_MENUS)


def page_name(i):
    """GET_STATE.page: 0..6 rotation pages, 7 + Menu while a submenu is open."""
    if i < ROTATION_PAGES:
        return PAGES[i]
    if i < len(PAGES):
        return ("settings/" if PAGES[i] in ("usblink", "autorotate", "memory", "display", "homeboxes", "ctsettings") else "tools/") + PAGES[i]
    if CONN_ALIAS_BASE <= i < CONN_ALIAS_BASE + len(CONN_TABS):
        return "tools/connection/" + CONN_TABS[i - CONN_ALIAS_BASE]
    return str(i)


# include/k2/pd/pd_sink.hpp / pd_identify.hpp enums, in order
PD_ERRS = ["ok", "no source caps", "bad PDO position", "over the voltage cap", "voltage outside the PDO range",
           "inline: a live sink is attached", "busy", "PDO advertises no current",
           "a spoof is armed on the K2 (`emarker spoof off` or `stop` first)",   # 8..11: `pd attach --cable`
           "through a cable: the charger has to be straight in the top port", "the K2 is powered from this port", "pinned Rd"]
PD_ERR_INLINE = PD_ERRS.index("inline: a live sink is attached")   # pd::Err::Inline, carried by refusals' payload byte 0
PD_ERR_BUSY = PD_ERRS.index("busy")   # pd::Err::Busy: the status name already says it, so the text adds only the reason below
# pd::BusyWhy in order (include/k2/pd/pd_sink.hpp): the optional second payload byte of a refused PD_REQUEST
BUSY_WHYS = ["", "a protocol scan or tool owns the port", "legacy unit running (PD-silent)", "identify running", "probe running",
             "re-announcing the source caps first", "negotiation in flight (previous request not settled)",
             "bench supply on or fuse tripped"]
# pd::HandbackVerdict in order: the reply payload byte of CMD_PD_HANDBACK (allowed or the refusal reason)
# pd::InlineCause in order (include/k2/pd/inline_cause.hpp, inline_cause_name): what latched the inline state
INLINE_CAUSES = ["none", "load", "sink request", "vbus rise", "foreign vbus", "far rd"]
HANDBACK_VERDICTS = ["allowed", "protocol scan running", "confirm needed", "not inline", "no contract owned",
                     "far sink Request seen this attach", "already handed back this attach"]
SINK_STATES = ["idle", "epr-entering", "epr-wait-caps", "requesting", "transition", "ready", "aborting", "failed"]
SINK_RESULTS = ["none", "ok", "rejected", "wait-exhausted", "timeout", "tx-failed", "hard-reset", "soft-reset",
                "aborted", "over-cap", "epr-failed", "bad-choice", "not-offered"]
# Step.detail of an EPR skip (charger_test.hpp kDetailEprFail / kDetailMonitor*): above 128 + pd::Err, so no engine table names them.
EPR_DETAILS = {136: "cause unknown", 137: "cable not EPR capable", 138: "no VCONN from source",
               139: "no EPR bit in RDO", 140: "source busy, retry", 141: "no EPR bit in PDO", 142: "invalid reason", 143: "invalid reason",
               144: "EPR: above K2's 36V monitor", 145: "EPR: above K2's 48V monitor", 146: "EPR: above the K2's monitor",
               147: "EPR offered: needs EPR cable", 148: "EPR list withheld: cable-gated",
               149: "cause unknown", 150: "cable not EPR capable",
               151: "no VCONN from source", 152: "no EPR bit in RDO",
               153: "source busy, retry", 154: "no EPR bit in PDO",
               155: "not unlocked (no OEM chain)", 156: "not unlocked (chain unfinished)", 157: "not unlocked (3 A cable)",
               158: "not unlocked (vendor not accepted)", 159: "not unlocked (source reset)"}
# include/k2/chargertest/charger_test.hpp HuntCause (in order) and the sink's ReqAnswer (include/k2/pd/pd_sink.hpp)
HUNT_CAUSES = ["none", "no-chain", "chain-stalled", "inside-chain", "request-held", "fixed-pdo", "cable-cap",
               "apdo-stale", "capped-5a", "refused-offer", "unexplained"]
HUNT_ANSWERS = ["none", "accept", "reject", "wait"]
ID_STATES = ["idle", "running", "done", "aborted"]
# include/k2/pd/pd_identify.hpp IdStep: the mask bit of a step is 1 << its index (the asking order differs: sink-cap-ext follows sink-cap)
ID_STEPS = ["identity", "svids", "modes", "sink-cap", "status", "revision", "battery-cap", "battery-status", "mfr-info",
            "batt-mfr-info", "sink-cap-ext", "done"]
ID_OP_EXT = 3   # remote::kIdentifyOpExt: the second status part (full masks, dual-role reasons, Sink_Capabilities_Extended)
ID_DRP_WHY = [(1, "cc-toggle"), (2, "sink-pdo"), (4, "drp-bit")]   # pd::kIdDrp*
ID_POLL_S = 8.0
# include/k2/pd/pd_reread.hpp: RereadState, RereadStep (the mask bit of a step is 1 << its index)
REREAD_STATES = ["idle", "running", "done", "aborted"]
REREAD_STEPS = ["caps-ext", "identity", "svids", "get-cap", "get-cap-2", "modes", "mfr-info", "done"]   # the last two steps are the survey's, never asked by the lab command
REREAD_DEFAULT_MASK = 15   # caps-ext, identity, svids, one Get_Source_Cap
SINK_CAP_EXT_MODES = ["silent", "skedb", "not-supported"]   # pd::SinkCapExtMode, PD_REREAD op 3
REREAD_POLL_S = 14.0       # attach 8 s + settle 1 s + steps 2.5 s (include/k2/pd/pd_reread.hpp)
# fc::Proto, fc::State, fc::Fail, fc::Outcome in enum order (include/k2/fastcharge/fc_engine.hpp, fc_scan.hpp)
FC_PROTOS = ["qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"]
FC_STATES = ["idle", "negotiating", "active", "failed"]
FC_FAILS = ["none", "need confirm", "over limit", "no power monitor", "busy", "unsupported", "no handshake",
            "no response", "voltage not reached", "overvoltage", "source lost", "aborted", "PD or load active",
            "no answer", "handshake ok", "detected", "acked, no change", "set not taken", "no VBUS", "no ready answer"]
FC_OUTCOMES = ["-", "accepted", "rejected", "skipped"]
FC_OP_STATUS, FC_OP_RESET, FC_OP_SCAN, FC_OP_TRIGGER = 0, 1, 2, 3
FC_OP_VOOC = 4             # vooc-monitor: the passive inline VOOC monitor readout (see decode_vooc_summary)
FC_CONFIRM, FC_ALLOW_INLINE = 1, 2   # request flags: confirm the voltage / override the load guard
FC_SAFE_MV = 5000          # above this (and for the scan) a request needs --confirm
TEST_GROUPS = ["pd", "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo"]
TEST_ALGORITHMS = ["pd2-fixed", "pd3x-fixed", "epr", "spr-avs", "pps", "qc2", "qc3", "qc3+", "afc",
                   "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo",
                   "pd3.0-revision", "pd3.1-revision", "pd3.2-revision", "epr-avs", "qc2b", "qc3b"]
TEST_ALGORITHM_GROUPS = [0, 0, 0, 0, 0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 0, 0, 0, 0, 1, 2]
TEST_STAGES = ["algorithms", "group", "cable", "identity", "review", "running", "results", "steps", "detail", "resume",
               "changes", "ask", "refuse", "waiting", "custom", "listwarn"]   # "algorithms" = the Tests list (presets), "custom" = its
                                             # per-family sub-list (the "group" pages hang off it); "cable" = the Spoof list;
                                             # "identity"/"ask" are retired numbers (kept reserved on the wire);
                                             # "refuse" = the Ra guard said no (a cable is on the plug): start anyway, or skip the spoof for this run;
                                             # "waiting" = START presented Rd and waits for the charger (OK or BACK cancels it)
                                             # "listwarn" = the caps are in and differ from the card's last list: start anyway, or cancel
TEST_ALL = (1 << len(TEST_ALGORITHMS)) - 1
TEST_SWEEP_BIT = 1 << 31   # draft_selected bit 31 = the PPS deep sweep on (remote_proto.hpp)
TEST_AVS_SWEEP_BIT = 1 << 30   # draft_selected bit 30 = the AVS deep sweep on (older firmware; reads 0 since 2026-12-19)
TEST_LEVEL_SHIFT = 28          # draft_selected bits 28..29 = the level of the next run (charger_test::Level)
TEST_LEVEL_MASK = 3 << TEST_LEVEL_SHIFT
TEST_SCP_SWEEP_BIT = 1 << 27   # draft_selected bit 27 = the SCP deep sweep on (remote_proto.hpp)
TEST_DARK_BIT = 1 << 27        # run_selected bit 27 = the run's charger went dark (no contract after a Hard Reset)
SWEEP_DEPTHS = ["100", "200", "phone", "20"]   # ctsweep::Depth order (mV); phone retired 2026-12-19 (refused, reads 100 mV)
SWEEP_DEPTHS_OFFERED = ["100", "200", "20"]     # what charger-sweep-depth sets, in the K2's Settings order
TEST_LEVELS = ["medium", "light", "deep"]   # charger_test::Level order: Medium 0 (the default), Light 1, Deep 2
TEST_STATES = ["idle", "baseline", "requesting", "holding", "releasing", "done", "stopped", "unsafe", "detach charger", "initializing...",
               "svooc ceiling", "pd spec"]
TEST_RESULTS = ["pending", "running", "pass", "fail", "skip"]
# charger_test::Unit in enum order (include/k2/chargertest/charger_test.hpp): Pd, the legacy protocols, then the low PPS/AVS rows
TEST_UNITS = ["pd", "qc2", "qc3", "qc3+", "afc", "fcp", "scp", "vooc", "svooc", "svooc65", "ufcs", "vivo", "pd-low"]
TEST_REASONS = ["none", "disabled", "not advertised", "over voltage cap", "not implemented", "confirm no load",
                "no power monitor", "no source", "load attached", "tool busy", "fake offers", "request failed",
                "timeout", "voltage outside band", "hard reset", "source lost", "cancelled", "5V release failed",
                "offers changed", "PD active: use QC port", "revision cannot be forced",
                "select at least one test", "physical cable limit", "unsupported PDO layout", "charger stayed in PD",
                "rebooted during request", "rebooted during handover", "EPR entry refused", "no contract",
                "source shut off (needs replug)", "no PD after re-attach", "VBUS cut, source recovered", "blocked by PD",
                "no QC3+ response", "rebooted 3x", "needs external power", "PD gave up before START", "Class A only (no 20 V)",
                "not unlocked", "20 V via QC3 only", "PD only (output off)", "capped below target", "withdrawn by source", "wrong voltage on 5V contract", "needs load", "floored above target", "step resolution", "HID-cable loop: 5V lock", "advertised", "light run: not asked", "port cuts without load", "output folds back", "Xiaomi chain", "transition check", "D+/D- open: flip or data cable", "VID not OPPO/OnePlus/vivo", "no VBUS with OPPO cable", "output dips", "VBUS lost, no handshake", "no QC2 level", "floor above QC3 min", "floor above SCP min", "max current failed"]
TEST_MAX_STEPS = 112  # Runner's bounded storage: pd::kMaxPdos * 6 + 46
# fastcharge::Protocol in enum order (include/k2/fastcharge/fastcharge_classify.hpp)
FC_NAMES = ["...", "NO INPUT", "NO QUICK", "DCP 5V", "QC3.0", "QC2.0 5V", "QC2.0 9V", "QC2.0 12V",
            "QC2.0 20V", "AFC FCP", "SCP", "APPLE 2.4A", "APPLE 2.1A", "APPLE 1.0A", "USB2.0 HI",
            "USB1.1 LOW", "SAM 2.0A", "VOOC WARP", "SVOOC", "PD PE", "PD MTK", "PD", "USB DATA", "PD?"]
ADC_CHANNELS = [0, 1, 2, 3, 4, 5, 6, 7, 16, 17]
ADC_SCAN = ["aux", "cc1", "cc2", "dp", "dm", "ntc", "vref"]
RIPPLE_SAMPLES = 512
RIPPLE_FULL_SCALE = 4095
CHIPS = {0: "none", 1: "INA228", 2: "INA226", 3: "INA237"}
# The request ceiling per monitor chip (power::max_request_mv): 36 V INA226, 48 V INA228 / INA237; unknown = 36 V.
REQUEST_CEILING_MV = {"INA226": 36000, "INA228": 48000, "INA237": 48000}
DEFAULT_CEILING_MV = 36000


def request_ceiling_mv(monitor):
    return REQUEST_CEILING_MV.get(monitor, DEFAULT_CEILING_MV)


SPEC_REVS = {0: "unknown", 1: "PD2.0", 2: "PD3.x", 3: "reserved"}
PDO_TYPES = {0: "unknown", 1: "fixed", 2: "battery", 3: "variable", 4: "pps", 5: "avs"}

SHORT_PRESS_MS = 100
LONG_PRESS_MS = 700    # firmware long-press threshold is 500 ms


class FrameError(ValueError):
    pass


SNIFF_REFUSED_PORTS, SNIFF_REFUSED_NO_RAM, SNIFF_REFUSED_SVOOC = 1, 2, 3   # remote::SniffRefusal: the one byte of a refused `lab sniff`


class RemoteError(RuntimeError):
    def __init__(self, status, cmd, payload=b""):
        self.status, self.cmd, self.payload = status, cmd, payload
        text = f"command {cmd} failed: {STATUS_NAMES.get(status, status)}"
        if cmd == CMD_CHARGER_TEST and status == STATUS_BUSY:
            text += " (RAM results changed; retry charger-test results)"
        if cmd == CMD_PD_REREAD and status == STATUS_BUSY:
            text += " (a protocol scan, PD Stress or twin run owns the link, or a far sink is inline: nothing was changed; a run's end releases its own attach; after `pd detach`, `pd attach` first)"
        if cmd == CMD_DEBUG_LCD and status == STATUS_BUSY:
            text += " (flash bench refused: a protocol scan, port owner, FC scan, UFCS probe, sniff, stepped write or scratch lease is running; nothing was written)"
        if cmd == CMD_DEBUG_LCD and status == STATUS_NEED_CONFIRM:
            text += " (the flash bench programs and erases one debug-ring sector: add --confirm)"
        if cmd == CMD_DEBUG_LCD and status == STATUS_UNKNOWN_CMD:
            text += " (not in this build: `debug flash` is compiled in only with K2_DIAG_CMDS=1)"
        if cmd == CMD_DEBUG_CC_PROBE and status == STATUS_UNKNOWN_CMD:
            text += " (not in this build: the CC probe is compiled in only with K2_DIAG_CMDS=1)"
        if cmd == CMD_DEBUG_CC_PROBE and status == STATUS_BUSY:
            text += " (the K2 is not passive: a protocol scan, a contract, Rd, VBUS at 1 V or more; the [CCPROBE] log line names the reason)"
        if cmd == CMD_DEBUG_CC_PROBE and status == STATUS_BAD_ARG:
            text += " (sw0 with a pull-up bit, a VCONN bit with PC13 high or with PDWN on the same line; ms 10..5000; pc 0..7)"
        if cmd == CMD_DEBUG_EEPROM and status == STATUS_UNKNOWN_CMD:
            text += " (not in this build: the EEPROM dump is compiled in only with K2_EEPROM_READ=1)"
        if cmd == CMD_DEBUG_EEPROM and status == STATUS_BUSY:
            text += " (a protocol scan owns the port; nothing touched the bus)"
        if cmd == CMD_DEBUG_EEPROM and status == STATUS_BAD_ARG:
            text += " (refused before the bus was touched: bus 0/1, word address 1 or 2 bytes, select 0..7, 1..32 bytes inside the array and, for one byte, inside a 256-byte block; cal-clear needs a firmware built with K2_EEPROM_CAL_CLEAR=1, restore one with K2_EEPROM_WRITE=1)"
        if cmd == CMD_EMARKER_PROBE and status == STATUS_BUSY:
            text += (f" (refused, nothing was driven: {RA_PROBE_REFUSALS[payload[0]]})" if payload and 0 < payload[0] < len(RA_PROBE_REFUSALS)
                     else " (the K2 is not passive: a protocol scan is running, or the port is not idle)")
        if cmd == CMD_EMARKER_PROBE and status == STATUS_BAD_ARG and payload and 0 < payload[0] < len(RA_PROBE_ARG_ERRORS):
            text += f" ({RA_PROBE_ARG_ERRORS[payload[0]]})"
        if cmd == CMD_PD_ATTACH and payload and payload[0] >= len(PD_ERRS):
            text += f" (reason {payload[0]})"
        if cmd in (CMD_PD_REQUEST, CMD_PD_RESET, CMD_PD_RELEASE, CMD_PD_ATTACH) and payload and payload[0] < len(PD_ERRS) and payload[0]:
            if payload[0] != PD_ERR_BUSY:
                text += f" ({PD_ERRS[payload[0]]})"
            elif cmd in (CMD_PD_REQUEST, CMD_PD_ATTACH) and len(payload) > 1 and 0 < payload[1] < len(BUSY_WHYS):
                text += f" ({BUSY_WHYS[payload[1]]})"
        if cmd == CMD_EM_LIB and status == STATUS_BUSY:
            text += " (a protocol scan or an FC release owns the link: the library waits for it)"
        if cmd == CMD_STORE and status == STATUS_BUSY:
            text += " (a protocol scan or an FC release owns the link: the flash store waits for it)"
        if cmd == CMD_TWIN and status == STATUS_BUSY:
            text += " (a twin run, a protocol scan or an FC release owns the link: the library waits for it; `twin status`, `twin cancel`)"
        if cmd in (CMD_CARDS, CMD_PD_SPEC, CMD_BATTERY, CMD_LOOP_PROBE, CMD_TRANS_CAP) and status == STATUS_BUSY:
            text += " (a PD timing run owns the link: the flash store waits for it, retry after the run)"
        if cmd == CMD_SETTINGS and status == STATUS_NEED_CONFIRM:
            text = (f"command {cmd} failed: refused: that USB mode drops the function this session talks over "
                    "(after the replug this host cannot reach the K2): add --confirm")
        if cmd == CMD_SETTINGS and status == STATUS_BUSY:
            text += " (a protocol scan or a tool owns the ports, or flash refused the write)"
        if cmd == CMD_ACTION and status == STATUS_BUSY:
            text += (" (a protocol scan or an FC release owns the ports, a negotiation or the charger read is in flight, or `pd detach` holds the port: the action did not"
                     " run; the K2 log names which)")
        if cmd == CMD_IDENTIFY_DEVICE and payload and payload[0] == PD_ERR_INLINE:
            # the inline Identify refusal (BadArg + pd::Err::Inline), not "busy": a live sink is
            # attached, the K2 transmits nothing, the Sink tab shows the sniffed identity
            text = f"command {cmd} failed: refused: inline - the Sink tab shows the sniffed identity"
        if cmd == CMD_PD_HANDBACK and payload and payload[0] < len(HANDBACK_VERDICTS):
            text += f" ({HANDBACK_VERDICTS[payload[0]]})"
        if cmd == CMD_OPPO_PROBE and status == STATUS_UNKNOWN_CMD:
            text += " (not in this build: the OPPO probe is compiled in only with K2_OPPO_PROBE=1)"
        if cmd == CMD_OPPO_PROBE and len(payload) == 1 and payload[0] < len(OPPO_REFUSALS):
            text += f" ({OPPO_REFUSALS[payload[0]]})"   # the start refusal (pd::oppo::Refusal)
        elif cmd == CMD_OPPO_PROBE and len(payload) >= 2 and payload[1] != 0 and payload[1] < len(OPPO_REFUSALS):
            text += f" ({OPPO_REFUSALS[payload[1]]}{': nothing advertised serves that point' if payload[1] == 7 else ''})"
        elif cmd == CMD_OPPO_PROBE and len(payload) >= 1 and payload[0] < len(PD_ERRS) and payload[0] != 0:
            text += f" ({PD_ERRS[payload[0]]})"
        if cmd == CMD_PD_LIMIT and status == STATUS_UNKNOWN_CMD:
            text += " (not in this build: the PD limiter is compiled in only with K2_PDLIMIT=1)"
        if cmd == CMD_PD_LIMIT and len(payload) == 1 and payload[0] < len(LIM_REFUSALS):
            text += f" ({LIM_REFUSALS[payload[0]]})"   # the arm refusal (pd::LimRefusal)
        if cmd == CMD_APPLE_READ and payload and payload[0] < len(APPLE_REFUSALS):
            text += f" ({APPLE_REFUSALS[payload[0]]})"   # the arm refusal reason (pd::AppleRefusal)
        if cmd == CMD_LAB and status == STATUS_BUSY and payload and payload[0] == SNIFF_REFUSED_NO_RAM:
            text = f"command {cmd} failed: refused: no RAM: shared buffer in use (a held capture or the net function)"
        elif cmd == CMD_LAB and status == STATUS_BUSY and payload and payload[0] == SNIFF_REFUSED_PORTS:
            text += " (a trigger, scan or test owns D+/D-)"
        elif cmd == CMD_LAB and status == STATUS_BUSY and payload and payload[0] == SNIFF_REFUSED_SVOOC:
            text += " (the SuperVOOC trigger drives D-: `fc svooc-stop` or wait for it to end)"
        if cmd == CMD_SCREENSHOT and status == STATUS_BUSY and payload and payload[0] == SHOT_REFUSED_TIMING:
            text = (f"command {cmd} failed: refused: a PD timing run is on the wire (protocol scan, PD Spec, PD Stress, twin, "
                    "loop probe): screenshot after the run, read `state` meanwhile")
        if cmd == CMD_QRTEST and status == STATUS_BAD_ARG and payload:
            text += f" ({payload.decode('ascii', errors='replace')})"   # the show op's reason (range / box fit)
        super().__init__(text)


class RemoteTimeout(RuntimeError):
    pass


class BootloaderDetected(RuntimeError):
    pass


class Response:
    def __init__(self, cmd, seq, status, payload):
        self.cmd, self.seq, self.status, self.payload = cmd, seq, status, payload


def pack_request(cmd, seq, payload=b""):
    if len(payload) > MAX_REQ_PAYLOAD:
        raise ValueError(f"payload {len(payload)} > {MAX_REQ_PAYLOAD}")
    head = REQ_MAGIC + bytes([cmd & 0xFF, seq & 0xFF, len(payload)])
    return (head + bytes(payload)).ljust(FRAME_SIZE, b"\x00")


def is_response(raw):
    return len(raw) == FRAME_SIZE and raw[:2] == RSP_MAGIC


def is_bootloader_frame(raw):
    return len(raw) >= 2 and raw[:2] == b"\xFF\x55"


def is_event(raw):
    """A change event the K2 pushes while EVENTS is armed: A8 4B kind seq 00 len payload (k2/core/change_events.hpp)."""
    return len(raw) == FRAME_SIZE and raw[:2] == b"\xA8\x4B"


def change_bits(mask):
    return {n: bool(mask >> i & 1) for i, n in enumerate(CHANGE_BITS)}


def decode_event(raw):
    if not is_event(raw):
        raise FrameError("not a change event")
    n = raw[5]
    if n > FRAME_SIZE - RSP_HEADER:
        raise FrameError(f"event length {n} exceeds frame")
    mask = raw[RSP_HEADER] if n else 0
    return {"kind": raw[2], "seq": raw[3], "mask": mask, "bits": change_bits(mask)}


def decode_events_reply(p):
    _need(p, 4, "events")
    return {"on": bool(p[0]), "seq": p[1], "was_on": bool(p[2]), "supported": [n for n, v in change_bits(p[3]).items() if v]}


class ChangeTracker:
    """Sequence bookkeeping of the change events (mirrors K2Remote.onChange in tools/web/k2proto.js): an event whose seq is
    not the next one, or a keepalive that finds the events ended (timeout, K2 reboot) or a newer seq, comes out lost
    (every bit set: re-read everything)."""

    def __init__(self):
        self.seq = None

    def _out(self, mask, seq, lost):
        if not lost and self.seq is not None and seq != (self.seq + 1) & 255:
            lost = True
        if self.seq is None or not lost or (seq - self.seq) & 255 < 128:
            self.seq = seq
        mask = 0xFF if lost else mask
        return {"seq": seq, "lost": lost, "mask": mask, "bits": change_bits(mask)}

    def event(self, ev):
        return self._out(ev["mask"], ev["seq"], False)

    def armed(self, r):
        """The EVENTS arm reply; the lost event it implies, or None."""
        if self.seq is None:
            self.seq = r["seq"]
            return None
        if not r["was_on"]:
            self.seq = r["seq"]
            return self._out(0xFF, r["seq"], True)
        if 0 < (r["seq"] - self.seq) & 255 < 128:
            return self._out(0xFF, r["seq"], True)
        return None


def parse_response(raw):
    if len(raw) != FRAME_SIZE:
        raise FrameError(f"frame length {len(raw)} != {FRAME_SIZE}")
    if raw[:2] != RSP_MAGIC:
        raise FrameError("not a remote response (bad magic)")
    n = raw[5]
    if n > FRAME_SIZE - RSP_HEADER:
        raise FrameError(f"payload length {n} exceeds frame")
    return Response(raw[2], raw[3], raw[4], bytes(raw[RSP_HEADER:RSP_HEADER + n]))


def open_transport(path=None, wait_sec=0.0):
    """The K2's remote channel: the vendor (WebUSB) bulk pipe when the device exposes it, HID otherwise.
    K2_TRANSPORT=hid|usb forces one (A/B comparison); a hidraw `path` always means HID, a `usb:<bus>:<addr>`
    path always the vendor pipe. Both take the device lock and give it back in close()."""
    if k2_usb.vendor_wanted(path):
        if k2_flasher.classify_enumeration(ENUMERATE()) == "bootloader":   # K2_TRANSPORT=usb forced on a K2 in DFU
            raise BootloaderDetected("the K2 enumerates as the bootloader (DFU): no app frames are sent to it")
        return k2_usb.UsbVendorTransport(path, wait_sec)
    t = LinuxHidTransport(path, wait_sec)
    # the bootloader shares the VID:PID; one app frame leaves it deaf to the flasher until a USB reset
    if k2_flasher.classify_enumeration([getattr(t, "info", None) or {}]) == "bootloader":
        t.close()
        raise BootloaderDetected("the K2 enumerates as the bootloader (DFU): no app frames are sent to it")
    return t


class RemoteLink:
    def __init__(self, transport, timeout_s=1.0):
        self.transport, self.timeout_s, self.seq = transport, timeout_s, 0
        self.tap = None                          # optional callback fed every frame read (debug dumps)

    def _read(self, ms):
        raw = bytes(self.transport.read(ms))
        if raw and self.tap:
            self.tap(raw)
        return raw

    def call(self, cmd, payload=b""):
        self.seq = (self.seq % 255) + 1          # 1..255, never 0, so a stale zero report cannot match
        seq = self.seq
        self.transport.write(pack_request(cmd, seq, payload))
        deadline = time.monotonic() + self.timeout_s
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise RemoteTimeout("no response")
            raw = self._read(max(1, int(left * 1000)))
            if not raw:
                continue
            if is_bootloader_frame(raw):
                raise BootloaderDetected("reply is a bootloader frame")
            if not is_response(raw):
                continue                        # log text
            rsp = parse_response(raw)
            if rsp.seq != seq or rsp.cmd != cmd:
                continue                        # stale answer to an earlier request
            if rsp.status != STATUS_OK:
                raise RemoteError(rsp.status, cmd, rsp.payload)
            return rsp

    def read_stream(self, seq, timeout_s=2.0, cmd=None, what="screenshot"):
        """Next stream frame (default: screenshot) carrying `seq`; log text and other frames are skipped."""
        cmd = CMD_SCREEN_DATA if cmd is None else cmd
        deadline = time.monotonic() + timeout_s
        while True:
            left = deadline - time.monotonic()
            if left <= 0:
                raise RemoteTimeout(f"{what} stream stalled")
            raw = self._read(max(1, int(left * 1000)))
            if not raw:
                continue
            if is_bootloader_frame(raw):
                raise BootloaderDetected("reply is a bootloader frame")
            if not is_response(raw):
                continue
            rsp = parse_response(raw)
            if rsp.cmd == cmd and rsp.seq == seq:
                return rsp


def _cstr(b):
    return b.split(b"\x00", 1)[0].decode("utf-8", errors="replace")


def _name(table, key):
    return table.get(key, str(key))


def _need(payload, n, what):
    if len(payload) < n:
        raise FrameError(f"{what} payload too short ({len(payload)} < {n})")


def decode_ping(p):
    _need(p, 29, "ping")
    return {"proto": p[0], "uptime_ms": int.from_bytes(p[1:5], "little"),
            "git": _cstr(p[5:29]), "version": _cstr(p[29:])}


def decode_ping_hw(p):
    _need(p, 4, "hardware info")
    accel_id, monitor_chip, minor_raw, flags = p[:4]
    accelerometer = {0: "none", 0x11: "SC7A20", 0x33: "LIS2DH12"}.get(accel_id, f"0x{accel_id:02X}")
    monitor = CHIPS.get(monitor_chip, f"0x{monitor_chip:02X}")
    digit = {1: "8", 2: "6", 3: "7"}.get(monitor_chip, "?")
    minor = f"{minor_raw:02d}" if flags & 1 else "--"
    out = {"hw": ("Q" if accel_id == 0x11 else "N") + digit + "." + minor,
           "accel": accelerometer, "monitor": monitor, "minor": minor}
    if len(p) >= 8:   # the K2's serial number, the same as its USB one; older firmware stops after 4 bytes
        out["serial"] = f"{int.from_bytes(p[4:8], 'little'):08X}"
    return out


def direction_of(current_ma):
    """The firmware zeroes |I| < 10 mA, so the sign is the whole answer. Positive current = power flowing bottom port -> top port ("up")."""
    return "up" if current_ma > 0 else "down" if current_ma < 0 else "idle"


RESET_FLAG_BITS = ((31, "LPWR"), (30, "WWDG"), (29, "IWDG"), (28, "SW"), (27, "POR"), (26, "PIN"))


def reset_cause_name(flags):
    """The one cause to report from CRM CTRLSTS bits 26..31; same priority as k2::sysreset::cause
    (PIN follows the NRST line on every reset, so the more specific flags win)."""
    return next((name for bit, name in RESET_FLAG_BITS if flags >> bit & 1), "none")


def decode_state(p):
    _need(p, 24, "state")
    i32 = lambda o: int.from_bytes(p[o:o + 4], "little", signed=True)
    st = {"page": p[0], "page_name": page_name(p[0]),
          "active_cc": p[1], "spec_rev": _name(SPEC_REVS, p[2]), "num_pdos": p[3],
          "pd_valid": bool(p[4]), "chip": _name(CHIPS, p[5]), "pm_online": bool(p[6]),
          "log_on": bool(p[7]), "vbus_mv": i32(8), "current_ma": i32(12),
          "power_mw": i32(16), "energy_mwh": i32(20),
          "direction": direction_of(i32(12))}
    if len(p) >= 40:                              # MCU die temperature, added after the NTC fields
        st.update({"mcu_temp_c": int.from_bytes(p[38:40], "little", signed=True) / 10,
                   "mcu_valid": bool(p[37] & 8)})
    if len(p) >= 38:                              # analog front end, absent on older firmware
        u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
        flags = p[37]
        st.update({"dp_mv": u16(24), "dm_mv": u16(26), "cc1_mv": u16(28), "cc2_mv": u16(30),
                   "aux_mv": u16(32),
                   "temp_c": int.from_bytes(p[34:36], "little", signed=True) / 10,
                   "fc": _name(dict(enumerate(FC_NAMES)), p[36]),
                   "adc_valid": bool(flags & 1), "temp_valid": bool(flags & 2),
                   "temp_calibrated": bool(flags & 4),
                   # the "K2 is hot" warning, and whether its input is `debug mcu-temp`'s (older firmware: both 0)
                   "mcu_hot": bool(flags & 16), "mcu_temp_injected": bool(flags & 32),
                   # the current warnings: above 6 A for 2 minutes, above 10 A for 5 s (older firmware: both 0)
                   "over_6a": bool(flags & 64), "over_10a": bool(flags & 128)})
    if len(p) >= 49:                              # link state: charger / cable data live or last seen
        lf = p[40]
        st.update({"stale": bool(lf & 1), "waiting": bool(lf & 2), "inline": bool(lf & 4),
                   "age_s": int.from_bytes(p[41:45], "little"),
                   "cable_scanned": bool(lf & 16), "cable_stale": bool(lf & 8),
                   "cable_age_s": int.from_bytes(p[45:49], "little"),
                   "crossed": bool(lf & 32), "flip_hint": bool(lf & 64),   # kLinkCrossed / kLinkFlipHint: flip one cable
                   "no_pd": bool(lf & 128)})   # kLinkNoPd: the settled "no PD this attach" verdict (Row C)
    if len(p) >= 53:                              # why this boot happened (CTRLSTS flags, cleared after capture)
        flags = int.from_bytes(p[49:53], "little")
        st.update({"reset_flags": flags, "reset_cause": reset_cause_name(flags)})
    if len(p) >= 54:                              # what latched the inline state (pd::InlineCause), after the reset flags
        st["inline_cause"] = INLINE_CAUSES[p[53]] if p[53] < len(INLINE_CAUSES) else str(p[53])
    if len(p) >= 57:                              # the charger survey ("Reading charger n/m"), after the inline cause
        st["survey"] = {"running": bool(p[54] & 1), "due": bool(p[54] & 2), "resolved": p[55], "planned": p[56]}
        st["cable_kept_3a"] = bool(p[54] & 0x04)  # asked as a 5 A cable, the charger kept 3 A on this attach
        st["pd_detached"] = bool(p[54] & 0x80)    # detached by `pd detach`; this byte because the link flags are full
    return st


# GET_STATE part 1 (the session block): the enums follow include/k2/ui/ui_types.hpp, fc_proto.hpp, home.hpp and conn.hpp.
SESSION_PROTO_KINDS = ["none", "pd-fixed", "pd-epr", "pps", "avs", "qc2", "qc3", "fcp", "scp", "ufcs", "svooc",
                       "typec", "dcp", "unknown", "detecting"]
SESSION_BUSY = ["none", "test-running", "fc-release", "qc-trigger", "pd-hold", "epr", "pd-request", "em-scan", "identify", "twin-run", "pd-stress", "loop-probe", "pd-spec"]
SESSION_TOPOLOGY = ["unknown", "no-source", "cable-single-cc", "direct-receptacle"]
SESSION_WAIT_KIND = ["unknown", "no-source", "charger-waiting", "dual-role-port"]
SESSION_PD_NONE_WHY = ["none", "sink-silent-source-offered", "source-never-offered"]
SESSION_TABS = ["source", "cable", "sink"]
SESSION_HOME_WINDOWS = ["10s", "60s", "10m"]
SESSION_FLAGS = ["hold_card", "rotation_notice", "em_scanning", "em_listening", "em_quiet", "id_no_device", "ring_view"]
SESSION_LEN = 31          # a build before the PC-link byte
SESSION_PC_LEN = 32      # + pc_link(1)
SESSION_RING_LEN = 33    # + ring_target(1)
PC_LINKS = ["none", "power", "host", "shell"]   # k2::pclink::State
RING_PAGES = ["home", "numbers", "graph", "link", "tools", "log", "k2"]   # ring::Pos (the wire numbers, not the walk order)
MENU_NAMES = PAGES[ROTATION_PAGES:]                       # Menu order: the stack holds Menu indices


def decode_session(p):
    """GET_STATE [1]: energy / protocol / busy / topology / navigation (src/core/remote_proto.cpp encode_session)."""
    _need(p, SESSION_LEN, "state session")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    stack = []
    for m in p[23:23 + min(p[22], 3)]:
        stack.append(MENU_NAMES[m] if m < len(MENU_NAMES) else str(m))
    sub = p[26]
    ui = {"stack": stack, "tab": SESSION_TABS[sub & 3] if (sub & 3) < 3 else None,
          "popup": bool(sub & 4), "details": bool(sub & 8),
          "sel": None if p[27] == 0xFF else p[27], "count": p[28]}
    # The tab only means something on Connection; everywhere else it is zero and would read as "source".
    if not stack or stack[-1] != "connection":
        ui["tab"] = None
    return {"mah": int.from_bytes(p[0:4], "little", signed=True), "elapsed_s": int.from_bytes(p[4:8], "little"),
            "proto": {"kind": _name(dict(enumerate(SESSION_PROTO_KINDS)), p[8]), "limit_ma": u16(9),
                      "max_mv": u16(11)},
            "typec_ma": u16(13), "busy": _name(dict(enumerate(SESSION_BUSY)), p[15]), "fc_release": bool(p[16]),
            "topology": _name(dict(enumerate(SESSION_TOPOLOGY)), p[17]),
            "wait_kind": _name(dict(enumerate(SESSION_WAIT_KIND)), p[18]),
            "pd_none_why": _name(dict(enumerate(SESSION_PD_NONE_WHY)), p[19]),
            "open_cc_mv": None if u16(20) == 0xFFFF else u16(20),
            "ui": ui, "home_window": _name(dict(enumerate(SESSION_HOME_WINDOWS)), p[29]),
            "flags": {name: bool(p[30] >> i & 1) for i, name in enumerate(SESSION_FLAGS)},
            "pc_link": _name(dict(enumerate(PC_LINKS)), p[31]) if len(p) >= SESSION_PC_LEN else "none",
            # the page the ring overlay names (plus / minus in the ring view); None: no overlay. `page` is the one still shown.
            "ring_target": _name(dict(enumerate(RING_PAGES, 1)), p[32]) if len(p) >= SESSION_RING_LEN and p[32] else None}


DIAG_LEN = 26        # a build before the HID-cable loop guard
DIAG_LOOP_LEN = 29   # + loop(1) loop_events(2)
DIAG_FUSB_LEN = 47   # + the FUSB302 error counts, the VCONN trips and the FUSB bus errors
DIAG_I2C_SPEED_LEN = 48   # + the FUSB bus timing
DIAG_I2C_NACK_FAIL_LEN = 50   # + NACKs whose one retry failed too
DIAG_I2C_INA_LEN = 52         # + Bus::Ina NACKs
I2C_SPEEDS = ["unchecked", "fast", "slow"]   # k2::i2c::FusbSpeed
VCONN_FAULTS = ["none", "overcurrent", "overtemp"]   # pd::VconnFault
LOOP_REASONS = {0: "none", 1: "certain", 2: "suspected"}   # k2::loopguard::Reason


def decode_diag(p):
    """GET_STATE [2]: the Diag page counters (src/core/remote_proto.cpp encode_diag). poll_gap_max_ms is the longest
    main-loop gap since the last [USB] heartbeat line, as the page shows it. "loop" is the HID-cable loop 5 V lock
    (k2/core/loop_guard.hpp), absent on a build before it."""
    _need(p, DIAG_LEN, "state diag")
    if len(p) > DIAG_LEN:
        _need(p, DIAG_LOOP_LEN, "state diag loop block")
    u32 = lambda o: int.from_bytes(p[o:o + 4], "little")
    out = {"fusb_id": p[0], "pd_rx": u32(1), "usb_resets": u32(5), "usb_isrs": u32(9), "log_sent": u32(13),
           "log_dropped": u32(17), "poll_gap_max_ms": u32(21), "usb_configured": bool(p[25])}
    if len(p) >= DIAG_LOOP_LEN:
        why = p[26] & 3
        out["loop"] = {"locked": why != 0, "reason": LOOP_REASONS.get(why, f"reason {why}"), "host": bool(p[26] & 8),
                       "events": int.from_bytes(p[27:29], "little")}   # bit 2 reserved
    if len(p) > DIAG_LOOP_LEN:
        _need(p, DIAG_FUSB_LEN, "state diag FUSB302 block")
        u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
        fault = lambda b: VCONN_FAULTS[b] if b < len(VCONN_FAULTS) else str(b)
        out["pd_errors"] = {"collisions": u16(29), "alerts": u16(31), "rx_full": u16(33), "retry_fail": u16(35),
                            "tx_timeout": u16(37), "vconn_ocp": p[39], "vconn_ovrtemp": p[40]}
        out["vconn_fault"] = fault(p[41])        # the last VCONN trip (cleared when a VCONN cable read starts)
        out["cable_read_fault"] = fault(p[42])   # why the last cable read was cut, "none" when it was not
        out["i2c"] = {"nacks": u16(43), "stretch_timeouts": u16(45)}   # the FUSB302 bus
        if len(p) >= DIAG_I2C_SPEED_LEN:
            out["i2c"]["speed"] = I2C_SPEEDS[p[47]] if p[47] < len(I2C_SPEEDS) else str(p[47])   # slow = the boot check failed
        if len(p) >= DIAG_I2C_NACK_FAIL_LEN:
            out["i2c"]["nack_fail"] = u16(48)   # an address/register NAK that the one retry did not save
        if len(p) >= DIAG_I2C_INA_LEN:
            out["i2c_ina"] = {"nacks": u16(50)}   # the INA/accelerometer/EEPROM bus
    return out


KEYS_LEN = 57
KEYS_BUTTONS = ("back", "minus", "ok", "plus")
KEY_CHARS = 7


def decode_keys(p):
    """GET_STATE [3]: what the four buttons do on the page on screen (src/core/remote_proto.cpp encode_keys). Per button the
    short- and long-press word (ASCII, NUL padded, empty = nothing) and `dim` (shown but unavailable). `hidden` = the
    page covers the strip (the QR code), so none of the four is drawn. The words are the page's labels, not the drawn
    text: a narrow slot drops the long word."""
    _need(p, KEYS_LEN, "state keys")
    word = lambda o: bytes(p[o:o + KEY_CHARS]).split(b"\0", 1)[0].decode("ascii", "replace")
    out = {name: {"short": word(1 + 14 * i), "long": word(8 + 14 * i), "dim": bool(p[0] >> i & 1)}
           for i, name in enumerate(KEYS_BUTTONS)}
    out["hidden"] = bool(p[0] >> 4 & 1)
    return out

CALIBRATION_STATES = ("absent", "ok", "corrupt")


def decode_calibration(p):
    """GET_STATE [4]: the settings EEPROM trim status and the three signed values read at boot."""
    _need(p, 13, "state calibration")
    if p[0] >= len(CALIBRATION_STATES):
        raise FrameError(f"unknown calibration status {p[0]}")
    i32 = lambda o: int.from_bytes(p[o:o + 4], "little", signed=True)
    return {"status": CALIBRATION_STATES[p[0]], "voltage_gain": i32(1),
            "current_zero": i32(5), "current_gain": i32(9)}

STOP_ACTIVE = ((1, "test"), (2, "fc"), (4, "pd"), (8, "spoof"))   # k2/core/stop.hpp: what the stop found active


def decode_stop(p):
    """STOP reply: [active mask, vbus_mv i32 LE (-1 = monitor not ready), fc_release_busy]."""
    _need(p, 6, "stop")
    return {"active": [name for bit, name in STOP_ACTIVE if p[0] & bit], "active_mask": p[0],
            "vbus_mv": int.from_bytes(p[1:5], "little", signed=True), "fc_release_busy": bool(p[5])}


def cmd_stop(link, a):
    """Undo everything a host left holding the output: one call, no confirm (every step moves toward 5 V / idle)."""
    return decode_stop(link.call(CMD_STOP).payload)


# The host dead-man lease (k2/core/lease.hpp). A command that can leave the output above 5 V under host control (pd request /
# attach above 5 V, fc trigger above 5 V, fc scan) arms it; every later request refreshes it; when the host goes quiet for the
# lease (default 30 s) or the USB link drops, the K2 runs the `stop` path itself. `--lease N` sets the length for that command
# (on the wire: a separate lease-set request [1, N u16 LE] sent just before the command, applied only if the command arms
# within 5 s; N = 0 means the firmware default); `--hold` keeps this tool pinging until Ctrl-C, then sends `stop`.
LEASE_MAX_S = 600
LEASE_ENDED = ("none", "expired", "host gone", "released", "settled", "test running")


# CDC_STREAM (Cmd::CdcStream): the stream flows on the CDC port, so open the port (DTR) before the start; a stop prints the
# `stream stats` / `trace stats` lines on the port, as the shell's `stream off` did.
CDC_STATUS, CDC_START, CDC_STOP, CDC_LOG = 0, 1, 2, 3
CDC_KINDS = {"log": 1, "trace": 2, "power": 4, "run": 8, "all": 15}
CDC_ERRS = ["", "the CDC port is not open (open it first: the stream flows there)", "already streaming (stream off first)",
            "no stream running"]
STREAM_USAGE = "usage: stream on [log|trace|power[=1..100 Hz]|run|all] [old] | stream off"


def parse_stream_kinds(words):
    """The shell's `stream on` words -> (mask, hz, history); ValueError(STREAM_USAGE) on a bad list. `all power=50` is fine
    (every kind, power at 50 Hz); naming one kind twice is a typo."""
    mask = named = hz = 0
    history = False
    for t in words:
        t = t.lower()
        if t == "old":
            if history:
                raise ValueError(STREAM_USAGE)
            history = True
            continue
        bit = CDC_KINDS.get(t, 0)
        if not bit:
            v = t[6:]
            if t.startswith("power=") and v.isdigit() and len(v) <= 6 and 1 <= int(v) <= 100:
                if hz:
                    raise ValueError(STREAM_USAGE)
                hz, mask = int(v), mask | 4
                continue
            raise ValueError(STREAM_USAGE)
        if named & bit:
            raise ValueError(STREAM_USAGE)
        named |= bit
        mask |= bit
    return mask or 15, hz, history


def cdc_payload(op, mask=0, hz=0, history=False, on=False):
    if op == CDC_START:
        return bytes([CDC_START, mask]) + hz.to_bytes(2, "little") + bytes([1 if history else 0])
    if op == CDC_LOG:
        return bytes([CDC_LOG, 1 if on else 0])
    return bytes([op])


def decode_cdc_stream(p):
    """CDC_STREAM reply: [err, running mask, log_on, session]."""
    _need(p, 4, "cdc-stream")
    return {"err": CDC_ERRS[p[0]] if p[0] < len(CDC_ERRS) else str(p[0]), "mask": p[1], "log_on": bool(p[2]),
            "session": bool(p[3])}


def cdc_stream(link, op, **kw):
    return decode_cdc_stream(link.call(CMD_CDC_STREAM, cdc_payload(op, **kw)).payload)


def cdc_stream_once(op, path=None, timeout=2.0, **kw):
    """One CDC_STREAM request on its own link (the stream tools hold the CDC port, not the HID one)."""
    link = RemoteLink(open_transport(path), timeout)
    try:
        return cdc_stream(link, op, **kw)
    finally:
        link.transport.close()


def decode_lease(p):
    """LEASE reply: [armed, left_s u16 LE, length_s u16 LE, ended]."""
    _need(p, 6, "lease")
    return {"armed": bool(p[0]), "left_s": int.from_bytes(p[1:3], "little"), "length_s": int.from_bytes(p[3:5], "little"),
            "ended": LEASE_ENDED[p[5]] if p[5] < len(LEASE_ENDED) else str(p[5])}


def _lease_secs(text):
    try:
        n = int(text)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a number of seconds: {text!r}") from None
    if not 0 <= n <= LEASE_MAX_S:
        raise argparse.ArgumentTypeError(f"{n} is outside 0..{LEASE_MAX_S} (0 = the firmware default, 30 s)")
    return n


def cmd_lease(link, a):
    """Read the lease (no argument) or set its length in seconds (0 = the default)."""
    secs = getattr(a, "seconds", None)
    payload = b"\x00" if secs is None else bytes([1]) + secs.to_bytes(2, "little")
    return decode_lease(link.call(CMD_LEASE, payload).payload)


def lease_line(info):
    return (f"lease armed: {info['length_s']} s ({info['left_s']} s left); the K2 stops the output (same as `stop`) if no "
            f"request reaches it for that long or the USB link drops. Refresh: any command, or `k2_remote lease`; "
            f"end: `stop`, `pd release`, or --hold with Ctrl-C")


def _lease_status(link):
    """The lease after an arming command; None on a firmware without the lease command (it answers an error)."""
    try:
        return decode_lease(link.call(CMD_LEASE, b"\x00").payload)
    except RemoteError:
        return None


def hold_lease(link, info, sleep=time.sleep, out=print):
    """--hold: ping (a lease status read) until Ctrl-C, then `stop`. Returns the stop result, or None when the lease
    ended by itself (a stop then could cancel a charger test that took the ports)."""
    if info is None or not info["armed"]:
        out("nothing to hold: the command did not arm a lease (it left the output at 5 V or was refused)")
        return None
    interval = max(1.0, min(10.0, info["length_s"] / 3))
    out(f"holding the lease: a request every {interval:g} s; Ctrl-C sends stop")
    try:
        while True:
            sleep(interval)
            st = decode_lease(link.call(CMD_LEASE, b"\x00").payload)
            if not st["armed"]:
                out(f"lease ended: {st['ended']}; no stop sent")
                return None
    except KeyboardInterrupt:
        pass
    r = cmd_stop(link, None)
    out(render("stop", r))
    return r


def run_command(link, a, sleep=time.sleep, out=print, show=None):
    """Runs one parsed command. The commands that can arm the lease (they carry --lease / --hold) get the length set
    first, and the lease read back after: one `out` line, and a "lease" key in the result, when it armed. `show` prints
    the result before the lease line and the hold; `out` carries the human lines (stderr with --json)."""
    arming = hasattr(a, "hold")
    secs = getattr(a, "lease", None)
    if arming and secs is not None:
        link.call(CMD_LEASE, bytes([1]) + secs.to_bytes(2, "little"))
    result = COMMANDS[a.command](link, a)
    info = _lease_status(link) if arming else None
    if info is not None and info["armed"] and isinstance(result, dict):
        result = {**result, "lease": info}
    if show is not None and result is not None:
        show(result)
    if info is not None and info["armed"]:
        out(lease_line(info))
    if arming and a.hold:
        hold_lease(link, info, sleep, out)
    return result


def decode_adc_raw(p):
    _need(p, 35, "adc-raw")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    return {"ok": bool(p[0]),
            "channels": {ch: u16(1 + 2 * i) for i, ch in enumerate(ADC_CHANNELS)},
            "scan": {name: u16(21 + 2 * i) for i, name in enumerate(ADC_SCAN)}}


def decode_ripple_info(p):
    _need(p, 13, "ripple")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    return {"code": p[0], "period_ns": int.from_bytes(p[1:5], "little"), "count": u16(5),
            "min": u16(7), "max": u16(9), "mean": u16(11)}


PDP_SOURCES = {0: "none", 1: "sce", 2: "derived"}


def decode_pdo(p):
    """GET_PDOS: the 4-byte head, the PDO record (15 bytes) when index < num_pdos, then (1.4 on) the 5-byte tail: the Max PDP the PD Spec
    caps rules use (W), its source (Source_Capabilities_Extended or derived from the largest SPR fixed PDO), the SCEDB EPR PDP and the
    raw Source_Capabilities header. Lengths 4 / 19 without the tail (older firmware: the tail keys are None), 9 / 24 with it."""
    _need(p, 4, "pdo")
    head = {"valid": bool(p[0]), "spec_rev": _name(SPEC_REVS, p[1]), "num_pdos": p[2], "index": p[3],
            "pdp_w": None, "pdp_src": None, "epr_pdp_w": None, "raw_header": None}
    has_pdo = p[3] < p[2] and len(p) >= 19
    t = 19 if has_pdo else 4
    if len(p) >= t + 5:
        head.update({"pdp_w": p[t], "pdp_src": _name(PDP_SOURCES, p[t + 1]), "epr_pdp_w": p[t + 2],
                     "raw_header": int.from_bytes(p[t + 3:t + 5], "little")})
    if not has_pdo:
        return head, None
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    pdo = {"type": _name(PDO_TYPES, p[4]), "raw": int.from_bytes(p[5:9], "little"),
           "min_mv": u16(9), "max_mv": u16(11), "max_ma": u16(13),
           "max_mw": int.from_bytes(p[15:19], "little")}
    return head, pdo


LATENCY = ["n/a", "<10 ns (~1 m)", "10-20 ns (~2 m)", "20-30 ns (~3 m)", "30-40 ns (~4 m)",
           "40-50 ns (~5 m)", "50-60 ns (~6 m)", "60-70 ns (~7 m)", ">70 ns"]
TERMINATION = ["Passive (VCONN not required)", "Passive (VCONN required)",
               "Active (1 end powered)", "Active (both ends powered)"]


ANSWERED_ORIENTATION = {1: "A", 2: "B"}
ANSWERED_ORIENTATION_TEXT = {"A": "A (CC1 BMC, CC2 VCONN)", "B": "B (CC2 BMC, CC1 VCONN)"}


def decode_answered(b):
    """The answered tail of part 2 and of the learn summary: [orientation (1 A, 2 B), PD header revision (1 PD 2.0,
    2 PD 3.x), SVDM (1, 2), attempt (1-based within the orientation)]. Fewer than 4 bytes (older firmware) or no
    orientation (nothing answered) gives every field None."""
    if b is None or len(b) < 4 or b[0] not in ANSWERED_ORIENTATION:
        return {"orientation": None, "header_rev": None, "svdm": None, "attempt": None}
    return {"orientation": ANSWERED_ORIENTATION[b[0]], "header_rev": {1: "PD 2.0", 2: "PD 3.x"}.get(b[1]),
            "svdm": {1: "1.0", 2: "2.0"}.get(b[2]), "attempt": b[3] or None}


READ_MODES = {0: "none", 1: "alone", 2: "attached"}


def decode_read(b):
    """The read tail of part 2 and of the learn summary: [read mode (0 none, 1 cable alone, 2 source attached with the
    K2's Rd kept), query variants the chip acknowledged]. Fewer than 2 bytes (older firmware) gives every field None;
    `attached` is None as well when no read ran (mode 0)."""
    if b is None or len(b) < 2:
        return {"read_mode": None, "attached": None, "acks": None}
    m = b[0]
    return {"read_mode": READ_MODES.get(m, str(m)), "attached": (m == 2) if m in (1, 2) else None, "acks": b[1]}


def read_line(r):
    """`read: source attached (Rd kept), 1 variant(s) acknowledged, acked, no answer`, or "" when not known."""
    if r.get("attached") is None:
        return ""
    s = "read: source attached (Rd kept)" if r["attached"] else "read: cable alone"
    if r["acks"]:
        s += f", {r['acks']} variant(s) acknowledged"
        if r.get("orientation") is None:
            s += ", acked, no answer"
    return s


PULL_DOWNS = {0: "not-probed", 1: "none", 2: "cc1", 3: "cc2", 4: "unclear"}


def decode_pull_down(b):
    """The pull-down verdict (last byte of part 2 and of the learn summary): what the Ra probe made of a chip's
    pull-down after a cable-alone read that found nothing. 0 not probed, 1 none, 2 on CC1, 3 on CC2, 4 unclear.
    Fewer than 1 byte (older firmware) gives None; an unknown code is kept as its number."""
    if b is None or len(b) < 1:
        return {"pull_down": None}
    return {"pull_down": PULL_DOWNS.get(b[0], str(b[0]))}


def pull_down_line(r):
    """The sentence for a silent cable: a chip's pull-down seen (the chip is there but did not answer) versus none
    found. "" when not probed, not known or nothing to add."""
    v = r.get("pull_down")
    if v in ("cc1", "cc2"):
        return (f"no answer, but a chip's pull-down is on {v.upper()}: read this cable with the charger attached, "
                "or try its other end")
    if v == "none":
        return "no chip found"
    if v == "unclear":
        return "pull-down unclear: no verdict on whether a chip is present (retry with the cable seated)"
    if v not in (None, "not-probed"):
        return f"pull-down verdict {v} (unknown to this tool)"
    return ""


def answered_line(r):
    """`answered: orientation A (CC1 BMC, CC2 VCONN), PD 3.x header, SVDM 1.0, attempt 2`, or "" when not known."""
    if r.get("orientation") is None:
        return ""
    return (f"answered: orientation {ANSWERED_ORIENTATION_TEXT[r['orientation']]}, {r['header_rev'] or '?'} header, "
            f"SVDM {r['svdm'] or '?'}, attempt {r['attempt'] or '?'}")


def decode_emarker_detail(p2):
    """Part 2: cable VDO detail. Codes are named here, the firmware sends numbers. 10 bytes from older firmware,
    14 with the answered tail, 16 with the read tail, 17 with the pull-down verdict."""
    _need(p2, 10, "emarker detail")
    f = p2[5]
    lat = p2[3]
    return {"sop": {1: "SOP'", 2: "SOP''"}.get(p2[0], "none"), "pd_rev": {1: "2.0", 2: "3.x"}.get(p2[1]),
            "vdo_version": p2[2], "latency_code": lat,
            "latency": LATENCY[lat] if lat < len(LATENCY) else f"code {lat}",
            "termination": TERMINATION[p2[4] & 3],
            "type_c_plug": bool(f & 1), "vconn_required": bool(f & 2), "epr_cable": bool(f & 4),
            "vdo2_valid": bool(f & 8), "usb4": bool(f & 16), "usb_gen2": bool(f & 32),
            "optical": bool(f & 64), "thunderbolt": bool(f & 128),
            "max_temp_c": p2[6], "shutdown_temp_c": p2[7], "u3_power": p2[8], "usb_lanes": p2[9],
            **decode_answered(p2[10:14]), **decode_read(p2[14:16]), **decode_pull_down(p2[16:17])}


U3_POWER_TEXT = [">10mW", "5-10mW", "1-5mW", "0.5-1mW", "0.2-0.5mW", "50-200uW", "<50uW"]
SVID_NAMES = {0x8087: "tbt3", 0xFF01: "dp"}
TBT_SPEED_TEXT = {1: "USB3", 2: "10G", 3: "10/20G"}
DP_CABLE_TEXT = ["passive", "retimer", "redriver", "optical"]


def decode_active_extra(vdo2, v13):
    """Active cable VDO 2 beyond decode_emarker_detail (bit layout of the public Linux typec headers); bits 10:8 are reserved before VDO 1.3."""
    return {"u3_power_text": U3_POWER_TEXT[(vdo2 >> 12) & 7] if (vdo2 >> 12) & 7 < 7 else "?",
            "u3_via_u3s": bool(vdo2 >> 11 & 1), "optical": v13 and bool(vdo2 >> 10 & 1),
            "retimer": v13 and bool(vdo2 >> 9 & 1), "usb2": not vdo2 >> 5 & 1, "usb32": not vdo2 >> 4 & 1,
            "hub_hops": vdo2 >> 6 & 3, "asym": bool(vdo2 >> 1 & 1)}


def decode_tbt_mode(v):
    """Thunderbolt 3 cable Discover Modes VDO (SVID 0x8087)."""
    s = v >> 16 & 7
    return {"tbt_mode": bool(v & 1), "speed": TBT_SPEED_TEXT.get(s, "?"), "rounded": bool(v >> 19 & 1),
            "optical": bool(v >> 21 & 1), "retimer": bool(v >> 22 & 1), "uni_training": bool(v >> 23 & 1),
            "active": bool(v >> 25 & 1)}


def decode_dp_mode(v):
    """DisplayPort capabilities VDO of a cable (SVID 0xFF01); rate "" when not stated."""
    rate = v >> 2 & 15
    return {"rate": {1: "HBR3", 2: "UHBR13.5" if v >> 26 & 1 else "UHBR10", 3: "UHBR20"}.get(rate, ""),
            "cable": DP_CABLE_TEXT[v >> 28 & 3], "pins": "".join(chr(65 + i) for i in range(6) if ((v >> 8) | (v >> 16)) >> i & 1)}


def _svid_entry(svid, answered, mode):
    """One SVID of a plug: its name, its first mode VDO and, for Thunderbolt and DisplayPort, that VDO decoded."""
    e = {"svid": svid, "name": SVID_NAMES.get(svid), "mode_answered": answered, "mode_vdo": mode}
    if answered and svid == 0x8087:
        e["tbt"] = decode_tbt_mode(mode)
    elif answered and svid == 0xFF01:
        e["dp"] = decode_dp_mode(mode)
    return e


def _decode_plug(p, o):
    """svids_ack nsvid mode_ack, nsvid x [svid(2) mode(4)] from offset o: (plug, next offset)."""
    _need(p, o + 3, "cable plug")
    n = p[o + 1]
    _need(p, o + 3 + 6 * n, "cable plug svids")
    svids = []
    for i in range(n):
        b = o + 3 + 6 * i
        svid, mode = int.from_bytes(p[b:b + 2], "little"), int.from_bytes(p[b + 2:b + 6], "little")
        svids.append(_svid_entry(svid, bool(p[o + 2] >> i & 1), mode))
    return {"svids_ack": bool(p[o]), "svids": svids}, o + 3 + 6 * n


def decode_cable_full(p3, p4=None):
    """Parts 3 and 4 of GET_EMARKER: the full read (SVIDs and modes on SOP', identity, SVIDs and modes on SOP''). None when no
    read ran on this cable; parts a firmware does not know are not sent, p4 stays None then."""
    _need(p3, 4, "cable full")
    if not p3[0]:
        return None
    plug1, _ = _decode_plug(p3, 1)
    out = {"sop1": plug1}
    if p4 is not None:
        _need(p4, 2, "cable full SOP''")
        n = p4[1]
        _need(p4, 2 + 4 * n, "cable full SOP'' identity")
        plug2, _ = _decode_plug(p4, 2 + 4 * n)
        out["sop2"] = {"id_ack": bool(p4[0]), "id_vdos": [int.from_bytes(p4[2 + 4 * i:6 + 4 * i], "little") for i in range(n)],
                       **plug2}
    return out


# pd::vauth::End: how the Motorola (0x22B8) / Richtek (0x29CF) question of this attach went, GET_IDENTITY flags bits 4..7
VENDOR_LOGINS = ("not asked", "running", "ok", "rating only, no key in this build", "no answer", "refused", "wrong answer",
                 "link reset", "stopped", "not asked, the K2 runs on this charger", "not asked, it dropped the link on this before")


def decode_identity(p):
    _need(p, 10, "identity")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    n = p[8]
    _need(p, 9 + 2 * n, "identity svids")
    vendor, _, model = p[9 + 2 * n:].partition(b"\x00")
    # `model` is the power a Motorola or OPPO charger named ("068A", "11 V 6.50 A") when it gives no model
    return {"login": _name_of(VENDOR_LOGINS, p[0] >> 4), "valid": bool(p[1]), "epr": bool(p[0] & 1), "epr_partial": bool(p[0] & 2),
            "cuktech": bool(p[0] & 4), "xiaomi": bool(p[0] & 8),
            "vid": u16(2), "pid": u16(4), "bcd": u16(6),
            "svids": [u16(9 + 2 * i) for i in range(n)],
            "vendor": _cstr(vendor), "model": _cstr(model)}


def _name_of(table, i):
    return table[i] if i < len(table) else str(i)


def _status_cable(p):
    """The port's cable of a PD_TRIGGER_STATUS. Newer firmware appends the library id of a saved clone at byte 42."""
    if len(p) < CABLE_TRIGGER_LEN:
        return "none"
    seq = int.from_bytes(p[42:44], "little") if len(p) >= 44 else 0
    return f"saved:{seq}" if p[34] == CABLE_OTHER and seq else cable_name(p[34])


def decode_pd_trigger(p):
    _need(p, 13, "pd trigger status")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    # source_hard_resets (u32, appended after hard_resets), pin (u8) and the direct-plug line trial (line, moves: u8 each)
    # are absent from older firmware: 0 then
    return {"state": _name_of(SINK_STATES, p[0]), "result": _name_of(SINK_RESULTS, p[1]), "held": bool(p[2]),
            "epr": bool(p[3]), "pos": p[4], "mv": u16(5), "ma": u16(7),
            "hard_resets": int.from_bytes(p[9:13], "little"),
            "source_hard_resets": int.from_bytes(p[13:17], "little") if len(p) >= 17 else 0,
            "pin": p[17] if len(p) >= 18 else 0,
            "trial_line": p[18] if len(p) >= 19 else 0,    # CC line our single Rd is trying while the direct-plug schedule is live
            "trial_moves": p[19] if len(p) >= 20 else 0,   # moves of the Rd by the direct-plug fallback this attach
            "auto_hold": bool(p[20]) if len(p) >= 21 else False,   # the hold is the K2's own PDO 1 answer, not a trigger
            # inline: the contract the K2 sniffed between charger and sink (flags bit0 valid, pos, mv, ma); absent before
            "observed": bool(p[21] & 1) if len(p) >= 27 else False,
            "obs_pos": p[22] if len(p) >= 27 else 0, "obs_mv": u16(23) if len(p) >= 27 else 0, "obs_ma": u16(25) if len(p) >= 27 else 0,
            # fusb302::contract() whoever owns it (valid, mv, op_ma); absent before: None
            "contract": ({"mv": u16(28), "ma": u16(30)} if p[27] else None) if len(p) >= 32 else None,
            # the line our Rd is held on after the source cut VBUS and kept its Rp (pattern vbus-cut-rp-stays); absent before: 0
            "cut_line": p[32] if len(p) >= 33 else 0,
            "detached": bool(p[33]) if len(p) >= 34 else False,   # detached by `pd detach` (absent before: False)
            # the e-marker identity the K2 presents (`pd attach --cable`, or a spoof armed on the K2) and whether the charger
            # asked it (SOP') on this attach; absent before: none, not asked
            "cable": _status_cable(p),
            "cable_asked": bool(p[35]) if len(p) >= CABLE_TRIGGER_LEN + 1 else False,
            # result not-offered: the level `pd attach` was asked (mA 0 = any) and the most any offer has at that voltage
            "asked_mv": u16(36) if len(p) >= 42 else 0, "asked_ma": u16(38) if len(p) >= 42 else 0,
            "offered_ma": u16(40) if len(p) >= 42 else 0}


MATCH_VERDICTS = ["no-caps", "no-request", "outside-caps", "wants-higher-v", "current-limited",
                  "mismatch-bit", "sink-unknown", "matches"]
MATCH_ROWS = ["unknown", "selected", "selected-low", "ok", "low", "no", "gone"]
MATCH_FLAGS = [(1, "mismatch-bit"), (2, "wants-higher-v"), (4, "current-limited"), (8, "outside-caps")]


def decode_match(p):
    """PD_MATCH: 21 bytes + one row state per PDO, see remote_proto.hpp."""
    _need(p, 19, "match")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    n = p[5]
    _need(p, 19 + n, "match rows")
    return {"caps_seen": bool(p[0]), "request_seen": bool(p[1]), "sink_ok": bool(p[2]),
            "flags": [name for bit, name in MATCH_FLAGS if p[3] & bit],
            "verdict": _name_of(MATCH_VERDICTS, p[4]), "want_pos": p[6], "want_mv": u16(7), "want_ma": u16(9),
            "need_ma": u16(11), "have_ma": u16(13), "src_max_mv": u16(15), "src_max_w": u16(17),
            "rows": [_name_of(MATCH_ROWS, b) for b in p[19:19 + n]]}


USB_FAMILIES = ["unknown", "low-speed", "full-speed", "usb2", "usb3.2", "usb4", "usb4v2"]
USB_CONF = ["none", "hint", "advertised", "negotiated"]
USB_SOURCES = ["none", "d+/d-", "identity", "cable", "enter_usb", "enter_mode_tbt", "dp_alt", "data_reset"]


def decode_usb_link(p):
    """USB_LINK: 9 bytes + the UI text, see remote_proto.hpp."""
    _need(p, 9, "usb link")
    return {"family": _name_of(USB_FAMILIES, p[0]), "tbt": [None, "TBT3", "TBT4", "TBT5"][p[1]] if p[1] < 4 else p[1],
            "confidence": _name_of(USB_CONF, p[2]), "source": _name_of(USB_SOURCES, p[3]),
            "cable_limited": bool(p[4] & 1), "dp_4lane": bool(p[4] & 2), "billboard": bool(p[4] & 4), "dp": bool(p[4] & 8),
            "mbps": int.from_bytes(p[5:9], "little"), "text": p[9:].decode("ascii", "replace")}


USB_SEEN = ["none", "listed", "nak", "busy", "no reply", "read", "entered"]   # usblink::AltSeen
DP_ROLES = ["no DP role", "sink", "source", "source and sink"]
DP_SIGNALLING = {1: "HBR3", 2: "UHBR10", 3: "UHBR20"}


def decode_tbt_device_mode(v):
    """Thunderbolt 3 device mode VDO (Discover Modes of SVID 0x8087; bit layout of the public Linux typec_tbt.h)."""
    return {"raw": f"0x{v:08X}", "adapter": "TBT3" if v >> 16 & 1 else "legacy", "intel_specific": bool(v >> 26 & 1),
            "vendor_b0": bool(v >> 30 & 1), "vendor_b1": bool(v >> 31 & 1)}


def decode_dp_caps(v):
    """DisplayPort capabilities VDO of a port (typec_dp.h): a plug's two pin fields swap meaning."""
    role, receptacle = v & 3, bool(v >> 6 & 1)
    pins = v >> (8 if (role == 2) == receptacle else 16) & 0x3F if role in (1, 2) else (v >> 8 | v >> 16) & 0x3F
    rate = v >> 2 & 15
    return {"raw": f"0x{v:08X}", "role": DP_ROLES[role], "pins": "".join(chr(65 + i) for i in range(6) if pins >> i & 1),
            "receptacle": receptacle, "signalling": "UHBR13.5" if rate == 2 and v >> 26 & 1 else DP_SIGNALLING.get(rate, "")}


def _bits(v, names):
    return [n for i, n in enumerate(names) if n and v >> i & 1]


def decode_ufp_vdo(v):
    return {"raw": f"0x{v:08X}", "device": _bits(v >> 24 & 15, ["USB2", "billboard", "USB3", "USB4"]),
            "alt_modes": _bits(v >> 3 & 7, ["TBT3", "reconfigure", "non-reconfigure"]), "speed_code": v & 7}


def decode_dfp_vdo(v):
    return {"raw": f"0x{v:08X}", "host": _bits(v >> 24 & 7, ["USB2", "USB3", "USB4"])}


def tbt_cable_gbps(cable, cable_tbt):
    """What the cable allows Thunderbolt 3, mirrored from usblink::tbt_cable_gbps. 0 = not stated."""
    if cable_tbt:
        return {2: 20, 3: 40}.get(cable_tbt >> 16 & 7, 0)
    code = cable >> 2
    return 0 if not cable & 1 or code < 2 else 20 if code == 2 else 40


def decode_usb_detail(p):
    """USB_LINK with request byte 1: see remote_proto.hpp UsbLinkSnapshot."""
    _need(p, 24, "usb link detail")
    tbt_mode, dp_mode, cable_tbt, ufp, dfp = (int.from_bytes(p[4 + 4 * i:8 + 4 * i], "little") for i in range(5))
    cable = p[2]
    return {"tbt_seen": _name_of(USB_SEEN, p[0]), "dp_seen": _name_of(USB_SEEN, p[1]),
            "tbt_listed": bool(p[3] & 1), "dp_listed": bool(p[3] & 2),
            "cable": {"active": bool(cable & 2), "speed_code": cable >> 2} if cable & 1 else None,
            "cable_tbt_gbps": tbt_cable_gbps(cable, cable_tbt),
            "tbt_mode": decode_tbt_device_mode(tbt_mode) if tbt_mode else None,
            "dp_mode": decode_dp_caps(dp_mode) if dp_mode else None,
            "cable_tbt_mode": {"raw": f"0x{cable_tbt:08X}", **decode_tbt_mode(cable_tbt)} if cable_tbt else None,
            "ufp_vdo": decode_ufp_vdo(ufp) if ufp else None, "dfp_vdo": decode_dfp_vdo(dfp) if dfp else None}


def usb_verdict(summary, d):
    """One verdict per link: what the partner declares and how sure, then what the cable allows."""
    out = {}
    seen = d["tbt_seen"]
    if seen != "none":
        cls = {"TBT4": "TB4 class (inferred)", "TBT5": "TB5 class (inferred)"}.get(summary.get("tbt"))
        out["partner_tbt"] = {"listed": "Thunderbolt listed", "nak": "Thunderbolt listed, Discover Modes NAK",
                              "busy": "Thunderbolt listed, Discover Modes BUSY",
                              "no reply": "Thunderbolt listed, no reply to Discover Modes",
                              "read": "Thunderbolt 3, mode read",
                              "entered": f"{cls or 'Thunderbolt 3'}, entered on the wire"}.get(seen, seen)
    seen = d["dp_seen"]
    if seen != "none":
        m = d["dp_mode"]
        what = "DisplayPort" + (f" {m['role']}, pins {m['pins'] or 'none'}" if m and m["role"] != "no DP role" else "")
        out["partner_dp"] = {"listed": "DisplayPort listed", "nak": "DisplayPort listed, Discover Modes NAK",
                             "busy": "DisplayPort listed, Discover Modes BUSY",
                             "no reply": "DisplayPort listed, no reply to Discover Modes",
                             "read": f"{what}, mode read", "entered": "DisplayPort, entered on the wire"}.get(seen, seen)
    if d["tbt_seen"] != "none":
        g = d["cable_tbt_gbps"]
        out["cable_allows"] = (f"Thunderbolt 3 at {g}G" if g else "Thunderbolt speed not stated") if d["cable"] \
            else "not read"
    return out


def _usb_detail(link, summary):
    """The verdict and the decoded VDOs; {} on firmware before the detail block."""
    try:
        d = decode_usb_detail(link.call(CMD_USB_LINK, bytes([1])).payload)
    except RemoteError:
        return {}
    return {**usb_verdict(summary, d), "detail": d}


def _usb_lines(r):
    """The verdict as indented text lines, each with the decoded mode behind it."""
    d, lines = r.get("detail"), []
    if not d:
        return lines
    if "partner_tbt" in r:
        m = d["tbt_mode"]
        tail = "" if not m else (f": adapter {m['adapter']}, intel_specific {int(m['intel_specific'])}, "
                                 f"vendor bits {int(m['vendor_b0'])}{int(m['vendor_b1'])} ({m['raw']})")
        lines.append(f"  {r['partner_tbt']}{tail}")
    if "partner_dp" in r:
        m = d["dp_mode"]
        tail = "" if not m else (f": {m['signalling'] or 'signalling not stated'}, "
                                 f"{'receptacle' if m['receptacle'] else 'plug'} ({m['raw']})")
        lines.append(f"  {r['partner_dp']}{tail}")
    if "cable_allows" in r:
        lines.append(f"  cable allows: {r['cable_allows']}")
    for key, name in (("ufp_vdo", "UFP"), ("dfp_vdo", "DFP")):
        v = d[key]
        if v:
            caps = ", ".join(v.get("device", v.get("host", []))) or "none"
            alt = f"; alt modes {', '.join(v['alt_modes']) or 'none'}" if "alt_modes" in v else ""
            lines.append(f"  {name} VDO {v['raw']}: {caps}{alt}")
    return lines


def cmd_usblink(link, a):
    r = decode_usb_link(link.call(CMD_USB_LINK).payload)
    r.update(_usb_detail(link, r))
    return r


MEMORY_PAYLOAD = 11 * 4 + 2 + 1
MEMORY_FIELDS = ("ram_total", "ram_static", "psp_size", "psp_now", "psp_low", "msp_size", "msp_low",
                 "fs_blocks", "fs_used", "image_bytes", "flash_bytes")


def decode_memory(p):
    """CMD_MEMORY: 11 u32 (MEMORY_FIELDS), u16 fs block bytes, u8 flags (bit0 fs measured, bit1 the firmware has polled)."""
    _need(p, MEMORY_PAYLOAD, "memory")
    r = {k: int.from_bytes(p[4 * i:4 * i + 4], "little") for i, k in enumerate(MEMORY_FIELDS)}
    r["fs_block_bytes"] = int.from_bytes(p[44:46], "little")
    r["fs_valid"] = bool(p[46] & 1)
    r["ok"] = bool(p[46] & 2)
    r["heap"] = "none"   # the firmware has no heap: static memory only
    r["fs_free"] = max(r["fs_blocks"] - r["fs_used"], 0) if r["fs_valid"] else None
    r["image_free"] = max(r["flash_bytes"] - r["image_bytes"], 0)
    # The level is the file storage's (the user can delete cards, journals, saved cables); the stack is a plain number.
    free, blocks = r["fs_free"], r["fs_blocks"]
    r["level"] = ("unknown" if not r["ok"] else "ok" if free is None or not blocks
                  else "error" if free * 100 < blocks * MEM_FS_ERROR_PCT
                  else "caution" if free * 100 < blocks * MEM_FS_CAUTION_PCT else "ok")
    # Debug ring storage (k2::fs::Rings: the transition captures; cards and Black Box captures before), 5 more bytes since the ring fix; None on older firmware.
    r["rings"], r["rings_addr"] = None, 0
    if len(p) >= MEMORY_PAYLOAD + 5:
        r["rings"] = _name_of(RINGS_STATES, p[47])
        r["rings_addr"] = int.from_bytes(p[48:52], "little")
    # The slowest store save since boot, 6 more bytes; None on older firmware or before the first save.
    r["slowest_save"], r["save_reported"] = None, len(p) >= MEMORY_PAYLOAD + 11
    if r["save_reported"] and p[55]:
        r["slowest_save"] = {"ms": int.from_bytes(p[52:54], "little"), "erases": p[54],
                             "store": _name_of(SAVE_STORES, p[55]), "bytes": int.from_bytes(p[56:58], "little")}
    return r


SAVE_STORES = ("none", "cards", "saved cables", "other")   # memstat::Snapshot::save_store


RINGS_STATES = ("on", "run-not-free", "legacy-pending", "off", "cards-pending")   # k2::fs::Rings


def render_rings(r):
    s = r["rings"]
    if s == "on":
        return "debug ring storage: on"
    if s == "run-not-free":   # 1, 2, 4: firmware before the 0x080CB000 volume
        return f"debug ring storage: off, run not free at 0x{r['rings_addr']:08X}"
    if s == "legacy-pending":
        return "debug ring storage: off, legacy wipe pending"
    if s == "cards-pending":
        return "debug ring storage: off, old cards not moved yet"
    return "debug ring storage: off"


STORE_OP_SCRUB, STORE_OP_CHECK = 5, 6   # remote_proto.hpp kStoreScrub / kStoreCheck
FS_SCRUB_TIMEOUT_S = 15.0
STORE_OP_PUT, PUT_BEGIN, PUT_CHUNK, PUT_COMMIT = 7, 0, 1, 2   # remote_proto.hpp kStorePut (k2/core/fs_put.hpp)
PUT_ERRS = ("ok", "refused", "offset", "size", "exists", "fs")   # k2::fsput::Err
PUT_CHUNK_BYTES = 53                                              # 59-byte request payload - [7, 1, off u32]
PUT_MAX = 8192
PUT_FILES = ("/usb.cfg", "/prefs.cfg", "/cable.cfg", "/idle.cfg", "/rd.rec")   # fsput::allowed() mirrored
PUT_DIRS = ("/emk/", "/rc/", "/twin/", "/bt/", "/lp/", "/ps/")
PUT_SKIP = ("/bt/live.rec", "/ps/run.rec")


def put_allowed(path):
    if path in PUT_FILES:
        return True
    if path in PUT_SKIP:
        return False
    for d in PUT_DIRS:
        if path.startswith(d):
            name = path[len(d):]
            return (bool(name) and len(name) <= 40 and len(path) < 48 and "/" not in name and not name.startswith(".")
                    and not name.endswith(".tmp"))
    return False


def fs_put(link, data, path):
    """Store op 7: stages `data` in chunks, then renames it over `path` on the K2. Returns the fsput::Err name."""
    def op(payload):
        p = link.call(CMD_STORE, bytes([STORE_OP_PUT]) + payload).payload
        _need(p, 1, "fs put")
        return PUT_ERRS[p[0]] if p[0] < len(PUT_ERRS) else f"err {p[0]}"
    if len(data) > PUT_MAX:
        return "size"
    r = op(bytes([PUT_BEGIN]))
    for off in range(0, len(data), PUT_CHUNK_BYTES):
        if r != "ok":
            return r
        r = op(bytes([PUT_CHUNK]) + off.to_bytes(4, "little") + data[off:off + PUT_CHUNK_BYTES])
    if r != "ok":
        return r
    return op(bytes([PUT_COMMIT]) + len(data).to_bytes(4, "little") + path.encode())


def _fs_store(p, i):
    return {"files": p[i], "records": int.from_bytes(p[i + 1:i + 3], "little"), "bad": p[i + 3], "blocks": p[i + 4]}


def cmd_fs(link, a):
    """Store op 5 scrub, op 6 check, op 7 put (op 4 reclaim is retired)."""
    if a.fs_cmd == "put":
        with open(a.local, "rb") as f:
            return {"action": "put", "rows": [{"path": a.path, "bytes": os.path.getsize(a.local), "result": fs_put(link, f.read(), a.path)}]}
    if a.fs_cmd == "check":
        p = link.call(CMD_STORE, bytes([STORE_OP_CHECK])).payload
        _need(p, 16, "fs check")
        return {"action": "check", "ok": bool(p[0]), "floor_ok": bool(p[1]), "used": int.from_bytes(p[2:4], "little"),
                "total": int.from_bytes(p[4:6], "little"), "card_store": _fs_store(p, 6), "cable_store": _fs_store(p, 11)}
    if a.fs_cmd == "scrub":
        # The repack runs inside the request: seconds on a full volume (two file writes per merge, free-block erases).
        saved, link.timeout_s = getattr(link, "timeout_s", None), max(getattr(link, "timeout_s", 0) or 0, FS_SCRUB_TIMEOUT_S)
        try:
            p = link.call(CMD_STORE, bytes([STORE_OP_SCRUB])).payload
        finally:
            if saved is not None:
                link.timeout_s = saved
        _need(p, 10, "fs scrub")
        if not p[0]:
            raise StoreFailed("fs scrub: the K2 answered that the repack failed (see its [FS] scrub log line)")
        return {"action": "scrub", "ok": bool(p[0]), "erased": int.from_bytes(p[1:3], "little"), "merged": p[3],
                "dups": p[4], "tmps": p[5], "used": int.from_bytes(p[6:8], "little"),
                "total": int.from_bytes(p[8:10], "little")}


def _plural(n, one, many):
    return f"{n} {one if n == 1 else many}"


def render_fs(r):
    if r["action"] == "put":
        lines = [f"{x['path']:<24} {str(x['bytes']) + ' B' if 'bytes' in x else '':>7}  {x['result']}" for x in r["rows"]]
        ok = sum(x["result"] == "ok" for x in r["rows"])
        lines.append(f"{ok} of {len(r['rows'])} files written")
        return "\n".join(lines)
    if r["action"] == "check":
        lines = [f"check: {'ok' if r['ok'] else 'FAILED'}, {r['used']} of {r['total']} blocks used"
                 + ("" if r["floor_ok"] else " (storage full: saves refused, the charger-test journal keeps its room)")]
        for label, s in (("cards", r["card_store"]), ("saved cables", r["cable_store"])):
            bad = f", {s['bad']} bad" if s["bad"] else ""
            lines.append(f"{label:<14} {s['records']} in {_plural(s['files'], 'file', 'files')}, "
                         f"{_plural(s['blocks'], 'block', 'blocks')}{bad}")
        return "\n".join(lines)
    if r["action"] == "scrub":
        parts = [f"{r['erased']} free blocks erased", _plural(r["merged"], "file merged", "files merged")]
        if r["dups"]:
            parts.append(_plural(r["dups"], "stale copy dropped", "stale copies dropped"))
        if r["tmps"]:
            parts.append(_plural(r["tmps"], "leftover removed", "leftovers removed"))
        return f"scrub: {'ok' if r['ok'] else 'FAILED'}, {', '.join(parts)}; {r['used']} of {r['total']} blocks used"


def cmd_memory(link, a):
    return decode_memory(link.call(CMD_MEMORY).payload)


POWER_PAYLOAD = 18   # the first 18 bytes; 21 with clock_src(1) hext_wait(2) on newer firmware
CLOCK_SRCS = ("unknown", "hext", "hick")   # k2::crm::ClockSrc
POWER_STATES = ("active", "dim", "off")
POWER_FORCES = ("auto", "active", "dim", "off")
POWER_PANELS = ("awake", "asleep", "waking")
POWER_BLOCKS = (("load", 1), ("uart2", 2), ("sniff", 4), ("monitor", 8), ("fc", 16), ("hold", 32))   # k2::idle_hw::Block bits; hold: firmware before 2026-12-22


def decode_power(p):
    """CMD_POWER: state, force, bright_now, bright, dim_bright (u8), dim_after_s, off_after_s (u16), hclk_div, force_div,
    blocked, panel, wake_remote (u8), idle_s (u32), all little endian. The AHB clock is 240 MHz / hclk_div."""
    _need(p, POWER_PAYLOAD, "power")
    r = {"state": _name_of(POWER_STATES, p[0]), "force": _name_of(POWER_FORCES, p[1]),
         "brightness_now": p[2], "brightness": p[3], "dim_brightness": p[4],
         "dim_after_s": int.from_bytes(p[5:7], "little"), "off_after_s": int.from_bytes(p[7:9], "little"),
         "hclk_div": p[9], "hclk_mhz": 240 // p[9] if p[9] else 0, "force_div": p[10], "blocked": p[11],
         "blocked_by": [n for n, bit in POWER_BLOCKS if p[11] & bit],
         "panel": _name_of(POWER_PANELS, p[12]), "wake_on_remote": bool(p[13]),
         "idle_s": int.from_bytes(p[14:18], "little")}
    if len(p) >= 21:   # older firmware: no clock fields (the source stays unknown)
        r["clock_src"] = _name_of(CLOCK_SRCS, p[18])
        r["hext_wait"] = int.from_bytes(p[19:21], "little")
    return r


def encode_power_set(brightness=None, dim_brightness=None, dim_after=None, off_after=None, force=None, hclk=None, wake=None):
    """The set request of CMD_POWER: a mask byte, then the present fields in mask order. Empty bytes = a plain read."""
    mask, body = 0, bytearray()
    if brightness is not None:
        mask |= 1; body.append(brightness)
    if dim_brightness is not None:
        mask |= 2; body.append(dim_brightness)
    if dim_after is not None:
        mask |= 4; body += dim_after.to_bytes(2, "little")
    if off_after is not None:
        mask |= 8; body += off_after.to_bytes(2, "little")
    if force is not None:
        mask |= 16; body.append(POWER_FORCES.index(force))
    if hclk is not None:
        mask |= 32; body.append(0 if hclk == "auto" else int(hclk))
    if wake is not None:
        mask |= 64; body.append(1 if wake else 0)
    return bytes([mask]) + bytes(body) if mask else b""


def cmd_power(link, a):
    req = encode_power_set(a.brightness, a.dim_brightness, a.dim_after, a.off_after, a.force, a.hclk,
                           None if a.wake_on_remote is None else a.wake_on_remote == "on")
    return decode_power(link.call(CMD_POWER, req).payload)


def _setting_text(s, v):
    """The K2's words for one Settings value."""
    if s["kind"] in ("toggle", "pick"):
        return s["choices"][v] if 0 <= v < len(s["choices"]) else str(v)
    if s["kind"] in ("list", "usb"):
        return dict(s["choices"]).get(v, f"{v} s" if s["kind"] == "list" else f"0x{v:X}")
    return f"{v}%"


def decode_settings(p):
    """CMD_SETTINGS reply: n, build, usb_now, then n values u16 LE in setwire::Id order."""
    _need(p, 3, "settings")
    n, build = p[0], p[1]
    _need(p, 3 + 2 * n, "settings")
    rows = []
    for i, s in enumerate(SETTINGS[:n]):
        if s["key"] in SETTINGS_RETIRED and not build & SETTINGS_RETIRED[s["key"]][0]:
            continue
        v = int.from_bytes(p[3 + 2 * i:5 + 2 * i], "little")
        rows.append({"key": s["key"], "label": s["label"], "value": v, "text": _setting_text(s, v), "present": True})
    return {"settings": rows, "usb_now": _setting_text(SETTINGS[0], p[2]), "usb_now_flags": p[2],
            "build": {"screenshot": bool(build & SETTINGS_BUILD_SCREENSHOT), "net": bool(build & SETTINGS_BUILD_NET),
                      "webusb": bool(build & SETTINGS_BUILD_WEBUSB), "pdspec": bool(build & SETTINGS_BUILD_PDSPEC)}}


def parse_setting_value(key, text):
    """KEY and VALUE as typed: a number, or one of the row's words (on/off, Deep, 20mV, HID+WebUSB, ...)."""
    s = next((x for x in SETTINGS if x["key"] == key), None)
    if s is None:
        raise FrameError(f"settings: unknown key {key!r} (one of {', '.join(x['key'] for x in SETTINGS)})")
    t = str(text).strip()
    retired = s.get("retired", [])
    if t.isdigit():
        if int(t) in retired:
            raise FrameError(f"settings: {key} {t} is retired")
        return s, int(t)
    words = list(enumerate(s["choices"])) if s["kind"] in ("toggle", "pick") else [(v, w) for v, w in (s["choices"] or [])]
    if any(w.lower() == t.lower() for v, w in words if v in retired):
        raise FrameError(f"settings: {key} {t} is retired")
    words = [(v, w) for v, w in words if v not in retired]
    for v, w in words + [(v, w) for w, v in s.get("aliases", {}).items()]:
        if w.lower().replace(" ", "") == t.lower().replace(" ", ""):
            return s, v
    raise FrameError(f"settings: {key} takes " + (", ".join(w for _, w in words) if words else f"{s['min']}..{s['max']}"))


def _setting_retired(s):
    return FrameError(f"settings: {s['key']} ({s['label']}) was retired on {SETTINGS_RETIRED[s['key']][1]}; this firmware has no such row")


def cmd_settings(link, a):
    """Read every K2 Settings row, or write one (`settings set KEY VALUE`) the way the K2's own Settings page does."""
    if getattr(a, "settings_cmd", None) == "set":
        s, v = parse_setting_value(a.key, a.value)
        i = SETTINGS.index(s)
        req = bytes([1, i]) + v.to_bytes(2, "little") + bytes([1 if a.confirm else 0])
        try:
            r = decode_settings(link.call(CMD_SETTINGS, req).payload)
        except RemoteError as e:
            if e.status == STATUS_BAD_ARG and s["key"] in SETTINGS_RETIRED:
                raise _setting_retired(s) from None
            raise
        r["set"] = {"key": s["key"], "value": v, "text": _setting_text(s, v)}
        return r
    r = decode_settings(link.call(CMD_SETTINGS, b"").payload)
    if getattr(a, "settings_cmd", None) == "get":
        row = next((x for x in r["settings"] if x["key"] == a.key), None)
        if row is None and a.key in SETTINGS_RETIRED:
            raise _setting_retired(next(s for s in SETTINGS if s["key"] == a.key))
        if row is None:
            raise FrameError(f"settings: unknown key {a.key!r}")
        return {**row, "usb_now": r["usb_now"]} if a.key == "usb_link" else row
    return r


def render_settings(r):
    if "settings" not in r:   # settings get
        return f"{r['label']:<18} {r['text']}" + (f" (this boot: {r['usb_now']})" if "usb_now" in r and r["usb_now"] != r["text"] else "")
    lines = [f"{x['label']:<18} {x['text']}" for x in r["settings"]]
    usb = r["settings"][0]
    if usb["text"] != r["usb_now"]:
        lines[0] += f" (this boot: {r['usb_now']}; replug to apply)"
    if "set" in r:
        lines.insert(0, f"set {r['set']['key']} = {r['set']['text']}")
    return "\n".join(lines)


def clock_src_note(r):
    """The PLL source of a power / info reply as the tail of the core clock line; empty on firmware that does not report it."""
    src = r.get("clock_src")
    if src == "hext":
        return f", HEXT 8 MHz, stable after {r['hext_wait']} polls" if r.get("hext_wait") else ", HEXT 8 MHz"
    if src == "hick":
        return ", HICK fallback: no crystal"
    return ""


def render_power(r):
    never = lambda s: "never" if s == 0 else f"{s} s"
    lines = [f"state          {r['state']}" + (f" (forced {r['force']})" if r["force"] != "auto" else "") + f", idle {r['idle_s']} s",
             f"backlight      {r['brightness_now']} % now, {r['brightness']} % set, {r['dim_brightness']} % when dim",
             f"dim after      {never(r['dim_after_s'])}",
             f"screen off     {never(r['off_after_s'])} (only with nothing attached)",
             f"panel          {r['panel']}",
             f"core clock     {r['hclk_mhz']} MHz (divider {r['hclk_div']}" + (f", forced {r['force_div']}" if r["force_div"] else "")
             + clock_src_note(r) + ")",
             f"240 MHz held by  {', '.join(r['blocked_by']) or 'nothing'}",
             f"wake on remote {'yes' if r['wake_on_remote'] else 'no'}"]
    return "\n".join(lines)


def render_memory(r):
    if not r["ok"]:
        return "memory: the firmware has not measured yet"
    kb = lambda b: f"{b / 1024:.1f} KB"
    bk = r["fs_block_bytes"]
    lines = [f"stack now      {r['psp_now']} B free of {r['psp_size']} B",
             f"stack low      {r['psp_low']} B free at the deepest point since boot",
             f"irq stack low  {r['msp_low']} B free of {r['msp_size']} B",
             f"static RAM     {kb(r['ram_static'])} of {kb(r['ram_total'])}",
             "heap           none (static memory only)"]
    if r["fs_valid"]:
        lines.append(f"files used     {r['fs_used']} of {r['fs_blocks']} blocks ({kb(r['fs_used'] * bk)} of {kb(r['fs_blocks'] * bk)})")
        mark = f" ({r['level'].upper()})" if r["level"] in ("caution", "error") else ""
        lines.append(f"files free     {r['fs_free']} blocks ({kb(r['fs_free'] * bk)}){mark}")
        if mark:
            lines.append("               storage " + ("full" if r["level"] == "error" else "low") + ": delete cards")
    else:
        lines.append(f"files          {r['fs_blocks']} blocks, usage not measured yet")
    lines.append(f"firmware image {kb(r['image_bytes'])} of {kb(r['flash_bytes'])} ({kb(r['image_free'])} free)")
    s = r.get("slowest_save")
    if s:
        lines.append(f"slowest save   {s['ms']} ms ({s['store']}, {s['erases']} erases, {kb(s['bytes'])})")
    elif r.get("save_reported"):
        lines.append("slowest save   none since boot")
    if r.get("rings") is not None:
        lines.append(render_rings(r))
    return "\n".join(lines)


def cmd_match(link, a):
    return decode_match(link.call(CMD_PD_MATCH).payload)


# --- the Connection page Sink tab, mirrored host-side (k2/pd/pd_tabs.hpp + ui_connection_page.cpp sink_rows) ---

def _fmt_watts(w):
    return "?" if w < 0 else f"{w}W"


def _fmt_rate(mbps):
    return "?" if mbps < 0 else f"{mbps // 1000}G" if mbps >= 1000 else f"{mbps}M"


def _terms_limit(t):
    """pdtabs::limit: the smallest known term and which party holds it below another known one."""
    v = (t.get("source", -1), t.get("cable", -1), t.get("sink", -1))
    known = [i for i, x in enumerate(v) if x >= 0]
    if not known:
        return -1, None
    lo = min(known, key=lambda i: v[i])
    who = None
    if len(known) > 1 and any(v[i] > v[lo] for i in known):
        who = ("source", "cable", "sink")[lo]
    return v[lo], who


def _power_line(t, cable_assumed):
    """pdtabs::power_line: "18W", "60W by cable" ("?" when the cable is only assumed), "100W", "?"."""
    value, who = _terms_limit(t)
    if value < 0:
        return "?"
    s = _fmt_watts(value)
    if who == "cable":
        s += " by cable" + ("?" if cable_assumed else "")
    return s


def _kind_best(m, pdos):
    """MatchResult::kind_*: the best offer of the live contract's kind (PPS, AVS; fixed otherwise) as (mW, mV, mA)."""
    rows = m.get("rows") or []
    live = [(i, p) for i, p in enumerate(pdos) if p and not (i < len(rows) and rows[i] == "gone")]
    pos = m["want_pos"] if m["request_seen"] and "outside-caps" not in m["flags"] else 0
    kind = "fixed"
    for i, p in live:
        if i + 1 == pos and p["type"] in ("pps", "avs"):
            kind = p["type"]
    best, rank = (0, 0, 0), (0, False, 0)
    for _, p in live:
        if (p["type"] not in ("fixed", "battery", "variable")) if kind == "fixed" else p["type"] != kind:
            continue
        mw = p["max_mw"] or p["max_mv"] * p["max_ma"] // 1000
        # pd::better_offer: the most power, on a tie the fixed offer, then the higher voltage
        mine = (mw, p["type"] == "fixed", p["max_mv"])
        if mw and mine > rank:
            rank = mine
            ma = p["max_ma"] or (mw * 1000 // p["max_mv"] if p["max_mv"] else 0)
            best = (mw, p["max_mv"], ma)
    return best


def _cable_limits_power(best, cable_w, cable_v, cable_a):
    """pdtabs::cable_limits_power: the kind's best offer is above the cable's watts and the cable cannot carry it by current
    and voltage (a 20V cable carries every SPR level, PPS 21V included)."""
    mw, mv, ma = best
    if not mw or not cable_w or mw <= cable_w * 1000:
        return False
    amps = cable_a > 0 and ma > 0 and cable_a * 1000 >= ma
    volts = cable_v > 0 and (cable_v * 1000 >= mv or (cable_v >= 20 and mv <= 21000))
    return not (amps and volts)


def _data_line(t, dp):
    """pdtabs::data_line over the cable and sink terms only: "5G of 10G", "5G by cable", "10G cable", "480M"."""
    d = {"cable": t.get("cable", -1), "sink": t.get("sink", -1)}
    value, who = _terms_limit(d)
    if value < 0:
        return "?"
    s = _fmt_rate(value)
    if who == "cable":
        s += " by cable"
    elif who == "sink":
        s += " of " + _fmt_rate(d["cable"])
    elif d["sink"] < 0:
        s += " cable"
    return s + " +DP" if dp else s


def _cable_mbps(bits, vid):
    """pdtabs::cable_mbps: the e-marker's Cable VDO 1 speed bits; Thunderbolt cables from Gen2 up are 40G."""
    if vid == 0x8087 and bits >= 2:
        return 40000
    return {1: 5000, 2: 10000, 3: 40000, 4: 80000}.get(bits, 480)


def _raw_pdo_summary(raw):
    """One sink-cap PDO word as the tab's Caps row words it (ui_connection_page.cpp put_sink_pdos)."""
    kind = raw >> 30
    if kind == 0:
        return f"{(raw >> 10 & 0x3FF) * 50 / 1000:g}V {(raw & 0x3FF) * 10 / 1000:g}A"
    if kind == 1:
        return f"{(raw >> 10 & 0x3FF) * 50 / 1000:g}-{(raw >> 20 & 0x3FF) * 50 / 1000:g}V {(raw & 0x3FF) * 250 / 1000:g}W"
    if kind == 2:
        return f"{(raw >> 10 & 0x3FF) * 50 / 1000:g}-{(raw >> 20 & 0x3FF) * 50 / 1000:g}V {(raw & 0x3FF) * 10 / 1000:g}A"
    sub = raw >> 28 & 3
    if sub == 0:
        return f"{(raw >> 8 & 0xFF) * 100 / 1000:g}-{(raw >> 17 & 0xFF) * 100 / 1000:g}V {(raw & 0x7F) * 50 / 1000:g}A"
    if sub == 1:
        return f"{(raw >> 8 & 0xFF) * 100 / 1000:g}-{(raw >> 17 & 0x1FF) * 100 / 1000:g}V {raw & 0xFF}W"
    return f"AVS 0x{raw:08X}"


def _request_row(m, pdos):
    """ui_connection_page.cpp put_request: "PDO3 9V 3A", "PPS6 8.88V 2.05A", "BAT5 15V 45W"."""
    pos, mv, ma = m["want_pos"], m["want_mv"], m["want_ma"]
    p = pdos[pos - 1] if 0 < pos <= len(pdos) and pdos[pos - 1] else None
    ty = p["type"] if p else "fixed"
    head = {"pps": "PPS", "avs": "AVS", "battery": "BAT"}.get(ty, "PDO")
    mw = mv * ma // 1000
    tail = f"{mw // 1000}W" if ty == "battery" else f"{ma / 1000:g}A"
    return {"pos": pos, "type": ty, "mv": mv, "ma": ma, "mw": mw, "text": f"{head}{pos} {mv / 1000:g}V {tail}"}


def cmd_sink(link, a):
    """Connection page Sink tab, field for field, from the same model the tab renders (sink_rows).
    Composed from the existing read-only commands only; Identify is polled with op 0 (status, never starts)."""
    st = decode_state(link.call(CMD_GET_STATE).payload)
    pd = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    m = decode_match(link.call(CMD_PD_MATCH).payload)
    head, first = decode_pdo(link.call(CMD_GET_PDOS, bytes([0])).payload)
    pdos = [first] if first else []
    for i in range(1, head["num_pdos"]):
        pdos.append(decode_pdo(link.call(CMD_GET_PDOS, bytes([i])).payload)[1])
    ul = decode_usb_link(link.call(CMD_USB_LINK).payload)
    em = decode_emarker(link.call(CMD_GET_EMARKER, bytes([0])).payload,
                        link.call(CMD_GET_EMARKER, bytes([1])).payload,
                        link.call(CMD_GET_EMARKER, bytes([2])).payload)
    idp = decode_identify_progress(link.call(CMD_IDENTIFY_DEVICE, bytes([0])).payload)

    # The Sink page's "Charger only, no sink side" (fusb302::identify_sink): a finished Identify of an attached source without
    # a sign of a sink side. The second part names the signs; an older firmware refuses it and nothing is claimed.
    charger_only = False
    if idp["state"] == "done" and not idp["sink_pdos"] and pd["pin"] == 0 and st["pd_valid"] and not st["inline"]:
        try:
            charger_only = not decode_identify_ext(link.call(CMD_IDENTIFY_DEVICE, bytes([ID_OP_EXT])).payload)["dual_role"]
        except RemoteError:
            pass

    not_exposed = ["sniffed sink identity (ID row)", "contract state line + RDO flags (State row)",
                   "sink SVIDs (Proto row)", "Row C no-PD verdict (wait-kind classifier)"]
    caps = [s for raw in idp["sink_pdos"] for s in [_raw_pdo_summary(raw)] if raw]
    if not m["caps_seen"]:
        not_exposed.append("typec_ma (Pwr budget row without a PD contract)")

    # strip_rows: the Pwr / Data terms, worded by who holds the number down
    pwr = None
    if m["caps_seen"]:
        cw = (em["max_power_w"] or em["max_voltage_v"] * em["max_current_a"]) if em["valid"] else 60
        cv, ca = (em["max_voltage_v"], em["max_current_a"]) if em["valid"] else (20, 3)
        t = {"source": m["src_max_w"],
             # judged in the contract's kind (strip_rows): a cable that carries the kind's best offer is not a term
             "cable": cw if _cable_limits_power(_kind_best(m, pdos), cw, cv, ca) else -1,
             "sink": m["want_mv"] * m["want_ma"] // 1000000 if m["request_seen"] else -1}
        pwr = _power_line(t, not em["valid"])
    dterms = {"cable": _cable_mbps(em["vdos"][4] & 7, em["vid"]) if em["valid"] and len(em["vdos"]) > 4 else -1,
              "sink": ul["mbps"] if ul["family"] != "unknown" and ul["mbps"] > 0 else -1}
    value, who = _terms_limit(dterms)
    data = None
    if m["caps_seen"] and value >= 0 and (who or ul["dp"] or (dterms["cable"] >= 0 and dterms["sink"] < 0)):
        data = _data_line(dterms, ul["dp"])

    return {"tab": "sink",
            "k2_sink": pd["pin"] != 0,          # fusb302::self_powered() == pin_rd() != 0
            "k2_sink_ok": pd["pin"] == 1,
            "link": {k: st.get(k) for k in ("inline", "waiting", "crossed", "flip_hint", "no_pd", "vbus_mv",
                                            "pd_valid", "spec_rev", "num_pdos", "direction")},
            "identify": idp,
            "id": {"sniffed": None, "asked": idp["state"]}, "charger_only": charger_only,
            "request": _request_row(m, pdos) if m["request_seen"] else None,
            "state_line": None, "flags": m["flags"], "verdict": m["verdict"],
            "pwr": pwr, "data": data,
            "usb": ul, "cable": em,
            "caps": caps, "caps_src": "from Identify" if caps else "",
            "proto": None, "no_pd_verdict": "none" if st.get("no_pd") else None,   # only the settled None is on the wire
            "not_exposed": not_exposed}


def decode_identify_progress(p):
    _need(p, 10, "identify status")
    n = p[5]
    _need(p, 10 + 4 * n, "identify sink pdos")
    u32 = lambda o: int.from_bytes(p[o:o + 4], "little")
    ok, skipped = p[2], p[3]
    return {"state": _name_of(ID_STATES, p[0]), "step": _name_of(ID_STEPS, p[1]),
            "answered": [ID_STEPS[i] for i in range(6) if ok & (1 << i)],
            "no_answer": [ID_STEPS[i] for i in range(6) if skipped & (1 << i)],
            "retries": p[4], "revision": u32(6), "sink_pdos": [u32(10 + 4 * i) for i in range(n)]}


def decode_identify_ext(p):
    """IDENTIFY_DEVICE op 3: ok_mask u16, skipped_mask u16, dual_role, sink_ext_len, sink_ext bytes."""
    _need(p, 6, "identify ext")
    n = p[5]
    _need(p, 6 + n, "identify sink ext")
    ok, skipped, drp = int.from_bytes(p[0:2], "little"), int.from_bytes(p[2:4], "little"), p[4]
    steps = ID_STEPS[:-1]
    ext = bytes(p[6:6 + n])
    return {"answered": [s for i, s in enumerate(steps) if ok & (1 << i)],
            "no_answer": [s for i, s in enumerate(steps) if skipped & (1 << i)],
            "dual_role": bool(drp), "dual_role_why": [n_ for bit, n_ in ID_DRP_WHY if drp & bit],
            "sink_ext": ext.hex() if ext else None, "skedb": decode_skedb_fields(ext) if ext else None}


def decode_skedb_fields(d):
    """Sink_Capabilities_Extended data block (USB PD 3.2 table 6.61); a short block reads as zeros past its end."""
    d = bytes(d) + bytes(max(0, 24 - len(d)))
    modes = [n for bit, n in ((0x01, "PPS"), (0x02, "VBUS powered"), (0x04, "AC powered"), (0x08, "battery powered"),
                              (0x10, "battery unlimited"), (0x20, "AVS")) if d[17] & bit]
    return {"vid": d[0] | d[1] << 8, "pid": d[2] | d[3] << 8, "xid": int.from_bytes(d[4:8], "little"), "fw": d[8], "hw": d[9],
            "version": d[10], "load_step": d[11] & 3, "batteries": d[16], "sink_modes": d[17], "modes": modes,
            "spr_min_w": d[18], "spr_op_w": d[19], "spr_max_w": d[20], "epr_min_w": d[21], "epr_op_w": d[22], "epr_max_w": d[23]}


def decode_reread(p):
    """PD_REREAD: state step mask ok skipped pdos_before pdos_last caps_rx flags, see remote_proto.hpp."""
    _need(p, 9, "pd-reread")
    steps = REREAD_STEPS[:5]
    return {"state": _name_of(REREAD_STATES, p[0]), "step": _name_of(REREAD_STEPS, p[1]), "mask": p[2],
            "answered": [steps[i] for i in range(5) if p[3] & (1 << i)],
            "skipped": [steps[i] for i in range(5) if p[4] & (1 << i)],
            "pdos_before": p[5], "pdos_last": p[6], "caps_rx": p[7], "avs": bool(p[8] & 1),
            "attaching": bool(p[8] & 2), "attach_failed": bool(p[8] & 4), "ra": bool(p[8] & 8)}


def cmd_pd_reread(link, a, sleep=time.sleep, clock=time.monotonic):
    """Starts the source-cap re-read (PD mode) with one step mask, waits for it, returns the outcome.
    Without a contract the firmware presents Rd and requests PDO 1 first (the attach phase)."""
    if getattr(a, "abort", False):
        return decode_reread(link.call(CMD_PD_REREAD, bytes([2])).payload)
    if getattr(a, "status", False):   # read only: the last run and the Ra mode (flags bit 3), nothing changed
        return decode_reread(link.call(CMD_PD_REREAD, bytes([0])).payload)
    mask = getattr(a, "mask", None)
    mask = REREAD_DEFAULT_MASK if mask is None else mask
    mode = getattr(a, "sink_cap_ext", None)
    if mode is not None:   # how the sink answers Get_Sink_Cap_Extended during this run (RAM only)
        link.call(CMD_PD_REREAD, bytes([3, SINK_CAP_EXT_MODES.index(mode)]))
    pin = getattr(a, "pin", None)
    if pin is not None:   # lab: pin the Rd on CC1/CC2 (0 = release) so a HID-powered K2 stands in for a charger-powered one
        out = decode_reread(link.call(CMD_PD_REREAD, bytes([6, pin])).payload)
        if getattr(a, "no_run", False):
            return out
    glitch = getattr(a, "rd_glitch", None)
    if glitch is not None:   # lab: a controlled re-attach, the Rd off for this many ms (10 ms steps), Ra kept; the result is in the K2 log
        return decode_reread(link.call(CMD_PD_REREAD, bytes([8, max(1, min(255, glitch // 10))])).payload)
    if getattr(a, "relook", False):   # lab: the unit boundary's Soft_Reset (the source re-announces, the Rd stays)
        return decode_reread(link.call(CMD_PD_REREAD, bytes([7])).payload)
    ra = getattr(a, "ra", None)
    if ra is not None:   # Ra mode: PC13 high (an Ra on CC1) before Rd goes on CC2; held until detach, --abort, --ra off or reboot
        out = decode_reread(link.call(CMD_PD_REREAD, bytes([5, 1 if ra == "on" else 0])).payload)
        if ra == "off" or getattr(a, "no_run", False):
            return out
    line = getattr(a, "line", None)
    if line is not None:   # debug: the attach scan may take only this CC line (the passive scan can take a cable's Ra net);
        out = decode_reread(link.call(CMD_PD_REREAD, bytes([4, line])).payload)   # it stays for later attaches (charger test START) until --line 0 / --abort
        if getattr(a, "no_run", False):
            return out
    out = decode_reread(link.call(CMD_PD_REREAD, bytes([1, mask])).payload)
    deadline = clock() + getattr(a, "wait", REREAD_POLL_S)
    while out["state"] == "running" and clock() < deadline:
        sleep(0.1)
        out = decode_reread(link.call(CMD_PD_REREAD, bytes([0])).payload)
    return out


def cmd_source_info(link, a, sleep=time.sleep, clock=time.monotonic):
    """What the charger answered on this attach (tools/source_info.py); --read asks every question anew first."""
    import source_info
    run = None
    if a.read:
        run = decode_reread(link.call(CMD_PD_REREAD, bytes([10, REREAD_DEFAULT_MASK])).payload)
        deadline = clock() + a.wait
        while run["state"] == "running" and clock() < deadline:
            sleep(0.1)
            run = decode_reread(link.call(CMD_PD_REREAD, bytes([0])).payload)
    out = source_info.decode(b"".join(link.call(CMD_PD_REREAD, bytes([9, part])).payload for part in (0, 1)))
    return {**out, "read": run["state"]} if run else out


# ---- lab-only Apple charger readout (SVID 0x05AC, k2/pd/apple_readout.hpp) ----
APPLE_WHYS = ["running", "done", "nak", "timeout", "range", "cap", "nomode"]
APPLE_REFUSALS = ["none", "inline", "no contract", "not partner", "busy"]
APPLE_FIELDS = ["maker", "product", "fw", "hw", "field90", "serial"]
APPLE_POLL_S = 8.0   # the source drives its 0x05AC discovery ~1.4 s after the re-request; a run is at most 16 reads x ~20 ms


def decode_apple_read_head(p):
    """APPLE_READ part 0: armed, why, reads, ok, nfields (see encode_apple_read)."""
    _need(p, 5, "apple-read")
    return {"armed": bool(p[0]), "why": _name_of(dict(enumerate(APPLE_WHYS)), p[1]),
            "reads": p[2], "ok": p[3], "nfields": p[4]}


def decode_apple_read_field(p, part):
    """APPLE_READ part 1..6: [part] + one NUL-terminated field."""
    _need(p, 2, "apple-read")
    if p[0] != part:
        raise FrameError(f"apple-read field part {p[0]} != asked {part}")
    return _cstr(p[1:])


def _apple_read_all(link):
    """The whole readout: the header plus every field chunk."""
    head = decode_apple_read_head(link.call(CMD_APPLE_READ, bytes([0, 0])).payload)
    out = {k: head[k] for k in ("armed", "why", "reads", "ok")}
    for part in range(1, head["nfields"] + 1):
        out[APPLE_FIELDS[part - 1]] = decode_apple_read_field(link.call(CMD_APPLE_READ, bytes([0, part])).payload, part)
    return out


def cmd_apple_read(link, a, sleep=time.sleep, clock=time.monotonic):
    """Lab-only, off by default: arm the Apple charger readout - our SVIDs ACK adds 0x05AC and the sink
    re-requests the CURRENT contract (never a different voltage), so the source re-runs its 0x05AC
    discovery - then poll until the run ends and read the fields back."""
    head = decode_apple_read_head(link.call(CMD_APPLE_READ, bytes([1])).payload)
    deadline = clock() + getattr(a, "wait", APPLE_POLL_S)
    while head["armed"] and head["why"] == "running" and clock() < deadline:
        sleep(0.2)
        head = decode_apple_read_head(link.call(CMD_APPLE_READ, bytes([0, 0])).payload)
    return _apple_read_all(link)


# ---- lab-only OPPO / OnePlus probe (SVID 0x22D9, k2/pd/oppo_probe.hpp) ----
# Every table mirrors a C++ enum in order (append only there).
OPPO_STEPS = ["swap", "auth", "power", "exapdo", "swap_back", "caps"]
OPPO_OUTCOMES = ["not_run", "ack", "nak", "busy", "reply", "accept", "reject", "wait", "not_supported", "timeout", "tx_fail",
                 "skipped", "already", "lost"]
OPPO_ENDS = ["none", "done", "stopped", "hard_reset", "detach", "soft_reset", "stalled"]
OPPO_REFUSALS = ["ok", "busy", "inline", "not partner", "no contract", "not at 5 V", "running", "bad argument"]
OPPO_REFUSAL_NO_CONTRACT = OPPO_REFUSALS.index("no contract")
OPPO_LISTS = ["auth", "power", "exapdo", "caps_before", "caps_after"]   # parts 1..5
OPPO_STEP_BITS = {"auth": 1, "power": 2, "exapdo": 4, "caps": 8}
OPPO_POLL_S = 15.0   # the firmware ends a run by itself after 10 s at most (pd::oppo::kTotalMs)
OPPO_ATTACH_S = 3.0  # how long a fresh 5 V attach may take before the start is retried for the last time


def oppo_decode_power(w):
    """POWER answer, its last word: the brick's current and voltage ceiling (pd::oppo::decode_power)."""
    return {"imax_ma": (w & 0xFF) * 50, "vmax_mv": ((w >> 16) & 0xFFFF) * 10}


def oppo_decode_exapdo(w):
    """EXAPDO answer, its last word: the phone enables the extra PPS current only for num 1, bit 7."""
    num, bit = (w >> 30) & 3, (w >> 24) & 0x1F
    return {"num": num, "bit": bit, "extra_pps": num == 1 and bit == 7}


def decode_oppo_head(p):
    """OPPO_PROBE part 0: [0, running, end, steps, skip_swap, dfp, swap_waits, diff, outcome x 6] (encode_oppo)."""
    _need(p, 14, "oppo-probe")
    if p[0] != 0:
        raise FrameError(f"oppo-probe header part {p[0]} != 0")
    return {"running": bool(p[1]), "end": _name_of(dict(enumerate(OPPO_ENDS)), p[2]), "steps": p[3],
            "skip_swap": bool(p[4]), "dfp": bool(p[5]), "swap_waits": p[6], "diff": p[7],
            "outcomes": {s: _name_of(dict(enumerate(OPPO_OUTCOMES)), p[8 + i]) for i, s in enumerate(OPPO_STEPS)}}


def decode_oppo_words(p, part):
    """OPPO_PROBE part 1..5: [part, n, n x u32 LE]."""
    _need(p, 2, "oppo-probe")
    if p[0] != part:
        raise FrameError(f"oppo-probe part {p[0]} != asked {part}")
    n = p[1]
    _need(p, 2 + 4 * n, "oppo-probe")
    return [int.from_bytes(p[2 + 4 * i:6 + 4 * i], "little") for i in range(n)]


def _oppo_read_all(link):
    """The whole result: the header, the three answers, the caps before and after, and what they decode to."""
    out = decode_oppo_head(link.call(CMD_OPPO_PROBE, bytes([0, 0])).payload)
    for part, key in enumerate(OPPO_LISTS, start=1):
        out[key] = decode_oppo_words(link.call(CMD_OPPO_PROBE, bytes([0, part])).payload, part)
    # The phone reads the answer's last word (vdos[cnt - 1]); decoded only when a reply came with data.
    if len(out["power"]) >= 2:
        out["power_decoded"] = oppo_decode_power(out["power"][-1])
    if len(out["exapdo"]) >= 2:
        out["exapdo_decoded"] = oppo_decode_exapdo(out["exapdo"][-1])
    before, after = out["caps_before"], out["caps_after"]
    out["caps_changed"] = [{"slot": i + 1, "before": before[i] if i < len(before) else None,
                            "after": after[i] if i < len(after) else None}
                           for i in range(7) if out["diff"] >> i & 1] if after else []
    return out


def _oppo_challenge(a, rand):
    words = getattr(a, "auth_words", None)
    if words:
        return [int(w, 16) & 0xFFFFFFFF for w in words]
    raw = rand(16)
    return [int.from_bytes(raw[4 * i:4 * i + 4], "little") for i in range(4)]


def _oppo_steps(text):
    try:
        v = int(text, 0)
    except ValueError:
        v = 0
        for name in str(text).split(","):
            if name.strip() not in OPPO_STEP_BITS:
                raise argparse.ArgumentTypeError(f"steps: a mask 1..15 or names from {','.join(OPPO_STEP_BITS)}, got {text!r}")
            v |= OPPO_STEP_BITS[name.strip()]
    if not 1 <= v <= 15:
        raise argparse.ArgumentTypeError("steps mask is 1..15: 1 auth, 2 power, 4 exapdo, 8 caps")
    return v


def _oppo_hex_word(text):
    try:
        v = int(text, 16)
    except ValueError:
        raise argparse.ArgumentTypeError(f"auth word must be hex, got {text!r}")
    if not 0 <= v <= 0xFFFFFFFF:
        raise argparse.ArgumentTypeError(f"auth word is 32 bits, got {text!r}")
    return text


def _oppo_start(link, payload, a, sleep, clock):
    """Starts one run. Without a contract it attaches at 5 V first (unless --no-attach) and retries while the contract forms."""
    attached = False
    deadline = None
    while True:
        try:
            return decode_oppo_head(link.call(CMD_OPPO_PROBE, payload).payload), attached
        except RemoteError as e:
            no_contract = e.cmd == CMD_OPPO_PROBE and e.payload[:1] == bytes([OPPO_REFUSAL_NO_CONTRACT])
            if not no_contract or getattr(a, "no_attach", False):
                raise
            if not attached:
                link.call(CMD_PD_ATTACH, (5000).to_bytes(2, "little"))
                attached, deadline = True, clock() + OPPO_ATTACH_S
            elif clock() >= deadline:
                raise
            sleep(0.2)


def cmd_pd_oppo_probe(link, a, sleep=time.sleep, clock=time.monotonic, rand=os.urandom):
    """Lab-only: DR_Swap to DFP, AUTH (4 random words, never verified), POWER, EXAPDO, DR_Swap back, Get_Source_Cap - the
    flow a OnePlus phone runs on its brick. The K2 records every answer; --repeat runs it again with fresh words."""
    flags = 1 if getattr(a, "skip_swap", False) else 0
    steps = getattr(a, "steps", None) or 0x0F
    runs = []
    attached = False
    for _ in range(max(1, getattr(a, "repeat", 1) or 1)):
        challenge = _oppo_challenge(a, rand)
        payload = bytes([1, flags, steps]) + b"".join(w.to_bytes(4, "little") for w in challenge)
        head, att = _oppo_start(link, payload, a, sleep, clock)
        attached = attached or att
        deadline = clock() + getattr(a, "wait", OPPO_POLL_S)
        while head["running"] and clock() < deadline:
            sleep(0.2)
            head = decode_oppo_head(link.call(CMD_OPPO_PROBE, bytes([0, 0])).payload)
        run = _oppo_read_all(link)
        run["challenge"] = challenge
        runs.append(run)
    return {"pd_cmd": "oppo-probe", "attached": attached, "runs": runs}


def cmd_pd_oppo_power(link, a):
    """Lab-only: request one point the source advertises NOW (pd::oppo::pick_power); above 5 V needs --confirm."""
    flags = 1 if getattr(a, "confirm", False) else 0
    payload = bytes([3, flags]) + int(a.mv).to_bytes(2, "little") + int(getattr(a, "ma", 0) or 0).to_bytes(2, "little")
    p = link.call(CMD_OPPO_PROBE, payload).payload   # a refusal raises RemoteError: its text names the reason
    _need(p, 7, "oppo-power")
    out = {"pd_cmd": "oppo-power", "err": _name_of(dict(enumerate(PD_ERRS)), p[0]), "pos": p[2],
           "mv": int.from_bytes(p[3:5], "little"), "ma": int.from_bytes(p[5:7], "little")}
    out["trigger"] = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    return out


def _oppo_words_text(ws):
    return " ".join(f"{w:08X}" for w in ws) if ws else "-"


def render_oppo(r):
    """Human text for `pd oppo-probe`: one block per run."""
    lines = []
    if r.get("attached"):
        lines.append("attached at 5 V first (no contract)")
    for i, run in enumerate(r["runs"], start=1):
        role = "DFP" if run["dfp"] else "UFP"
        lines.append(f"oppo-probe run {i}/{len(r['runs'])}: {run['end']}{' (still running)' if run['running'] else ''}, "
                     f"K2 ended {role}, swap waits {run['swap_waits']}, steps 0x{run['steps']:X}"
                     + (" --skip-swap" if run["skip_swap"] else ""))
        lines.append(f"  challenge  {_oppo_words_text(run['challenge'])}")
        oc = run["outcomes"]
        lines.append(f"  swap       {oc['swap']}")
        lines.append(f"  auth       {oc['auth']:<14}{_oppo_words_text(run['auth'])}")
        pw = run.get("power_decoded")
        lines.append(f"  power      {oc['power']:<14}{_oppo_words_text(run['power'])}"
                     + (f"  -> imax {pw['imax_ma'] / 1000:g} A, vmax {pw['vmax_mv'] / 1000:g} V" if pw else ""))
        ex = run.get("exapdo_decoded")
        lines.append(f"  exapdo     {oc['exapdo']:<14}{_oppo_words_text(run['exapdo'])}"
                     + (f"  -> num {ex['num']} bit {ex['bit']}: extra PPS current {'yes' if ex['extra_pps'] else 'no'}" if ex else ""))
        lines.append(f"  swap_back  {oc['swap_back']}")
        lines.append(f"  caps       {oc['caps']}")
        for key in ("caps_before", "caps_after"):
            ws = run[key]
            lines.append(f"  {key.replace('_', ' '):<11}" + ("  ".join(f"{n}:{_raw_pdo_summary(w)}" for n, w in enumerate(ws, 1)) or "-"))
        if run["caps_after"]:
            if run["caps_changed"]:
                for c in run["caps_changed"]:
                    b = f"0x{c['before']:08X} ({_raw_pdo_summary(c['before'])})" if c["before"] is not None else "none"
                    n = f"0x{c['after']:08X} ({_raw_pdo_summary(c['after'])})" if c["after"] is not None else "none"
                    lines.append(f"  changed    slot {c['slot']}: {b} -> {n}")
            else:
                lines.append("  changed    nothing")
    return "\n".join(lines)


def _reread_mask(text):
    try:
        v = int(text, 0)
    except ValueError:
        raise argparse.ArgumentTypeError(f"mask must be a number, got {text!r}")
    if not 1 <= v <= 31:
        raise argparse.ArgumentTypeError("mask is 1..31: 1 caps-ext, 2 identity, 4 svids, 8 get-cap, 16 second get-cap")
    return v


def decode_emarker(p0, p1=b"", p2=None, p3=None, p4=None):
    _need(p0, 17, "emarker")
    u16 = lambda o: int.from_bytes(p0[o:o + 2], "little")
    vendor, _, speed = p0[17:].partition(b"\x00")
    out = {"valid": bool(p0[0]), "active": bool(p0[1]), "vid": u16(2), "pid": u16(4),
            "xid": int.from_bytes(p0[6:10], "little"), "hw_rev": p0[10], "fw_rev": p0[11],
            "max_current_a": p0[12], "max_voltage_v": p0[13], "max_power_w": u16(14),
            "num_vdos": p0[16], "vendor": _cstr(vendor), "speed": _cstr(speed),
            "vdos": [int.from_bytes(p1[o:o + 4], "little") for o in range(0, len(p1) - 3, 4)]}
    if p2 is not None:
        out.update(decode_emarker_detail(p2))
        if out["vdo2_valid"] and len(out["vdos"]) > 5:
            out["active_extra"] = decode_active_extra(out["vdos"][5], out["vdo_version"] >= 3)
    if p3 is not None:
        full = decode_cable_full(p3, p4)
        if full:
            out["full"] = full
    return out


# --- commands -------------------------------------------------------------------------------

def cmd_ping(link, a):
    info = decode_ping(link.call(CMD_PING).payload)
    try:
        info.update(decode_ping_hw(link.call(CMD_PING, bytes([1])).payload))
    except RemoteError as e:
        if e.status not in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
            raise
    return info

def mark_mi_flags(rows):
    """A firmware that flags its Xiaomi rows (flags bit 6) flags its chain row whenever a PD unit runs: when any row of the run
    carries the flag, the flag decides for every row ("mi": False on the others), so a plain full-current PPS row that asks 6 A
    (an over-5 A cable) is never read as an older firmware's 6 A probe (step_label.is_hunt)."""
    if any(r.get("mi") for r in rows):
        for r in rows:
            r.setdefault("mi", False)
    return rows


def decode_charger_test(p):
    if len(p) < 15:
        raise FrameError("short charger-test metadata")
    schema, run_id, revision, state, reason, total, current, start, n = struct.unpack_from("<BIIBBBBBB", p)
    if schema not in (1, 2):
        raise FrameError(f"unsupported charger-test schema {schema}")
    modern = schema == 2
    header, page_size, maximum, reasons = (42, 1, TEST_MAX_STEPS, len(TEST_REASONS)) if modern else (15, 2, 95, 20)
    if modern and len(p) == 40 + 16 * n:
        header = 40   # firmware up to v1.0-400: no ps_rdy timing bytes (42 + 16n and 40 + 16n never collide for n <= 1)
    if (state >= len(TEST_STATES) or reason >= reasons or total > maximum or
            current > total or start > total or n > page_size or start + n > total or len(p) != header + 16 * n):
        raise FrameError("invalid charger-test page shape")
    out = {"schema": schema, "run_id": run_id, "revision": revision, "state": TEST_STATES[state],
           "reason": TEST_REASONS[reason], "total": total, "current": current, "start": start, "count": n,
           "selection": None, "stage": None, "evidence": None, "resumed": 0}
    if modern:
        run_mask, draft_mask = struct.unpack_from("<II", p, 15)
        stage, wire, flags = (p[23] >> 2) & 15, p[23] & 3, p[25]
        out["resumed"] = p[23] >> 6   # times this run was resumed after a reboot (saturates at 3)
        sweep = bool(draft_mask & TEST_SWEEP_BIT)   # draft bit 31: the PPS deep sweep is on (an Options flag, not a test)
        avs_sweep = bool(draft_mask & TEST_AVS_SWEEP_BIT)   # draft bit 30: the AVS deep sweep is on
        scp_sweep = bool(draft_mask & TEST_SCP_SWEEP_BIT)   # draft bit 27: the SCP deep sweep is on
        level = (draft_mask & TEST_LEVEL_MASK) >> TEST_LEVEL_SHIFT   # draft bits 28..29: the level of the next run
        draft_mask &= ~(TEST_SWEEP_BIT | TEST_AVS_SWEEP_BIT | TEST_LEVEL_MASK | TEST_SCP_SWEEP_BIT)
        run_level = (run_mask & TEST_LEVEL_MASK) >> TEST_LEVEL_SHIFT   # run bits 28..29: the level the run in hand ran at
        dpdm_bits = run_mask >> 30   # run bits 30..31: the D+/D- check of this attach (0 on older firmware; 3 is no word)
        dark = bool(run_mask & TEST_DARK_BIT)
        run_mask &= ~(TEST_DARK_BIT | TEST_LEVEL_MASK | 3 << 30)
        if dpdm_bits == 3 or (run_mask | draft_mask) & ~TEST_ALL or level >= len(TEST_LEVELS) or run_level >= len(TEST_LEVELS) \
                or stage >= len(TEST_STAGES) or p[39] & 15 > 11:
            raise FrameError("invalid charger-test selection or evidence")
        out["selection"] = {"run_mask": run_mask, "configured_mask": draft_mask, "pps_sweep": sweep, "dark": dark,
                            "avs_sweep": avs_sweep, "scp_sweep": scp_sweep, "level": TEST_LEVELS[level], "run_level": TEST_LEVELS[run_level],
                            "run": [a for i, a in enumerate(TEST_ALGORITHMS) if run_mask & (1 << i)],
                            "configured": [a for i, a in enumerate(TEST_ALGORITHMS) if draft_mask & (1 << i)]}
        out["stage"] = TEST_STAGES[stage]
        out["cursor"] = p[39] >> 4   # setup list cursor (0-based row; a pick or BACK returns to Review), saturates at 15
        monitor, cable_mv, cable_ma = struct.unpack_from("<HHH", p, 26)
        out["evidence"] = {
            "origin": "run-start" if run_id else "no-run", "source_session": int.from_bytes(p[33:37], "little"),
            "raw_header": int.from_bytes(p[37:39], "little"), "pdo_count": p[39] & 15,
            "wire_revision_code": wire, "wire_revision": SPEC_REVS[wire],
            "source_rmdo": {"revision": f"{p[24] >> 4}.{p[24] & 15}",
                            "version": f"{p[32] >> 4}.{p[32] & 15}",
                            "provenance": "source self-report"} if flags & 1 else None,
            "advertised": {"pps": bool(flags & 2), "epr_table": bool(flags & 4),
                           "spr_avs": bool(flags & 8), "epr_capable": bool(flags & 16), "partial_epr": bool(flags & 64)},
            "monitor_mv": monitor, "physical_cable": {"observed": bool(flags & 32), "max_mv": cable_mv, "max_ma": cable_ma},
            "spoof_on": bool(flags & 128), "independent_revision_tested": False,
            # PS_RDY timing quirks the engine tolerates and the verdicts ignore (TimingFlag bits; worst Accept -> PS_RDY in 20 ms units)
            "ps_rdy": {"out_of_band": bool(p[40] & 1), "inferred": bool(p[40] & 2), "late": bool(p[40] & 4),
                       "worst_ms": p[41] * 20} if header == 42 else None,   # None: this firmware does not report it
            # steps asked again after a legacy port dropped VBUS for a moment at 5 V (timing byte bits 3..7, saturating at 31)
            "cut_retries": p[40] >> 3 if header == 42 else 0,
            "dpdm": ("unknown", "open", "short")[dpdm_bits],
            "pass_scope": "negotiation and measured voltage only; not rated-current/power or PD revision checks"}
    rows = []
    for i in range(n):
        code, pos, flags, mv, ma, measured, result, why, detail, pdo = struct.unpack_from("<BBBHHHBBBI", p, header + 16 * i)
        if (code >= (len(TEST_ALGORITHMS) if modern else 10) or pos > 11 or result >= len(TEST_RESULTS) or
                why >= reasons or flags & ~0x7F or (result == 4 and why == 0)):   # bits 0-4, bit 5 a deep-sweep row, bit 6 Xiaomi
            raise FrameError("invalid charger-test row")
        group = TEST_ALGORITHM_GROUPS[code] if modern else code
        protocol = TEST_GROUPS[group]
        if modern:
            if not run_mask & (1 << code):
                raise FrameError("charger-test row was not selected")
            if 16 <= code <= 18 and (result != 4 or why != 20):  # revision probes; UFCS/VIVO now run
                raise FrameError("unavailable charger-test algorithm must SKIP")
            # Only a row that ran (pass / fail) says anything about the wire revision; unrun rows carry no evidence. A ran row
            # that disagrees (or an unknown wire: a source that never sent caps) is reported as a warning, not a failed read:
            # the rest of the results are still good (A-port run, 2026-11-23).
            if code < 2 and result in (2, 3) and wire != code + 1:
                out.setdefault("warnings", []).append(
                    f"row {i} ({TEST_ALGORITHMS[code]}) ran but the wire revision is {SPEC_REVS[wire]}")
            protocol = ("pd2-fixed" if code == 0 else "pd3x-fixed" if code == 1 else
                        "epr-avs" if flags & 2 else "epr-fixed") if code < 3 else TEST_ALGORITHMS[code]
            if 11 <= code <= 13:
                protocol += "-5v-handshake"
        elif group == 0 and pos:
            kind = pdo >> 30
            protocol = "pd-fixed" if kind == 0 else ("pd-avs" if flags & 2 else "pd-pps") if kind == 3 else "pd-other"
        detail_reason = "none"
        if flags & 0x20:
            # a deep-sweep row (PD or SCP): the detail byte is the recorded point count, not a code (remote_proto.hpp)
            # QC3 / UFCS sweeps record no cells (their count is not on the wire): no "(0 points)" for them
            detail_reason = "deep sweep" if group != 0 and not detail else f"deep sweep ({detail} points)"
        elif why == TEST_REASONS.index("transition check") and group == 0:   # the detail is the flag bits, not a code
            detail_reason = step_label.prog_check_text(detail) or "none"
        elif detail in EPR_DETAILS and group == 0:
            detail_reason = EPR_DETAILS[detail]
        elif detail == 161 and group == 0:   # older firmware: kDetailSweep marker, no flag bit, points not on the wire
            detail_reason = "deep sweep"
        elif why == TEST_REASONS.index("Xiaomi chain") and group == 0:   # the chain row: the detail is how the 0x2717 chain ended
            detail_reason = step_label.mi_chain_text(detail)
        elif why == TEST_REASONS.index("max current failed") and group == 0:   # the detail is the current first asked, 50 mA units
            detail_reason = f"{step_label.milli(detail * 50)}A failed"
        elif detail and why == 46:   # StepResolution: the detail is the measured move in mV, not a code
            detail_reason = f"{detail} mV move"
        elif detail:
            if result == 0:
                # A pending step-walk row has not run: its detail byte is no sink ReqAnswer, print "not run".
                detail_reason = "not run"
            else:
                names, detail_code = (PD_ERRS, detail - 128) if group == 0 and detail >= 128 else (
                    SINK_RESULTS if group == 0 else FC_FAILS, detail)
                detail_reason = names[detail_code] if detail_code < len(names) else f"unknown ({detail})"
                if (flags >> 2) & 7 > 1:
                    detail_reason += f" ({(flags >> 2) & 7} tries)"
        row = {"index": start + i, "group": TEST_GROUPS[group], "protocol": protocol, "pos": pos,
               "target_mv": mv, "request_ma": ma, "measured_mv": measured,
               "result": TEST_RESULTS[result], "reason": TEST_REASONS[why],
               "detail": detail, "detail_reason": detail_reason, "raw_pdo": pdo,
               "continuous": bool(flags & 1), "avs": bool(flags & 2), "sweep": bool(flags & 0x20)}
        if flags & 0x40:
            row["mi"] = True   # the Xiaomi unit (step_label.is_hunt); an older firmware never sets the bit (its 6 A rows are inferred)
        if (flags >> 2) & 7:
            row["attempts"] = (flags >> 2) & 7
        if modern:
            row["algorithm"] = TEST_ALGORITHMS[code]
            row["explanation"] = (
                f"No independent PD3.{code - 16} test" if 16 <= code <= 18 else
                f"Observed {SPEC_REVS[wire]}; revision cannot be forced" if why == 20 else
                # mirrors ct::explanation(): every EPR skip names its cause
                EPR_DETAILS.get(detail, "EPR: above the K2's monitor") if why == 3 and code in (2, 19) else
                "No allowed current at target" if why == 2 and pos else
                (EPR_DETAILS[detail] if detail in range(147, 155) else "EPR: cable not 50V 5A") if why == 22 and code in (2, 19) else
                "EPR: not offered" if why == 2 and code in (2, 19) else
                EPR_DETAILS.get(detail, "EPR: entry refused") if why == 27 else
                "EPR: no PD contract" if why == 28 else
                EPR_DETAILS.get(detail, TEST_REASONS[why]) if why == 38 else
                f"step resolution {detail}mV" if why == 46 and detail else "steps ignored" if why == 46 else
                "lines open" if why == 54 else   # charger_test.hpp kLinesOpenCell
                step_label.prog_check_text(detail).split(",")[0] or TEST_REASONS[why] if why == 53 else
                "SCP 5A modes need an observed 5A cable" if why == 22 and code == 10 else TEST_REASONS[why])
        rows.append(row)
    out["steps"] = rows
    return out


CT_VIEW_FIXED, CT_VIEW_MESSAGE = 30, 27   # remote_proto.hpp kChargerTestViewFixed / kChargerTestViewMessage
CT_TOPOLOGIES = ["unknown", "none", "cable", "direct"]   # raguard::Topology, the firmware's name() words


def decode_charger_test_view(p):
    """0x0B req [3]: the charger-test screens as data (the setup stage, the confirmation and wait clocks, the Review preview,
    the resume and guard state, the footer's words). Layout: remote_proto.cpp encode_charger_test_view."""
    if not CT_VIEW_FIXED <= len(p) <= CT_VIEW_FIXED + CT_VIEW_MESSAGE:
        raise FrameError("invalid charger-test view length")
    stage, cursor, rows, flags, confirm, w_el, w_tot, run_s, card, delta_n, delta_runs = struct.unpack_from("<BBBHHHHHHBH", p, 0)
    runnable, skipped, refusal, refusal_mv, pps, avs, topology, guard, rmdo = struct.unpack_from("<BBBHHHBBB", p, 18)
    if stage >= len(TEST_STAGES) or refusal >= len(TEST_REASONS) or topology >= len(CT_TOPOLOGIES):
        raise FrameError("invalid charger-test view")
    try:
        message = p[CT_VIEW_FIXED:].decode("ascii")
    except UnicodeDecodeError:
        raise FrameError("charger-test view message is not text") from None
    if not message.isprintable():
        raise FrameError("charger-test view message is not text")

    def f(bit):
        return bool(flags >> bit & 1)

    return {"stage": TEST_STAGES[stage], "cursor": cursor, "rows": rows, "on_screen": f(0),
            "confirming": f(1), "confirm_left_ms": confirm, "confirm_reattach": f(2),
            "wait": {"elapsed_ms": w_el, "total_ms": w_tot, "retry": f(11), "paused": f(10)},
            "run_elapsed_s": run_s, "card_no": card, "delta_n": delta_n, "delta_runs": delta_runs,
            "preview": {"runnable": runnable, "skipped": skipped, "refusal": TEST_REASONS[refusal], "refusal_mv": refusal_mv},
            "sweep_points": {"pps": pps, "avs": avs},
            "guard": {"topology": CT_TOPOLOGIES[topology], "run_guard": guard},
            "resume": {"pending": f(4), "auto": f(5), "gate_ready": f(6), "held": f(7), "behind_cable": f(8), "rd": f(9)},
            "self_supplied": f(3), "armed_is_pick": f(12), "cable_armed": f(14),
            "legacy_units": f(15),
            "rmdo": f"{rmdo >> 4}.{rmdo & 15}" if f(13) else None,
            "message": message}


CT_NOW_REQ, CT_NOW_FIXED, CT_NOW_NAME = 10, 5, 13   # 0x0B req [10] (kChargerTestNowReq / kChargerTestNowFixed / step_label::kInterludeCells)
CT_INTERLUDES = ["row", "probe", "ceiling", "spec"]   # charger_test::Interlude; "row" = a plan row is running
CT_SPEC_WHATS = ["none", "fixed", "pps", "avs", "hard-reset"]   # charger_test::SpecWhat


def decode_charger_test_now(p):
    """0x0B req [10]: what the Running header names right now. Inside an interlude (identity probe, SVOOC ceiling, the PD spec
    stage) `current` is the next unit's first row, so this carries the screen's own words and, in the spec stage, its point."""
    if not CT_NOW_FIXED <= len(p) <= CT_NOW_FIXED + CT_NOW_NAME:
        raise FrameError("invalid charger-test now length")
    interlude, what, pos, mv = struct.unpack_from("<BBBH", p, 0)
    if interlude >= len(CT_INTERLUDES) or what >= len(CT_SPEC_WHATS):
        raise FrameError("invalid charger-test now")
    try:
        name = p[CT_NOW_FIXED:].decode("ascii")
    except UnicodeDecodeError:
        raise FrameError("charger-test now name is not text") from None
    if not name.isprintable():
        raise FrameError("charger-test now name is not text")
    point = {"what": CT_SPEC_WHATS[what], "pos": pos, "mv": mv} if interlude == 3 else None
    # a sweep row in flight (row, mv > 0): pos = the Running view's "Sweep n%", mv = the setpoint out; older firmware sends 0
    sweep = {"pct": pos, "set_mv": mv} if interlude == 0 and mv else None
    return {"interlude": CT_INTERLUDES[interlude], "name": name or None, "spec_point": point, "sweep": sweep}


def read_charger_test_now(link):
    """The now of the run in hand, or None on a firmware without it (BadArg / BadLength): the index is then all there is."""
    try:
        return decode_charger_test_now(link.call(CMD_CHARGER_TEST, bytes([CT_NOW_REQ])).payload)
    except RemoteError as e:
        if e.status not in (STATUS_BAD_LENGTH, STATUS_BAD_ARG):
            raise
        return None


def parse_units(text):
    """'qc2,qc3,pd' -> [1, 2, 0] (charger_test::Unit values, in the order given); '' / 'default' = the firmware's default order."""
    names = [t.strip().lower() for t in text.split(",") if t.strip()]
    if names == ["default"]:
        return []
    out = []
    for n in names:
        if n not in TEST_UNITS:
            raise FrameError(f"unknown unit '{n}' (one of {', '.join(TEST_UNITS)})")
        if TEST_UNITS.index(n) in out:
            raise FrameError(f"unit '{n}' listed twice")
        out.append(TEST_UNITS.index(n))
    return out


def charger_units(link, units):
    """Set the unit list of the NEXT charger run (reset by every START). Empty list = the default order. Busy while a run is active."""
    r = link.call(CMD_CHARGER_UNITS, bytes([len(units), *units]))
    return {"units": [TEST_UNITS[u] for u in units] or ["default"], "count": r.payload[0] if r.payload else len(units)}


def cmd_charger_units(link, a):
    return charger_units(link, parse_units(a.units))


CABLE_KINDS = ["off", "builtin", "saved"]   # k2::ctcable::Kind in enum order

# The firmware's built-in cables (k2::emrec::builtin_cable ids): captured from real cables except 0.
# Id 3 ("OnePlus 100W (mag)") is retired: the firmware reads a 3 as 4 and always answers 4, so 3 has no label of its own.
BUILTIN_LABELS = {0: "generic 20V 5A", 1: "EPR 50V 5A", 2: "Xiaomi 6A", 3: "OnePlus 100W", 4: "OnePlus 100W",
                  8: "Lenovo 135W", 9: "Lenovo 140W", 10: "Lenovo 150W", 11: "Lenovo 170W"}
# 5, 6 and 7 (mi-2717, mi-2717-epr, kowsi-6a) were removed 2026-11-17 (5's words are id 2's now); the device reads them as 1
BUILTIN_NAMES = {"generic": 0, "epr-50v": 1, "generic-epr": 1, "xiaomi-6a": 2, "cuktech-6a": 2, "cuktech-240w": 2,
                 "oneplus-mag": 4, "oneplus": 4, "lenovo-135w": 8, "lenovo-140w": 9, "lenovo-150w": 10,
                 "lenovo-170w": 11}   # spellings; cuktech-6a (id 2's name until 2026-11-17), cuktech-240w and generic-epr are older names, oneplus-mag the retired one
DIALOG_BUILTINS = (1, 2, 4, 8, 9, 10, 11)          # the ids the charger-test START dialog lists (3 is a retired alias of 4)


CABLE_TRIGGER_LEN = 35        # PD_TRIGGER_STATUS shorter than this: firmware without `pd attach --cable`
CABLE_OTHER = 0xFF            # an armed identity that is not a built-in (a saved clone)
CABLE_NAMES = {0: "generic", 1: "epr-50v", 2: "xiaomi-6a", 4: "oneplus",
               8: "lenovo-135w", 9: "lenovo-140w", 10: "lenovo-150w", 11: "lenovo-170w"}   # the spelling `--cable` takes back
CABLE_SAVED = 0xFE            # PD_ATTACH: a saved clone, its library id (u16) follows


def cable_name(byte):
    """The port's cable byte (0 none, n = built-in id n-1, 0xFF another identity) as text."""
    if byte == 0:
        return "none"
    return "other" if byte == CABLE_OTHER else CABLE_NAMES.get(byte - 1, str(byte - 1))


def parse_port_cable(text):
    """`pd attach --cable`: 'none', a built-in spelling or its id, with or without 'builtin:' -> the wire byte, or None."""
    t = text.strip().lower()
    if t == "none":
        return 0
    bid = parse_builtin(t.partition(":")[2] if t.startswith(("builtin:", "built-in:")) else t)
    return None if bid is None else (4 if bid == 3 else bid) + 1


def saved_cable_id(text):
    """`pd attach --cable saved:N` (or clone:N) -> the library id, else None."""
    kind, _, seq = text.strip().lower().partition(":")
    return int(seq) if kind in ("saved", "clone") and seq.isdigit() and 0 < int(seq) <= 0xFFFF else None


def parse_builtin(text):
    """'4', 'oneplus-mag' ... -> the built-in id, or None when `text` is no built-in spelling (the id is not range-checked by name)."""
    t = text.strip().lower()
    if t in BUILTIN_NAMES:
        return BUILTIN_NAMES[t]
    return int(t) if t.isdigit() and int(t) in BUILTIN_LABELS else None


def spoof_target(t, what):
    """A cable the K2 can show as its e-marker, the way `emarker spoof` and `twin learn inline --spoof` name it: a built-in
    spelling or builtin:<id|name>, or a saved library id. Returns (kind, id): kind twin_proto.IQ_SPOOF_BUILTIN / IQ_SPOOF_SAVED."""
    t = t.strip().lower()
    if t in BUILTIN_NAMES or t.startswith(("builtin:", "built-in:")):
        bid = parse_builtin(t.partition(":")[2]) if ":" in t else BUILTIN_NAMES[t]
        if bid is None:
            raise FcRefused("built-in cable: builtin:0..4, 8..11 or " + ", ".join(BUILTIN_NAMES))
        return twin_proto.IQ_SPOOF_BUILTIN, bid
    try:
        q = int(t)
    except ValueError:
        raise FcRefused(f"{what} takes a saved-cable id, builtin:<id|name> (" + ", ".join(BUILTIN_NAMES) + ")") from None
    if not 0 < q <= 0xFFFF:
        raise FcRefused(f"{what}: a saved-cable id is 1..65535")
    return twin_proto.IQ_SPOOF_SAVED, q


def parse_cable(text):
    """'off' -> (0, 0); 'builtin' (the default built-in, EPR 50V 5A), 'builtin:N' or 'builtin:<name>' -> (1, id);
    'saved:3' (a library id; 'clone:3' too) -> (2, 3). 'off' is the no-spoof default. Built-in ids 1, 2, 4 and 8..11 are the dialog's rows (3 is the retired spelling of 4); 0 is remote-only."""
    t = text.strip().lower()
    if t in ("", "off", "none"):
        return 0, 0
    if t in ("builtin", "built-in"):
        return 1, 1
    kind, _, seq = t.partition(":")
    if kind in ("builtin", "built-in"):
        bid = parse_builtin(seq)
        if bid == 3:
            bid = 4                      # the retired id: the device reads it as 4 and answers 4
        if bid in BUILTIN_LABELS:
            return 1, bid
        raise FrameError(f"unknown built-in cable '{seq}' (ids 0..4, 8..11 or " + ", ".join(BUILTIN_NAMES) + ")")
    if kind in ("saved", "clone") and seq.isdigit() and 0 < int(seq) <= 0xFFFF:
        return 2, int(seq)
    raise FrameError(f"unknown cable identity '{text}' (off, builtin, builtin:<id|name> or saved:<library id>)")


def charger_cable(link, choice=None):
    """Set (choice = (kind, seq)) or read (None) the cable identity of the START dialog. Setting is refused (Busy) while a run is
    active and (BadArg) for a library id that is not saved. Reply: the choice, then the identity of the current / last run."""
    payload = b"" if choice is None else struct.pack("<BH", *choice)
    p = link.call(CMD_CHARGER_CABLE, payload).payload
    if len(p) != 30 or p[0] > 2 or p[3] > 2:
        raise FrameError("invalid charger-cable reply")
    name = p[6:30].split(b"\0", 1)[0].decode("ascii", "replace")
    return {"choice": CABLE_KINDS[p[0]], "choice_seq": int.from_bytes(p[1:3], "little"),
            "run": CABLE_KINDS[p[3]], "run_seq": int.from_bytes(p[4:6], "little"), "run_name": name}


def cmd_charger_cable(link, a):
    return charger_cable(link, parse_cable(a.cable) if a.cable else None)


# charger_test::HuntCause / HuntFlag / pd::ReqAnswer / pd::PdoType in enum order (names as the firmware's name(HuntCause) words).
HUNT_CAUSES = ["none", "no-chain", "chain-stalled", "inside-chain", "request-held", "fixed-pdo", "cable-cap", "apdo-stale",
               "capped-5a", "refused-offer", "unexplained"]
HUNT_EXPLANATIONS = ["not refused", "no OEM chain listed", "OEM chain stopped early", "asked inside the chain",
                     "request held back", "fixed PDO never offers 6 A", "cable under 5 A", "no caps after the auth",
                     "APDO still 5 A after auth", "refused an offered 6 A", "evidence incomplete"]
HUNT_FLAGS = ["svid", "opener", "authed", "reannounced", "in-chain", "held", "sent", "cable-read", "cable-inferred", "timeout", "hard-reset"]
HUNT_ANSWERS = ["none", "accept", "reject", "wait"]
HUNT_PDO_TYPES = ["unknown", "fixed", "battery", "variable", "pps", "avs"]
HUNT_SLOTS = 4
HUNT_SLOT_BYTES = 29


def charger_sweep(link, on):
    """The retired PPS deep sweep switch: firmware since 2026-12-19 answers off and refuses on (BadArg; PD Spec runs the sweep);
    older firmware turns it on or off for the next charger-test run."""
    p = link.call(CMD_CHARGER_SWEEP, bytes([1 if on else 0])).payload
    _need(p, 1, "charger sweep")
    return bool(p[0])


def charger_level(link, level):
    """Set the level of the next charger-test run ("light", "medium" or "deep", or its index). Light asks for nothing above
    5 V (it records what is advertised), Medium is the default run, Deep is Medium plus the QC3, UFCS and SCP deep sweeps (it
    turns the SCP sweep on; older firmware also swept PPS and AVS there). Refused while a run is in progress. Returns the level name."""
    idx = TEST_LEVELS.index(level) if isinstance(level, str) else int(level)
    p = link.call(CMD_CHARGER_LEVEL, bytes([idx])).payload
    _need(p, 1, "charger level")
    return TEST_LEVELS[p[0]] if p[0] < len(TEST_LEVELS) else str(p[0])


def charger_sweep_depth(link, depth=None):
    """Read (no argument) or set the deep-sweep step of the next charger-test run: "100" (the default), "200" or "20" (SCP; UFCS
    100), or the index. "phone" (index 2) was retired 2026-12-19: the K2 answers BadArg. A sweep only runs where the level asks
    for it. Refused while a run is in progress. Returns the depth name."""
    if depth is None:
        p = link.call(CMD_CHARGER_SWEEP_DEPTH, b"").payload
    else:
        idx = SWEEP_DEPTHS.index(str(depth)) if str(depth) in SWEEP_DEPTHS else int(depth)
        p = link.call(CMD_CHARGER_SWEEP_DEPTH, bytes([idx])).payload
    _need(p, 1, "charger sweep step")
    return SWEEP_DEPTHS[p[0]] if p[0] < len(SWEEP_DEPTHS) else str(p[0])


def mi_cable_auth(link, on=None, key=None, trailing=None, half=None, reply=None, payload=None):
    """Xiaomi cable-side auth config (SOP' 0x27170104 answer while a spoof is armed).
    No arguments: read back. Otherwise set (on, key, trailing, half, reply, payload).
    Returns (on, key, trailing, half, reply, payload)."""
    if on is None:
        p = link.call(CMD_MI_CABLE_AUTH, bytes([0])).payload
    else:
        p = link.call(CMD_MI_CABLE_AUTH, bytes([1, 1 if on else 0, int(key)]) +
                     bytes([int(trailing) & 0xFF, (int(trailing) >> 8) & 0xFF, (int(trailing) >> 16) & 0xFF,
                            (int(trailing) >> 24) & 0xFF, int(half), int(reply), int(payload)])).payload
    _need(p, 9, "mi-cable-auth")
    return bool(p[0]), p[1], p[2] | (p[3] << 8) | (p[4] << 16) | (p[5] << 24), p[6], p[7], p[8]


def mi_sink_key(link, key=None):
    """Xiaomi phone-side sink key (SVID 0x2717): no argument reads back; integer sets 0..9.
    Returns (sink_key, key_count, priv_keys)."""
    if key is None:
        p = link.call(CMD_MI_CABLE_AUTH, bytes([2])).payload
    else:
        p = link.call(CMD_MI_CABLE_AUTH, bytes([3, int(key)])).payload
    _need(p, 3, "mi-sink-key")
    return p[0], p[1], bool(p[2])


def charger_avs_sweep(link, on):
    """The retired AVS deep sweep switch: firmware since 2026-12-19 answers off and refuses on (BadArg; PD Spec runs the sweep)."""
    p = link.call(CMD_CHARGER_AVS_SWEEP, bytes([1 if on else 0])).payload
    _need(p, 1, "charger avs sweep")
    return bool(p[0])


def charger_scp_sweep(link, on):
    """Turn the SCP deep sweep of the next charger-test run on or off (the level sets it: on at Deep)."""
    p = link.call(CMD_CHARGER_SCP_SWEEP, bytes([1 if on else 0])).payload
    _need(p, 1, "charger scp sweep")
    return bool(p[0])


SVOOC_CAP_MODES = ["off", "on", "usb-a"]
SVOOC_CAP_ENDS = ["not run", "refused", "no adapter", "aborted", "cap", "judged", "cancelled", "stopped"]
SVOOC_CAP_NOTE = ("the highest 0x86 word the K2 asked for while the adapter kept the session going (100 mA per count): "
                  "the charger's accepted ceiling from the protocol, not a drawn current")


def charger_svooc_cap(link, mode=None):
    """Firmware command 0x59: read (mode None) or set the SuperVOOC ceiling stage of the NEXT charger run, and read the latest
    run's result. Reply [mode, end, why, asks, word(2), vmax_mv(2), stop_ms(2), ident] (vmax/stop and then ident appended
    2026-11-15; an older reply reads the missing ones as None). Setting the mode changes nothing on the wire; the stage runs only
    in a Deep run, after a detected VOOC-family pass, and never loads the charger (the 50 mA guard stays). "text" is the
    ceiling's full words (svooc_ceiling::format_cap; the K2 row is shorter); "ident" the VOOC family's ident command the detection row heard (0 = none).
    The OPPO test (2026-11-29, Medium and Deep): [.., oppo_cable, oppo_auth(2)] appended, "oppo" = {"cable", "auth", "text"}:
    the VOOC family's units wore the OnePlus cable and the SOP' challenges it left unanswered (None on an older reply)."""
    payload = b"" if mode is None else bytes([SVOOC_CAP_MODES.index(mode)])
    p = link.call(CMD_CHARGER_SVOOC_CAP, payload).payload
    _need(p, 6, "charger svooc cap")
    name = lambda table, i: table[i] if i < len(table) else str(i)
    end = name(SVOOC_CAP_ENDS, p[1])
    why = None
    if end == "refused":
        why = name(SVOOC_REFUSALS, p[2])
    elif end == "aborted":
        why = name(SVOOC_ABORTS, p[2])
    abort_word = name(SVOOC_ABORT_WORDS, p[2]) if end == "aborted" else ""
    word = int.from_bytes(p[4:6], "little")
    vmax_mv = int.from_bytes(p[6:8], "little") if len(p) >= 10 else None
    stop_ms = int.from_bytes(p[8:10], "little") if len(p) >= 10 else None
    ident = p[10] if len(p) >= 11 else None
    oppo = None
    if len(p) >= 14:
        oppo = {"cable": bool(p[11]), "auth": int.from_bytes(p[12:14], "little"), "no_pd": p[11] == 2}   # 2: no PD link (2026-12-17)
        oppo["text"] = (oppo_text(oppo["auth"], end, word, vmax_mv, stop_ms, abort_word, oppo["no_pd"]) if oppo["cable"]
                        else "no cable presented")   # always since 1.4.3-604: the VOOC units wear no identity
    ceiling = {"word": word, "ma": word * SVOOC_MA_PER_COUNT, "text": svooc_claim(word)} if word else None
    return {"mode": name(SVOOC_CAP_MODES, p[0]), "end": end, "why": why, "asks": p[3], "ceiling": ceiling,
            "vmax_mv": vmax_mv, "stop_ms": stop_ms, "text": svooc_cap_text(end, word, vmax_mv, stop_ms, abort_word),
            "ident": ident, "oppo": oppo, "note": SVOOC_CAP_NOTE}


def oppo_text(auth, end, word, vmax_mv, stop_ms, abort_word="", no_pd=False):
    """The Results "OPPO" row's words (svooc_ceiling::format_oppo): the cable, the unanswered challenges (or, with no PD link, why
    none could come), then the ceiling words when the stage ran. Facts of the protocol, no verdict."""
    text = "cable presented, no PD link, auth not asked" if no_pd else f"cable presented, auth unanswered ({auth})"
    if end != "not run":
        text += ", " + svooc_cap_text(end, word, vmax_mv, stop_ms, abort_word)
    return text


def svooc_claim(word, vmax_mv=0):
    """The claimed ask as the Results row words it: "10.9A claimed" (no space before the unit), "none claimed" for 0. With the
    top VBUS seen it adds the claimed power in whole watts, vmax x ask ("10.9A 120W claimed"; svooc_ceiling::claim_w): a claim
    read from the protocol, never a drawn power."""
    if not word:
        return "none claimed"
    watts = f" {(vmax_mv * word * SVOOC_MA_PER_COUNT + 500000) // 1000000}W" if vmax_mv else ""
    return f"{word * SVOOC_MA_PER_COUNT / 1000:.1f}A{watts} claimed"


def svooc_cap_text(end, word, vmax_mv, stop_ms, abort_word=""):
    """The ceiling stage's full words (svooc_ceiling::format_cap, tenths rounded); the K2's Results row is the short format_row."""
    if end in ("refused", "no adapter"):
        return end
    if end == "not run":
        return "-"
    tenths = lambda v: f"{(v + 50) // 100 // 10}.{(v + 50) // 100 % 10}"
    parts = []
    if end == "stopped" and stop_ms is not None:
        parts.append(f"stopped at {tenths(stop_ms)}s")
    if end == "aborted":
        parts.append(f"aborted: {abort_word}" if abort_word else "aborted")
    if vmax_mv:
        parts.append(f"<={tenths(vmax_mv)}V")
    parts.append(svooc_claim(word, vmax_mv))
    return ", ".join(parts)


def cmd_charger_svooc_cap(link, a):
    return charger_svooc_cap(link, a.mode)


def cmd_charger_sweep(link, a):
    return {"pps_sweep": charger_sweep(link, a.state == "on")}


def cmd_charger_avs_sweep(link, a):
    return {"avs_sweep": charger_avs_sweep(link, a.state == "on")}


def cmd_charger_scp_sweep(link, a):
    return {"scp_sweep": charger_scp_sweep(link, a.state == "on")}


def cmd_charger_level(link, a):
    return {"level": charger_level(link, a.level)}


def cmd_charger_sweep_depth(link, a):
    return {"sweep_depth": charger_sweep_depth(link, a.depth)}


def cmd_mi_cable_auth(link, a):
    if a.set and (len(a.set) != 6 or a.set[0] not in ("on", "off")):   # refused before anything goes to the K2
        raise FrameError("mi-cable-auth: no argument reads back; a set is 'on|off KEY TRAILING HALF REPLY PAYLOAD' "
                         f"(6 arguments, got {len(a.set)}: {' '.join(a.set)})")
    if not a.set:
        on, key, trailing, half, reply, payload = mi_cable_auth(link)
    else:
        on, key, trailing, half, reply, payload = mi_cable_auth(link, on=a.set[0] == "on", key=a.set[1],
                                                                 trailing=int(a.set[2], 0), half=a.set[3], reply=a.set[4],
                                                                 payload=a.set[5])
    return {"on": on, "key": key, "trailing": f"0x{trailing:08X}", "half": half, "reply": reply, "payload": payload}


def cmd_mi_sink_key(link, a):
    sink_key, key_count, priv_keys = mi_sink_key(link, a.key)
    return {"sink_key": sink_key, "key_count": key_count, "priv_keys": priv_keys}


def charger_hunt(link, slot):
    """The evidence of refused hunt row `slot` (the firmware's side table, in the order the rows were refused). Reply: run_id, count of
    refused rows held, then the slot's snapshot when slot < count (else only the header: "slot" is None)."""
    p = link.call(CMD_CHARGER_HUNT, bytes([slot])).payload
    if len(p) not in (5, 5 + HUNT_SLOT_BYTES):
        raise FrameError("invalid charger-hunt reply")
    run_id, count = struct.unpack_from("<IB", p)
    has_slot = len(p) > 5
    if count > HUNT_SLOTS or has_slot != (slot < count):
        raise FrameError("invalid charger-hunt reply")
    out = {"run_id": run_id, "count": count, "slot": None}
    if not has_slot:
        return out
    step, cause, answer, last_step, caps, pos, ptype, flags, apdo_ma, req_mv, req_ma, cable_ma, authed_ms, answer_ms, apdo, rdo = \
        struct.unpack_from("<7B7H2I", p, 5)
    if cause >= len(HUNT_CAUSES) or answer >= len(HUNT_ANSWERS) or ptype >= len(HUNT_PDO_TYPES) or flags >> len(HUNT_FLAGS):
        raise FrameError("invalid charger-hunt evidence")
    out.update({
        "slot": slot, "step": step, "cause": HUNT_CAUSES[cause], "explanation": HUNT_EXPLANATIONS[cause], "answer": HUNT_ANSWERS[answer],
        "last_step": last_step, "caps": caps, "pos": pos, "type": HUNT_PDO_TYPES[ptype],
        "flags": flags, "flag_names": [n for i, n in enumerate(HUNT_FLAGS) if flags & (1 << i)],
        "apdo_ma": apdo_ma, "req_mv": req_mv, "req_ma": req_ma, "cable_ma": cable_ma,
        "authed_ms": authed_ms, "answer_ms": answer_ms, "apdo": apdo, "rdo": rdo})
    return out


def attach_hunt_evidence(link, run_id, rows):
    """Put the firmware's evidence on each refused 6 A hunt row (a FAIL, or the "not unlocked" skip, which is also a refusal the
    firmware recorded) as row["hunt"] (without run_id / count). Read only when such a row exists; a firmware without the
    command, or evidence of another run, attaches nothing."""
    if not any(step_label.is_hunt(s) and (s["result"] == "fail" or s["reason"] == "not unlocked") for s in rows):
        return
    by_index = {s["index"]: s for s in rows}
    try:
        slot, count = 0, 1   # the first reply says how many refused rows the firmware holds
        while slot < count:
            e = charger_hunt(link, slot)
            if e["run_id"] != run_id:
                return
            count = e["count"]
            if e["slot"] is None:
                return
            row = by_index.get(e["step"])
            if row is not None and step_label.is_hunt(row):
                row["hunt"] = {k: v for k, v in e.items() if k not in ("run_id", "count", "slot")}
            slot += 1
    except RemoteError:
        return


VOOC_FAMILY_GROUPS = ("vooc", "svooc", "svooc65")


def attach_svooc_readout(link, result, rows):
    """Put the VOOC-family readout (charger_svooc_cap: the ident the detection heard, the Deep ceiling stage's words) on an
    export as result["svooc"], read only when the plan holds a VOOC-family row. Firmware without the command attaches nothing;
    charger_summary prints it."""
    if not any(s["group"] in VOOC_FAMILY_GROUPS for s in rows):
        return
    try:
        result["svooc"] = charger_svooc_cap(link)
    except (RemoteError, FrameError):
        return


class ResultsChanged(FrameError):
    """The firmware's RAM results moved under an export (a running suite rewrites rows and the revision)."""


# 0x0B req 6..11 (the Deep run's PD spec section, kChargerTestSpec*Req): retired with the Deep spec stage (2026-11-28, the firmware answers
# "no section"); since 2026-12-19 no export asks. An older export's "spec" key still renders (charger_summary._spec_lines).


RESULTS_ATTEMPTS = 4     # whole exports tried before the results are declared unsettled
RESULTS_RETRY_S = 0.3    # pause between exports, so a row boundary can pass


CT_START_REQ, CT_CANCEL_REQ = 4, 5          # 0x0B req [4, flags] START / [5] CANCEL (remote_proto.hpp)
CT_START_CONFIRM, CT_START_ALL_TESTS = 1, 2  # kCtStartConfirm (required) / kCtStartAllTests (the "All tests" preset); bit 2 is retired (was any-list), never reused
CT_STOPPED = ["nothing", "run", "wait", "confirmation", "refusal", "resume"]   # kCtStop* = ChargerTestSession::Stopped
CT_START_FOLLOW_S = 45.0   # the K2's own START wait is <= ~21 s (VBUS 5-10 s, caps 2 s, one Rd re-present) plus the ~0.8 s guard window
CT_START_POLL_S = 0.5
# The same text as raguard::kRefusalText in include/k2/pd/ra_guard.hpp (tools/ct_start.py REFUSAL_TEXT).
CT_GUARD_REFUSAL = ("spoof needs the charger plugged into the K2 directly (top port); "
                    "through a cable the cable itself answers")
# raguard::kPulseRefusalText / kPulseFooter: the Refuse stage's USB-A variant (a port that pulses VBUS with no sink), told apart by
# the footer words the view carries on that stage.
CT_PULSE_REFUSAL = ("the charger is a USB-A port (VBUS pulses with no sink); i"
                    "ts A-to-C cable has no e-marker, so the spoof won't apply")
CT_PULSE_FOOTER = "Skip spoof on USB-A"


def ct_guard_refusal(view):
    """The Refuse stage's message for a remote START: the USB-A variant when the view's footer says so, else the cable one."""
    if view and view.get("message") == CT_PULSE_FOOTER:
        return f"{CT_PULSE_REFUSAL} (use --cable off)"
    return f"{CT_GUARD_REFUSAL} (use --cable off, or put the charger on the top port)"


LIST_WARN_TEXT = ("WARNING: the charger lists other PDOs than its card's last run (another device on the other port "
                  "takes power?); the screen names the change. Going on: the result joins the card as another list")


def charger_test_start(link, all_tests=True):
    """0x0B req [4, flags]: the device's own START after its confirmation (preflight, Ra guard, identity, Rd and the wait
    are the K2's). accepted = the confirm window is open and confirms itself; otherwise the refusal and the VBUS behind it."""
    flags = CT_START_CONFIRM | (CT_START_ALL_TESTS if all_tests else 0)
    try:
        p = link.call(CMD_CHARGER_TEST, bytes([CT_START_REQ, flags])).payload
    except RemoteError as e:
        if e.status == STATUS_BUSY:
            raise FcRefused("START refused: a run, a wait, a resume prompt or a confirmation already holds the test "
                            "(charger-test cancel stops it)") from None
        if e.status not in (STATUS_BAD_LENGTH, STATUS_BAD_ARG):
            raise
        raise FrameError("this firmware has no remote charger-test START (older than the web-ct build); "
                         "use tools/ct_start.py") from None
    if len(p) != 4 or p[0] > 1 or p[1] >= len(TEST_REASONS):
        raise FrameError("invalid charger-test start reply")
    refused = p[0] == 1
    return {"accepted": not refused, "refusal": TEST_REASONS[p[1]] if refused else None,
            "refusal_mv": int.from_bytes(p[2:4], "little")}


def charger_test_cancel(link):
    """0x0B req [5]: the device's own stop (BACK): what it stopped."""
    p = link.call(CMD_CHARGER_TEST, bytes([CT_CANCEL_REQ])).payload
    if len(p) != 1 or p[0] >= len(CT_STOPPED):
        raise FrameError("invalid charger-test cancel reply")
    return {"stopped": CT_STOPPED[p[0]]}


def _ct_poll(fn):
    """One status / view read; None when the K2 is busy bit-banging a handshake and does not answer."""
    try:
        return fn()
    except RemoteTimeout:
        return None


def cmd_charger_test_start(link, a, sleep=time.sleep):
    """Units and cable first (the existing commands), then START, then follow the K2's own stages until the run id goes up
    (started) or the K2 refuses: at once (the preflight), the Ra guard's Refuse stage (closed with CANCEL, as BACK would), or the
    final preflight after the wait (Review again, the run id unchanged: the metadata reason and the footer words say why)."""
    if a.units is not None:
        charger_units(link, parse_units(a.units))
    if a.cable is not None:
        charger_cable(link, parse_cable(a.cable))
    status = lambda: _charger_test_export(link, argparse.Namespace(test_cmd="status"))
    view = lambda: decode_charger_test_view(link.call(CMD_CHARGER_TEST, bytes([3])).payload)
    before = status()["run_id"]
    r = charger_test_start(link, all_tests=not a.keep_selection)
    if not r["accepted"]:
        raise FcRefused(f"START refused: {r['refusal']}" + (f" ({r['refusal_mv']} mV)" if r["refusal_mv"] else ""))
    waited, moved, warned = 0.0, False, False
    while waited < CT_START_FOLLOW_S:
        sleep(CT_START_POLL_S)
        waited += CT_START_POLL_S
        st = _ct_poll(status)
        if st is not None and st["run_id"] != before:
            return {"started": True, "run_id": st["run_id"], "previous_run_id": before}
        v = _ct_poll(view)
        if v is None:
            continue
        if v["stage"] == "refuse":
            charger_test_cancel(link)
            raise FcRefused(ct_guard_refusal(v))
        if v["stage"] == "listwarn" and not warned:   # nothing started yet, the Rd is held: say so, a second START goes past it
            warned = True
            print(LIST_WARN_TEXT, file=sys.stderr)
            charger_test_start(link, all_tests=not a.keep_selection)
            continue
        if v["stage"] == "waiting" or (v["stage"] == "review" and v["confirming"]):
            moved = True
        elif v["stage"] == "review" and moved:
            reason = (_ct_poll(status) or {}).get("reason", "unknown")
            raise FcRefused(f"START did not start a run (run id still {before}): {reason}" +
                            (f"; the K2 says: {v['message']}" if v["message"] else ""))
    raise FrameError(f"START did not start a run in {CT_START_FOLLOW_S:g} s (run id still {before})")


def cmd_charger_test(link, a, sleep=time.sleep):
    if a.test_cmd == "start":
        return cmd_charger_test_start(link, a, sleep=sleep)
    if a.test_cmd == "cancel":
        return charger_test_cancel(link)
    if a.test_cmd == "view":   # the screens as data; firmware without the form answers BadArg / BadLength
        try:
            v = decode_charger_test_view(link.call(CMD_CHARGER_TEST, bytes([3])).payload)
            if (now := read_charger_test_now(link)) is not None:
                v["now"] = now
            return v
        except RemoteError as e:
            if e.status not in (STATUS_BAD_LENGTH, STATUS_BAD_ARG):
                raise
            raise FrameError("this firmware has no charger-test view (older than the shell-parity build); "
                             "use charger-test status or a screenshot") from None
    if a.test_cmd == "status":
        s = _charger_test_export(link, a)
        if (now := read_charger_test_now(link)) is not None:   # `current` is the next row inside an interlude: the screen's words
            s["now"] = now
        return s
    # results / summary read the whole table over many pages: a revision change under the read (Busy from the firmware, or a page
    # that no longer matches) is a moving table, not a failure. Read again, a bounded number of times, then say so.
    for attempt in range(1, RESULTS_ATTEMPTS + 1):
        try:
            return _charger_test_export(link, a)
        except (ResultsChanged, RemoteError) as e:
            if isinstance(e, RemoteError) and not (e.cmd == CMD_CHARGER_TEST and e.status == STATUS_BUSY):
                raise
            if attempt == RESULTS_ATTEMPTS:
                raise ResultsChanged(f"charger-test results kept changing in {RESULTS_ATTEMPTS} reads of {RESULTS_RETRY_S} s apart "
                                     f"(last: {e}); retry results when the run is between rows") from e
            sleep(RESULTS_RETRY_S)


def _charger_test_export(link, a):
    try:
        response = link.call(CMD_CHARGER_TEST, b"\x02")
    except RemoteError as e:
        if e.status not in (STATUS_BAD_LENGTH, STATUS_BAD_ARG):
            raise
        response = link.call(CMD_CHARGER_TEST)
    meta = decode_charger_test(response.payload)
    query = b"\x02" if meta["schema"] == 2 else b""
    if meta["start"] or meta["count"]:
        raise FrameError("charger-test metadata contains rows")
    result = {k: v for k, v in meta.items() if k not in ("start", "count") and (k != "cursor" or a.test_cmd == "status")}
    if a.test_cmd == "status":
        return result
    rows, warnings = [], []
    while len(rows) < meta["total"]:
        req = query + struct.pack("<BII", len(rows), meta["run_id"], meta["revision"])
        page = decode_charger_test(link.call(CMD_CHARGER_TEST, req).payload)
        if (any(page[k] != meta[k] for k in meta if k not in ("start", "count", "steps", "cursor")) or
                page["start"] != len(rows) or page["count"] != min(1 if query else 2, meta["total"] - len(rows))):
            raise ResultsChanged("charger-test results changed or page did not advance; retry results")
        rows.extend(page["steps"])
        warnings.extend(page.get("warnings", []))
    mark_mi_flags(rows)
    end = decode_charger_test(link.call(CMD_CHARGER_TEST, query).payload)
    if end != meta:
        raise ResultsChanged("charger-test results changed during export; retry results")
    attach_hunt_evidence(link, meta["run_id"], rows)   # read after the export proved stable; the evidence is not part of that check
    attach_svooc_readout(link, result, rows)
    result["steps"] = rows
    if top := charger_summary.qc3_top_mv(rows):   # QC3's measured maximum (the K2 and web Results read the same)
        result["qc3_max_mv"] = top
    if warnings:
        result["warnings"] = warnings
    if a.test_cmd == "summary" and not getattr(a, "json", False):
        result["_summary"] = True
    if a.out:
        Path(a.out).write_text(json.dumps(result, indent=2) + "\n")
    return result


BUSY_POLL_S = 0.02      # retry step while the firmware still plays the previous virtual press
BUSY_MARGIN_S = 0.5     # grace on top of the press time the previous request may have asked for
RING_WAIT_S = 4.0       # the ring overlay: 0.7 s after the last key, 2 s when it says why its page is kept out
RING_POLL_S = 0.05
ACTION_TIMEOUT_S = 15.0  # an action's answer (an old firmware blocked in its e-marker scan) and the stepped read's wait


def cmd_press(link, a, sleep=time.sleep):
    ms = a.ms if a.ms else (LONG_PRESS_MS if a.long else SHORT_PRESS_MS)
    if not 30 <= ms <= 10000:
        raise SystemExit("press duration must be 30..10000 ms")
    # A previous press of the same button answers Busy until it ends; scripts press back to back,
    # so wait for it (at most one press time plus a margin) instead of failing.
    waited, limit = 0.0, ms / 1000 + BUSY_MARGIN_S
    while True:
        try:
            link.call(CMD_BUTTON, bytes([BUTTONS[a.button]]) + ms.to_bytes(2, "little"))
            break
        except RemoteError as e:
            if e.status != STATUS_BUSY or waited >= limit:
                raise
            sleep(BUSY_POLL_S)
            waited += BUSY_POLL_S
    out = {"button": a.button, "ms": ms}
    # In the ring, plus and minus move an overlay and its page opens after a pause. The command line waits for that, so the next
    # command finds the page open; a library caller (no `no_wait` in its arguments) reads the state itself.
    if a.button in ("plus", "minus") and not getattr(a, "no_wait", True):
        sleep(ms / 1000 + RING_POLL_S)
        waited = 0.0
        while (s := _state_part(link, 1, decode_session)) and s["ring_target"]:
            if waited >= RING_WAIT_S:
                out["ring_target"] = s["ring_target"]   # still up: another key is held or pressed
                break
            sleep(RING_POLL_S)
            waited += RING_POLL_S
    return out


def cmd_state(link, a):
    out = decode_state(link.call(CMD_GET_STATE).payload)
    if getattr(a, "json", False):
        try:   # older firmware has no APPLE_READ: the fields stay absent
            out["source"] = {"apple": _apple_read_all(link)}
        except (RemoteError, FrameError):
            pass
        session = _state_part(link, 1, decode_session)
        if session is not None:
            out.update(session)
        diag = _state_part(link, 2, decode_diag)
        if diag is not None:
            out["diag"] = diag
        keys = _state_part(link, 3, decode_keys)
        if keys is not None:
            out["keys"] = keys
        cal = _state_part(link, 4, decode_calibration)
        if cal is not None:
            out["cal"] = cal
        try:   # the port's cable rides the trigger snapshot
            pd = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
            out.update({"cable": pd["cable"], "cable_asked": pd["cable_asked"]})
        except (RemoteError, FrameError):
            pass
    return out


def cmd_info(link, a):
    """Firmware and hardware information (ping), plus the boot-time settings EEPROM calibration status."""
    r = {**cmd_ping(link, a), "cal": decode_calibration(link.call(CMD_GET_STATE, bytes([4])).payload)}
    try:   # the PLL source rides in the power readout (older firmware: 18 bytes, no clock fields)
        pw = decode_power(link.call(CMD_POWER, b"").payload)
        if "clock_src" in pw:
            r["clock_src"], r["hext_wait"] = pw["clock_src"], pw["hext_wait"]
    except (RemoteError, FrameError):
        pass
    return r


def _state_part(link, part, decode):
    """One GET_STATE part, decoded. Older firmware answers BadLength / BadArg to a part byte: None, the fields stay absent.
    Any other refusal and a malformed reply are real errors."""
    try:
        return decode(link.call(CMD_GET_STATE, bytes([part])).payload)
    except RemoteError as e:
        if e.status not in (STATUS_BAD_LENGTH, STATUS_BAD_ARG):
            raise
        return None


def _link_fields(link, keys):
    """stale / age_s style fields from GET_STATE (older firmware: none)."""
    try:
        st = decode_state(link.call(CMD_GET_STATE).payload)
    except (RemoteError, FrameError):
        return {}
    return {k: st[k] for k in keys if k in st}


def _epr_list(link, live):
    """The EPR list beside the live one, as the K2's Offers page and the dashboard show it: DEBUG_EPR_INFO op 0 (status only,
    never asks). None on older firmware or while the live list is the EPR one (EPR mode: positions 8+ are in pdos already)."""
    if len(live) > 7:
        return None
    try:
        e = decode_epr_info(link.call(CMD_DEBUG_EPR_INFO, bytes([0])).payload)
    except RemoteError:
        return None
    words = e["raw"]
    pdos = [{"pos": k + 1, "raw": w, "text": _raw_pdo_summary(w)} for k, w in enumerate(words) if k >= 7 and w]
    # listed: EPR offers heard in SPR mode (EPR_Get_Source_Cap answered); a refused or unread ask has none.
    # held: the live list is gone (a run's re-attach), these are the ones the K2's Offers page still shows
    held = e["held"] and bool(pdos)
    return {"state": e["state"], "listed": bool(pdos) and not held, "held": held, "num_pdos": e["num_pdos"], "pdos": pdos}


def cmd_pdos(link, a):
    head, first = decode_pdo(link.call(CMD_GET_PDOS, bytes([0])).payload)
    pdos = [first] if first else []
    for i in range(1, head["num_pdos"]):
        pdos.append(decode_pdo(link.call(CMD_GET_PDOS, bytes([i])).payload)[1])
    epr = _epr_list(link, pdos)
    if epr and not pdos and not epr["held"]:
        epr = None   # no list at all: nothing to say beside it
    return {**head, "pdos": pdos, **({"epr_list": epr} if epr else {}), **_link_fields(link, ("stale", "waiting", "age_s", "inline"))}


EM_ERRS = ["Ok", "Full", "Invalid", "NotFound", "Flash", "Exists", "Inline", "Busy"]


class EmLibFailed(Exception):
    pass


# What an err byte means for one op: save has no cable record to take when none was read (2026-11-15: a bare traceback)
EM_HINTS = {("save", 2): "no cable read to save (read the cable first)", ("export", 3): "no such cable (emarker list)"}


def _emlib(link, payload, what):
    p = link.call(CMD_EM_LIB, bytes(payload)).payload
    _need(p, 1, what)
    if p[0]:
        e = EM_ERRS[p[0]] if p[0] < len(EM_ERRS) else str(p[0])
        raise EmLibFailed(f"emarker {what}: {EM_HINTS.get((what, p[0]), e)}")
    return p


def _em_get(link, seq):
    p = _emlib(link, [1, seq & 255, seq >> 8], "get")
    _need(p, 31, "emarker get")
    return {"seq": int.from_bytes(p[1:3], "little"), "name": _cstr(p[3:27]),
            "vid": int.from_bytes(p[27:29], "little"), "pid": int.from_bytes(p[29:31], "little")}


def _em_status(p):
    _need(p, 8, "emarker spoof")
    return {"active": bool(p[1]), "requests": int.from_bytes(p[2:4], "little"),
            "replies": int.from_bytes(p[4:6], "little"), "seq": int.from_bytes(p[6:8], "little"),
            "builtin": p[8] - 1 if len(p) > 8 and p[8] else None}   # byte 8: built-in id + 1 (older firmware: absent)


# ---- a saved cable's record as the k2-emarker document (docs/features/EMARKER_JSON.md) ----
# The stored record: "K2E1"/"K2E2", number u16, revision u16, name(24), the 66-byte e-marker record, then for K2E2 the
# quirk block (flags, unmatched, count, 52-byte rows). The cable fields follow pd::parse_emarker and emname::make; the
# golden vectors of tests/fixtures hold this to the firmware's emjson::render().
CABLE_SPEEDS = {1: "USB 3.2 Gen1 (5G)", 2: "USB 3.2 Gen2 (10G)", 3: "USB4 Gen3 (40G)", 4: "USB4 Gen4 (80G)"}
CABLE_LATENCY = {1: "<10 ns (~1 m)", 2: "10-20 ns (~2 m)", 3: "20-30 ns (~3 m)", 4: "30-40 ns (~4 m)", 5: "40-50 ns (~5 m)",
                 6: "50-60 ns (~6 m)", 7: "60-70 ns (~7 m)", 8: ">70 ns"}
ACTIVE_LATENCY = {8: "1000 ns (~100 m)", 9: "2000 ns (~200 m)", 10: "3000 ns (~300 m)"}
AUTO_NAME_SPEED = {1: "USB3.2G1", 2: "USB3.2G2", 3: "USB4G3", 4: "USB4G4"}
AUTO_NAME_MAX = 24
QUIRK_ROW_LEN, QUIRK_HEAD_LEN, SVDM_HDR_MASK = 52, 3, 0xFFFF80DF


def _cable_fields(vdos, pd_rev):
    """What pd::parse_emarker reads from the five stored VDOs."""
    svdm2 = bool(vdos[0] >> 13 & 3)
    idh, cert, product, c = vdos[1:]
    vid, kind = idh & 0xFFFF, idh >> 27 & 7
    active = kind == 4
    max_v, max_a, epr, speed, latency, vconn = 20, 3, False, "USB 2.0 (480M)", "n/a", False
    if kind in (3, 4):
        max_v = 50 if svdm2 and c >> 9 & 3 == 3 else 20
        max_a = 5 if c >> 5 & 3 == 2 else 3
        version = c >> 21 & 7 if svdm2 else 0
        bit17 = svdm2 and bool(c >> 17 & 1) and (version == 3 and bool(c >> 4 & 1) if active else version == 0)
        epr = bit17 and max_a == 5 and max_v == 50
        code = min(c & 7, 4 if svdm2 and (not active or version >= 3) else 2)
        speed = "Thunderbolt (40G)" if vid == 0x8087 and code >= 2 else CABLE_SPEEDS.get(code, speed)
        lat = c >> 13 & 0xF
        latency = (ACTIVE_LATENCY.get(lat) if active else None) or CABLE_LATENCY.get(lat, "n/a")
        vconn = bool(c >> 11 & 3)
    max_w = 60 if max_a < 5 else 240 if max_v >= 48 else 100
    return {"vid": f"0x{vid:04X}", "vendor": report_card.BRANDS.get(vid) or "Unknown", "pid": f"0x{product >> 16:04X}",
            "xid": f"0x{cert:08X}", "type": "active" if active else "passive", "speed": speed, "current_a": max_a,
            "max_v": max_v, "max_w": max_w, "latency": latency, "vconn_required": vconn, "epr": epr, "pd_rev": pd_rev,
            "vdos": [f"0x{v:08X}" for v in vdos]}


def _cable_auto_name(vdos, max_w):
    """emname::make(): "<brand> <W>W", or "0xVVVV-<speed>-<W>W" for a vendor the table lacks."""
    vid = vdos[1] & 0xFFFF
    brand = report_card.BRANDS.get(vid)
    watts = f"{max_w}W"
    if brand:
        return f"{brand[:AUTO_NAME_MAX - 1 - len(watts)].rstrip(' ')} {watts}"
    mfg = f"0x{vid:04X}" if vid not in (0, 0xFFFF) else "Cable"
    speed = AUTO_NAME_SPEED.get(vdos[4] & 7, "USB2")
    return f"{mfg[:AUTO_NAME_MAX - 2 - len(speed) - len(watts)]}-{speed}-{watts}"


def _cable_full_read(block):
    """The quirk rows that answer discovery as a full read (the shape of decode_cable_full); None without any."""
    rows = []
    for i in range(min(block[2], (len(block) - QUIRK_HEAD_LEN) // QUIRK_ROW_LEN)):
        o = QUIRK_HEAD_LEN + i * QUIRK_ROW_LEN
        sop, kind, nreq, nrep = block[o:o + 4]
        w = struct.unpack_from("<12I", block, o + 4)
        if kind == 0 and nreq == 0 and w[1] == SVDM_HDR_MASK and w[0] & 0x8000:
            rows.append((sop, w[0] >> 16, w[0] & 0x1F, list(w[6:6 + nrep])))
    plugs = {1: {"svids_ack": False, "svids": []}, 2: {"svids_ack": False, "svids": []}}
    ident = None
    for sop, svid, cmd, words in rows:
        if svid == 0xFF00 and cmd == 2:
            plug = plugs[1 if sop & 1 else 2]
            plug["svids_ack"] = True
            for s in [h for word in words for h in (word >> 16, word & 0xFFFF)]:
                if not s:
                    break
                plug["svids"].append(_svid_entry(s, False, 0))
        elif sop == 2 and svid == 0xFF00 and cmd == 1:
            ident = words
    for sop, svid, cmd, words in rows:
        svids = plugs[1 if sop & 1 else 2]["svids"]
        for i, e in enumerate(svids):
            if cmd == 3 and e["svid"] == svid:
                svids[i] = _svid_entry(svid, True, words[0] if words else 0)
    second = ident is not None or plugs[2]["svids_ack"]
    if not (plugs[1]["svids_ack"] or second):
        return None
    out = {"sop1": plugs[1]}
    if second:
        out["sop2"] = {"id_ack": ident is not None, "id_vdos": ident or [], **plugs[2]}
    return out


def cable_document(rec):
    """The k2-emarker document of a stored record; "quirks" and "full_read" only for a record that has them."""
    if len(rec) < 98 or rec[:4] not in (b"K2E1", b"K2E2"):
        raise EmLibFailed("emarker export: not a saved cable record")
    seq, revision = struct.unpack_from("<HH", rec, 4)
    name = "".join(chr(c) if 0x20 <= c <= 0x7E and c not in (0x22, 0x5C) else "?" for c in rec[8:32].split(b"\0")[0])
    emrec, block = rec[32:98], rec[98:]
    vdos = list(struct.unpack_from("<5I", emrec, 21))
    cable = _cable_fields(vdos, emrec[20])
    doc = {"format": "k2-emarker", "version": 1, "id": seq, "revision": revision, "name": name,
           "auto_name": _cable_auto_name(vdos, cable["max_w"]), "record": emrec.hex().upper(), "cable": cable}
    if len(block) >= QUIRK_HEAD_LEN:
        doc["quirks"] = block.hex().upper()
        full = _cable_full_read(block)
        if full:
            doc["full_read"] = full
    return doc


def _em_record(link, seq):
    """A saved cable's stored record, read a response at a time."""
    rec, total = b"", None
    while total is None or len(rec) < total:
        try:
            p = _emlib(link, [8, seq & 255, seq >> 8, len(rec) & 255, len(rec) >> 8], "export")
        except RemoteError as e:
            if e.status != STATUS_BAD_ARG:
                raise
            raise EmLibFailed("emarker export: this K2 cannot send a saved record (update the firmware)") from e
        _need(p, 4, "emarker export")
        total = int.from_bytes(p[1:3], "little")
        rec += p[3:]
    return rec[:total]


# ---- emarker learn / unmatched (k2/pd/emk_learn.hpp wire forms) ----
EM_LEARN_STATUS, EM_LEARN_RUN, EM_LEARN_ENTRY, EM_LEARN_SAVE, EM_UNMATCHED = 0, 1, 2, 3, 7
EM_SEEN_TOTALS = 255
LEARN_TIMEOUT_S = 10.0   # the K2 blocks for the VCONN scan, every probe and (with --sweep) up to ~2 s of silent ones
LEARN_OUTCOMES = ["none", "learned", "no-identity", "aborted", "acked-no-answer"]
LEARN_STEPS = ["identity", "svids", "modes", "seed", "sweep"]
UNMATCHED_POLICIES = ["ignore", "nak", "not-supported"]
VDM_TYPES = ["REQ", "ACK", "NAK", "BUSY"]


RAW_CMD = 0xFF            # the cmd byte that marks a raw seed on the wire (k2/pd/emk_learn.hpp kRawCmd)
LEARN_MAX_SEEDS = 4
LEARN_MAX_VDOS = 6        # a PD message carries 7 data objects: the VDM header plus 6
LEARN_OPTIONS_MAX = 57    # one request frame: 59 payload bytes less the op and the sub-op


class _SeedAction(argparse.Action):
    """--seed / --seed-raw share one list so the run sends the seeds in the order they were typed."""

    def __call__(self, parser, namespace, values, option_string=None):
        items = list(getattr(namespace, self.dest, None) or [])
        items.append(("raw:" if self.const == "raw" else "") + values)
        setattr(namespace, self.dest, items)


def parse_seed(text):
    """'22D9:31' or '22D9:31:0x12345678[:0x...]' -> (svid, cmd, [vdo, ...]). SVID and VDOs are hex, the command decimal."""
    parts = text.split(":")
    try:
        svid, cmd = int(parts[0], 16), int(parts[1], 10)
        vdos = [int(v, 16) for v in parts[2:]]
    except (ValueError, IndexError):
        raise FcRefused(f"seed {text!r}: expected SVID:CMD[:VDO...] (SVID and VDOs in hex, CMD 0..31)") from None
    if not (0 <= svid <= 0xFFFF and 0 <= cmd <= 31 and len(vdos) <= LEARN_MAX_VDOS and all(0 <= v <= 0xFFFFFFFF for v in vdos)):
        raise FcRefused(f"seed {text!r}: SVID 16 bit, CMD 0..31, at most {LEARN_MAX_VDOS} 32-bit VDOs")
    return svid, cmd, vdos


def parse_seed_raw(text):
    """'22D9A11F[:VDO...]' -> (hdr >> 16, RAW_CMD, [vdo, ...], hdr & 0xFFFF): the exact 32-bit VDM header word, then up to
    six data objects, all hex."""
    parts = text.split(":")
    try:
        hdr = int(parts[0], 16)
        vdos = [int(v, 16) for v in parts[1:]]
    except ValueError:
        raise FcRefused(f"raw seed {text!r}: expected HEADER[:VDO...] (32-bit hex words)") from None
    if not (0 <= hdr <= 0xFFFFFFFF and len(vdos) <= LEARN_MAX_VDOS and all(0 <= v <= 0xFFFFFFFF for v in vdos)):
        raise FcRefused(f"raw seed {text!r}: a 32-bit header and at most {LEARN_MAX_VDOS} 32-bit VDOs")
    return hdr >> 16, RAW_CMD, vdos, hdr & 0xFFFF


def parse_any_seed(text):
    """A --seed value as typed, or one --seed-raw value stored with the 'raw:' prefix."""
    return parse_seed_raw(text[4:]) if text.startswith("raw:") else parse_seed(text)


def encode_learn_options(seeds, sweep=False, confirm=False):
    """Options bytes of the learn run request: [flags, nseeds, seed * nseeds]. A structured seed is
    (svid u16, cmd, nvdo, vdo u32 * nvdo); a raw one (parse_seed_raw) is (hdr hi u16, 0xFF, nvdo, hdr lo u16, vdos)."""
    if len(seeds) > LEARN_MAX_SEEDS:
        raise FcRefused(f"at most {LEARN_MAX_SEEDS} seeds")
    out = bytearray([(1 if sweep else 0) | (2 if confirm else 0), len(seeds)])
    for seed in seeds:
        svid, cmd, vdos = seed[:3]
        out += struct.pack("<HBB", svid, cmd, len(vdos))
        if cmd == RAW_CMD:
            out += struct.pack("<H", seed[3])
        for v in vdos:
            out += struct.pack("<I", v)
    if len(out) - 2 > LEARN_OPTIONS_MAX:
        raise FcRefused(f"the seeds take {len(out) - 2} bytes, one request frame carries {LEARN_OPTIONS_MAX} "
                        "(one full raw seed fits; run the others separately)")
    return bytes(out)


def decode_learn_summary(p):
    _need(p, 13, "emarker learn")   # 17 bytes with the answered tail, 19 with the read tail, 20 with the pull-down verdict
    return {**decode_answered(p[13:17]), **decode_read(p[17:19]), **decode_pull_down(p[19:20]), "outcome": LEARN_OUTCOMES[p[1]] if p[1] < len(LEARN_OUTCOMES) else str(p[1]), "svids": p[2], "probes": p[3],
            "silent": p[4], "truncated": bool(p[5] & 1), "log_full": bool(p[5] & 2), "entries": p[6], "rows": p[7],
            "unmatched_policy": UNMATCHED_POLICIES[p[8]] if p[8] < len(UNMATCHED_POLICIES) else str(p[8]),
            "vid": int.from_bytes(p[9:11], "little"), "pid": int.from_bytes(p[11:13], "little")}


def _words(p, at, n):
    return [struct.unpack_from("<I", p, at + 4 * i)[0] for i in range(n)]


def decode_learn_entry(p):
    """[err, i, step, spec_rev, req_n, got, rep_n, reply header u16, request words, reply words]."""
    _need(p, 9, "emarker learn entry")
    req_n, rep_n = p[4], p[6]
    _need(p, 9 + 4 * (req_n + rep_n), "emarker learn entry")
    return {"i": p[1], "step": LEARN_STEPS[p[2]] if p[2] < len(LEARN_STEPS) else str(p[2]), "spec_rev": p[3],
            "got": bool(p[5]), "reply_header": int.from_bytes(p[7:9], "little"),
            "request": _words(p, 9, req_n), "reply": _words(p, 9 + 4 * req_n, rep_n)}


def decode_unmatched(p):
    """Totals form [err, total u16, held]; an entry adds sop, n, header u16 and the words."""
    _need(p, 4, "emarker unmatched")
    out = {"total": int.from_bytes(p[1:3], "little"), "held": p[3]}
    if len(p) > 4:
        _need(p, 8 + 4 * p[5], "emarker unmatched")
        out.update({"sop": "SOP'" if p[4] == 1 else "SOP''" if p[4] == 2 else str(p[4]),
                    "header": int.from_bytes(p[6:8], "little"), "words": _words(p, 8, p[5])})
    return out


def _learn_call(link, payload, what):
    p = link.call(CMD_EM_LIB, bytes(payload)).payload
    _need(p, 1, what)
    if p[0]:   # every learn / unmatched answer starts with err (0 = Ok); a refusal is the lone err byte
        e = EM_ERRS[p[0]] if p[0] < len(EM_ERRS) else str(p[0])
        raise EmLibFailed(f"emarker {what}: {e}")
    return p


def _learn_entry(link, i):
    """One transcript entry. A request of 7 words plus a reply of 7 does not fit one response frame, so the K2 sends the
    header with as many words as fit and the rest from the word index asked for in [6, 2, i, first]."""
    p = _learn_call(link, [6, EM_LEARN_ENTRY, i], "learn entry")
    _need(p, 9, "emarker learn entry")
    total, head, words = p[4] + p[6], p[:9], p[9:]
    while len(words) < 4 * total:
        more = _learn_call(link, [6, EM_LEARN_ENTRY, i, len(words) // 4], "learn entry")[9:]
        if len(more) < 4:
            raise EmLibFailed(f"emarker learn entry {i}: the K2 sent {len(words) // 4} of {total} words")
        words += more
    return decode_learn_entry(head + words[:4 * total])


def _learn_entries(link, summary):
    return [_learn_entry(link, i) for i in range(summary["entries"])]


def cmd_emlearn(link, a):
    """Run (or read back) an e-marker learn: the cable in the BOTTOM port is powered and asked what a source asks."""
    if a.em_cmd == "learned":
        s = decode_learn_summary(_learn_call(link, [6, EM_LEARN_STATUS], "learn status"))
        return {"emlib": "learn", "ran": False, "summary": s, "entries": _learn_entries(link, s)}
    seeds = [parse_any_seed(t) for t in a.seed]
    opts = encode_learn_options(seeds, a.sweep, a.confirm)
    saved, link.timeout_s = getattr(link, "timeout_s", None), max(getattr(link, "timeout_s", 0) or 0, LEARN_TIMEOUT_S)
    try:
        s = decode_learn_summary(_learn_call(link, [6, EM_LEARN_RUN] + list(opts), "learn"))
    finally:
        if saved is not None:
            link.timeout_s = saved
    r = {"emlib": "learn", "ran": True, "summary": s, "entries": _learn_entries(link, s)}
    if a.save:
        if s["outcome"] != "learned":
            raise FcRefused(f"nothing to save: the run ended {s['outcome']}")
        p = _learn_call(link, [6, EM_LEARN_SAVE], "learn save")
        _need(p, 4, "emarker learn save")
        r["saved"] = {"seq": int.from_bytes(p[1:3], "little"), "existed": bool(p[3])}
    return r


def cmd_emunmatched(link, a):
    p = _learn_call(link, [EM_UNMATCHED, EM_SEEN_TOTALS], "unmatched")
    t = decode_unmatched(p)
    entries = []
    for i in range(t["held"]):
        entries.append(decode_unmatched(_learn_call(link, [EM_UNMATCHED, i], "unmatched")))
    return {"emlib": "unmatched", **t, "entries": entries}


def _words_text(ws):
    return " ".join(f"0x{w:08X}" for w in ws) if ws else "-"


def _learn_entry_text(e):
    req = e["request"]
    line = f"  #{e['i']:<2} {e['step']:<8} pd{'3' if e['spec_rev'] == 2 else '2'} req {_words_text(req)}  "
    if not e["got"]:
        return line + "-> (silent)"
    h = e["reply_header"]
    if e["reply"]:
        w0 = e["reply"][0]
        kind = VDM_TYPES[(w0 >> 6) & 3] if w0 & 0x8000 else "unstructured"
        return line + f"-> {kind} hdr=0x{h:04X} {_words_text(e['reply'])}"
    return line + f"-> control type {h & 0x1F} (hdr=0x{h:04X})"


def render_learn(r):
    s = r["summary"]
    if s["outcome"] == "none":
        return "no learn run yet"
    lines = [f"learn {s['outcome']}: {_vid_pid(s['vid'], s['pid'])} svids={s['svids']} probes={s['probes']} "
             f"silent={s['silent']} rows={s['rows']} unmatched={s['unmatched_policy']}"
             + (" TRUNCATED (more answers than rows)" if s["truncated"] else "")
             + (" (transcript full)" if s["log_full"] else "")]
    if answered_line(s):
        lines.append("  " + answered_line(s))
    if read_line(s):
        lines.append("  " + read_line(s))
    if pull_down_line(s):
        lines.append("  " + pull_down_line(s))
    lines += [_learn_entry_text(e) for e in r["entries"]]
    if r.get("saved"):
        lines.append(f"saved as id {r['saved']['seq']}" + (" (already saved)" if r["saved"]["existed"] else ""))
    return "\n".join(lines)


def render_unmatched(r):
    lines = [f"unmatched requests: {r['total']} seen, last {r['held']} held (newest first)"]
    for e in r["entries"]:
        lines.append(f"  {e['sop']} hdr=0x{e['header']:04X} {_words_text(e['words'])}")
    return "\n".join(lines)


CARD_ERRS = ["Ok", "Invalid", "NotFound", "Flash", "Full", "Busy"]
CARD_CHUNK = 48
# The newest payload the card store sends is the v10 one, 250 bytes (report_card.py owns the layout:
# 214 in v9, 198 in v8, ...; offset 214 is the deep-sweep summary). Deriving the chunk count from it keeps
# this reader from ever lagging the format again; the short last chunk still ends the read, so an older
# firmware's fewer chunks work too.
CARD_CHUNKS = (report_card.PAYLOAD_V10 + CARD_CHUNK - 1) // CARD_CHUNK   # 6: v10 250 B (v9 214 B was 5, v8 198 B was 5)


class CardsFailed(Exception):
    pass


def _cards(link, payload, what):
    p = link.call(CMD_CARDS, bytes(payload)).payload
    _need(p, 1, what)
    if p[0]:
        e = CARD_ERRS[p[0]] if p[0] < len(CARD_ERRS) else str(p[0])
        raise CardsFailed(f"cards {what}: {e}" + (" (a protocol scan is running)" if e == "Busy" else ""))
    return p


def _card_numbers(link):
    out = []
    every = True   # flags bit0: every list of a charger; an older K2 refuses the third byte (BadLength) and lists one card per charger
    while True:
        try:
            p = _cards(link, [0, len(out)] + ([1] if every else []), "list")
        except RemoteError as e:
            if not every or e.status != STATUS_BAD_LENGTH:
                raise
            every = False
            continue
        _need(p, 3, "cards list")
        total, n = p[1], p[2]
        _need(p, 3 + 2 * n, "cards list")
        out += [int.from_bytes(p[3 + 2 * i:5 + 2 * i], "little") for i in range(n)]
        if n == 0 or len(out) >= total:
            return out


def _card_get(link, no):
    raw = b""
    for k in range(CARD_CHUNKS):
        p = _cards(link, [1, no & 255, no >> 8, k], "get")
        _need(p, 2, "cards get")
        raw += bytes(p[2:])
        if len(p) - 2 < CARD_CHUNK:   # a short chunk is the last one: an older firmware has fewer chunks than CARD_CHUNKS
            break
    try:
        return report_card.decode(raw)
    except report_card.BadCard as e:
        raise CardsFailed(f"cards get: {e}") from None


CARD_CLS = ("plain", "5A", "Xiaomi", "OnePlus", "Lenovo")   # report_card list_tag.hpp cable classes
CARD_LIST_MAX = 11   # pd::kMaxPdos: a list sidecar holds a whole EPR list (1-7 SPR, empty slots included, 8-11 EPR)


def _card_tag(link, no):
    """The card's PDO-list sidecar (op 6), None for a card without one or an older firmware (its card list is one entry per charger)."""
    try:
        p = _cards(link, [6, no & 255, no >> 8], "tag")
    except CardsFailed:
        return None
    except RemoteError as e:
        if e.status in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
            return None
        raise
    if len(p) < 14 or p[2] > CARD_LIST_MAX or len(p) < 14 + 4 * p[2]:
        return None
    n = p[2]
    return {"cls": CARD_CLS[p[1]] if p[1] < len(CARD_CLS) else str(p[1]), "n": n, "fp": int.from_bytes(p[4:8], "little"),
            "sid": int.from_bytes(p[8:12], "little"), "w": int.from_bytes(p[12:14], "little"),
            "pdos": [int.from_bytes(p[14 + 4 * i:18 + 4 * i], "little") for i in range(n)],
            **({"listed": True} if n > 7 and p[3] & 1 else {}),   # the EPR list heard in SPR mode only (list_tag.hpp header byte 3); absent = entered
            **({"merged": True} if p[3] & 2 else {})}   # joined its charger by cards merge (byte 3 bit 1)


def _card_prov(link, no, part):
    """CARDS op 8: the provenance of the card's charger test (part 0) or PD Spec section (part 1), report_card.decode_prov; None when that
    part has none (an older save, no section) or the firmware predates the op."""
    try:
        p = _cards(link, [8, no & 255, no >> 8, part], "prov")
    except CardsFailed:
        return None
    except RemoteError as e:
        if e.status in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
            return None
        raise
    if len(p) < 1 + report_card.PROV_BYTES:
        return None
    return report_card.decode_prov(p[1:1 + report_card.PROV_BYTES], p[1 + report_card.PROV_BYTES:].decode("ascii", "replace"))


def _card_ident(link, no):
    """CARDS op 9: the charger's Discover Identity of the card's test (report_card.decode_ident); None for a card saved without one
    or firmware that predates the op."""
    try:
        p = _cards(link, [9, no & 255, no >> 8], "ident")
    except CardsFailed:
        return None
    except RemoteError as e:
        if e.status in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
            return None
        raise
    return report_card.decode_ident(p[1:1 + report_card.IDENT_BYTES]) if len(p) >= 1 + report_card.IDENT_BYTES else None


def _card_with_tag(link, no):
    c = _card_get(link, no)
    t = _card_tag(link, no)
    if t:
        c["list"] = t
    # what the results were made with: the charger test's build and cable, and the PD Spec section's own (None: no section, or older)
    pv = _card_prov(link, no, 0)
    c["fw_hash"] = c.get("fw")   # the card's own build id (the commit token); "fw" is the whole version when the save recorded it
    c["fw"] = pv["fw"] if pv else None
    c["cable_seen"] = pv["cable_seen"] if pv else None
    c["pd_spec"] = _card_prov(link, no, 1)
    c["identity"] = _card_ident(link, no)   # the charger's Discover Identity (None: an older save)
    return c


def _card_steps_blob(link, no):
    raw = bytearray()
    k = 0
    while True:
        try:
            p = _cards(link, [5, no & 255, no >> 8, k], "steps")
        except CardsFailed:
            return None if k == 0 else bytes(raw)
        _need(p, 2, "cards steps")
        raw.extend(p[2:])
        if len(raw) >= 2:
            nbits = int.from_bytes(raw[:2], "little")
            if len(raw) >= 2 + (nbits + 7) // 8:
                return bytes(raw[:2 + (nbits + 7) // 8])
        if len(p) - 2 < CARD_CHUNK:
            return bytes(raw)
        k += 1


def _card_steps(link, no):
    blob = _card_steps_blob(link, no)
    return None if blob is None else report_card.decode_steps(blob)


def _card_deep_raw(link, no):
    """CARDS op 7 (1.4 on): the card's Deep block, chunk by chunk as op 5; None when the card has none (NotFound) or the firmware
    predates the op (BadArg)."""
    raw = bytearray()
    k = 0
    while True:
        try:
            p = _cards(link, [7, no & 255, no >> 8, k], "deep")
        except (CardsFailed, RemoteError) as e:
            if isinstance(e, RemoteError) and e.status == STATUS_BUSY:
                raise   # a run holds the store: not "no Deep block"
            return bytes(raw) if k else None
        _need(p, 2, "cards deep")
        raw.extend(p[2:])
        if len(raw) >= 2:
            nbits = int.from_bytes(raw[:2], "little")
            if len(raw) >= 2 + (nbits + 7) // 8:
                return bytes(raw[:2 + (nbits + 7) // 8])
        if len(p) - 2 < CARD_CHUNK:
            return bytes(raw)
        k += 1


def _card_deep(link, no):
    blob = _card_deep_raw(link, no)
    if blob is None:
        return None
    try:
        return report_card.decode_deep(blob, _card_get(link, no).get("ranges", ()))
    except report_card.BadCard as e:
        raise CardsFailed(f"cards deep: {e}") from None


IDENT_WORDS = {"ack": "answered", "nak": "NAK", "busy": "BUSY", "not-supported": "Not_Supported", "reject": "Reject", "wait": "Wait",
               "no-reply": "no reply", "tx-fail": "not delivered (no GoodCRC)", "reset": "charger reset during the query",
               "stopped": "cut short by the run", "not-asked": "not asked", "resumed": "not asked (resumed run)"}


def _real(vid):
    return vid not in (None, 0, 0xFFFF)   # pd::real_vid: a placeholder is no identity, never printed


def _ids(vid, pid):
    return f"{vid:04X}:{pid:04X}" if _real(vid) else "none"


def _vid_pid(vid, pid):
    return f"vid=0x{vid:04X} pid=0x{pid:04X}" if _real(vid) else "vid=none pid=none"


def ident_line(ident):
    """One line for a card's charger identity: "2B01:0020 (VENDOR) XID 291 bcd 0100, power brick" or the outcome; None when the
    card has no record (an older save)."""
    if not ident:
        return None
    if ident["outcome"] != "ack":
        return "identity: " + IDENT_WORDS.get(ident["outcome"], ident["outcome"])
    if ident["vid"] is None:
        return "identity: answered, no VDOs"
    s = "identity: no VID"
    if _real(ident["vid"]):
        s = f"identity: {ident['vid']:04X}"
        if ident["pid"] is not None:
            s += f":{ident['pid']:04X}"
        if report_card.BRANDS.get(ident["vid"]):
            s += f" ({report_card.BRANDS[ident['vid']]})"
    if ident["xid"] is not None:
        s += f", XID {ident['xid']}" if ident["xid"] else ", no XID (not certified)"
    if ident["bcd"] is not None:
        s += f", bcdDevice {ident['bcd']:04X}"
    kinds = [k for k in (ident["dfp"], ident["ufp"]) if k]
    return s + (", " + " / ".join(kinds) if kinds else "")


def _prov_lines(card):
    """The show lines for the build and the cable each part of the card was made with (none for an older save)."""
    out = ""
    for label, pv in (("Test", {"fw": card.get("fw"), "cable_seen": card.get("cable_seen")} if card.get("cable_seen") else None),
                      ("PD Spec", card.get("pd_spec"))):
        if pv:
            cab = report_card.prov_text(pv)[1]
            full = pv["fw"] or "n/a"
            c = pv["cable_seen"]
            ids = f" {c['vid']:04X}:{c['pid']:04X}" if _real(c["vid"]) else ""
            out += f"\n- {label} made with: firmware {full}, cable {cab}{ids}"
    il = ident_line(card.get("identity"))
    if il:
        out += f"\n- Charger {il}"
    return out


def cmd_cards(link, a):
    """Charger report cards in the flash store; ids are the card numbers shown by list."""
    c = a.cards_cmd
    if c in ("list", "export"):
        cards = [_card_with_tag(link, q) for q in _card_numbers(link)]
        if c == "list":
            return {"cards": "list", "list": cards}
        with open(a.out, "w") as f:
            f.write("[\n" + ",\n".join(report_card.dumps(x) for x in cards) + "\n]\n")
        return {"cards": "export", "file": a.out, "count": len(cards)}
    if c == "show":
        return {"cards": "show", "card": _card_with_tag(link, a.id)}
    if c == "steps":
        blob = _card_steps_blob(link, a.id)
        out = {"cards": "steps", "no": a.id, "steps": None if blob is None else report_card.decode_steps(blob)}
        if blob and report_card.steps_dropped(blob):   # the plan wanted more rows than the K2 holds: these were never run
            out["dropped"] = report_card.steps_dropped(blob)
        if blob and report_card.steps_deep(blob):   # the Deep-only checks (format 5): Cable, D+/D-, Switch
            out["deep_checks"] = report_card.steps_deep(blob)
        return out
    if c == "deep":
        return {"cards": "deep", "no": a.id, "deep": _card_deep(link, a.id)}
    if c == "delete":
        if not a.confirm:
            raise FcRefused("delete removes a report card: add --confirm")
        _cards(link, [3, a.id & 255, a.id >> 8, 1], "delete")
        return {"cards": "delete", "no": a.id}
    if c == "rename":
        name = a.name.encode("ascii", errors="strict")
        if not 1 <= len(name) <= 20:
            raise FcRefused("name is 1..20 characters of A-Z a-z 0-9 space - _ .")
        _cards(link, [2, a.id & 255, a.id >> 8] + list(name), "rename")
        return {"cards": "rename", "no": a.id, "card": _card_get(link, a.id)}
    if c == "merge":   # op 10: card src into card dst; src is removed once dst holds its data
        if not a.confirm:
            raise FcRefused("merge rewrites card dst and removes card src: add --confirm")
        if a.src == a.dst:
            raise FcRefused("merge needs two different cards")
        try:
            _cards(link, [10, a.src & 255, a.src >> 8, a.dst & 255, a.dst >> 8, 1], "merge")
        except CardsFailed as e:
            why = {"Full": "a charger keeps at most 3 lists", "Invalid": "the same card, two lists that are the same list through the same cable (delete one), or an old v1 list; the K2 log says which",
                   "Busy": "a protocol scan runs or its save is still pending: try again when it is idle"}
            k = next((k for k in why if f": {k}" in str(e)), None)
            raise CardsFailed(f"cards merge: {k}: {why[k]}" if k else str(e)) from None
        return {"cards": "merge", "src": a.src, "no": a.dst, "card": _card_with_tag(link, a.dst)}
    if c == "set-id":   # fills only a card saved without a charger VID/PID (op 4)
        vid, pid = int(a.vid, 0), int(a.pid, 0)
        if not (0 < vid < 0xFFFF and 0 <= pid <= 0xFFFF):
            raise FcRefused("vid is 0x0001..0xFFFE, pid 0x0000..0xFFFF")
        _cards(link, [4, a.id & 255, a.id >> 8, vid & 255, vid >> 8, pid & 255, pid >> 8], "set-id")
        return {"cards": "set-id", "no": a.id, "card": _card_get(link, a.id)}
    raise FcRefused(f"unknown cards command {c}")


TwinFailed = twin_proto.TwinError   # a twin command the K2 refused, or a record this tool cannot read


def _twin(link, payload):
    return link.call(CMD_TWIN, bytes(payload)).payload


def _twin_numbers(link):
    return twin_proto.decode_list(_twin(link, [TW_LIST]))


def _twin_record(link, seq):
    """The twin's record, read in parts (48 bytes each) and decoded."""
    raw, part = b"", 0
    while True:
        _, _, parts, data = twin_proto.chunk_info(_twin(link, [TW_GET, seq, part]))
        raw += data
        part += 1
        if part >= min(parts, 8):
            return twin_proto.decode_record(raw)


def _twin_usb(link, seq):
    """The twin's USB data lines: what it declared alone, what was sniffed inline ("" = nothing held)."""
    return {w: twin_proto.decode_usb(_twin(link, [TW_USB, seq, i]))["text"] for i, w in enumerate(twin_proto.USB_WHICH)}


def _twin_import_record(src, pick=None):
    """The record bytes `twin import` sends: a hex string, a file of hex, or a JSON file (`twin export`, `twin_make.py -o`): the
    "raw" of its one twin, or of twin number `pick` when it holds several."""
    text = src.strip()
    if os.path.isfile(src):
        with open(src) as f:
            text = f.read().strip()
    if text[:1] in "[{":
        try:
            recs = json.loads(text)
        except ValueError as e:
            raise FcRefused(f"{src}: not JSON ({e})")
        recs = recs if isinstance(recs, list) else [recs]
        if pick is not None:
            recs = [r for r in recs if r.get("seq") == pick]
            if not recs:
                raise FcRefused(f"{src}: no twin {pick}")
        if len(recs) != 1:
            raise FcRefused(f"{src}: {len(recs)} twins (name one with --from SEQ)")
        text = recs[0].get("raw", "")
    try:
        raw = bytes.fromhex("".join(text.split()))
    except ValueError:
        raise FcRefused(f"{src}: not a record hex string, a hex file or a twin JSON file")
    try:
        twin_proto.decode_record(raw)   # the K2 decodes it again; this names the reason without a round trip
    except twin_proto.BadRecord as e:
        raise FcRefused(f"{src}: {e}")
    return raw


def _twin_import(link, a):
    """Sends one record in parts of 48 bytes; the K2 decodes it, checks it and saves it as a new twin (or --slot N)."""
    raw = _twin_import_record(a.source, a.pick)
    if a.name:
        raw = twin_proto.rename_record(raw, a.name)
    slot = a.slot or 0
    if slot and not a.confirm:
        raise FcRefused("--slot replaces twin %d: add --confirm" % slot)
    n = twin_proto.IMPORT_CHUNK
    parts = [raw[i:i + n] for i in range(0, len(raw), n)]
    try:
        for i, chunk in enumerate(parts):
            last = i == len(parts) - 1
            p = _twin(link, [TW_IMPORT, slot, i | (twin_proto.IMPORT_LAST if last else 0)] + list(chunk))
    except RemoteError as e:
        if e.status == STATUS_BAD_ARG and i == 0:   # every argument was checked here: the firmware does not know the op
            raise FcRefused("this firmware has no twin import: flash a build made with K2_TWIN_IMPORT=1 (docs/features/DEVICE_TWIN.md)")
        raise
    r = twin_proto.decode_import(p)
    return {"twin": "import", "name": twin_proto.decode_record(raw)["name"], **r}


def _twin_name(text):
    try:
        raw = text.encode("ascii")
    except UnicodeEncodeError:
        raw = b""
    if not 1 <= len(raw) <= twin_proto.NAME_MAX:
        raise FcRefused(f"name is 1..{twin_proto.NAME_MAX} characters of A-Z a-z 0-9 space - _ .")
    return raw


def _twin_row(rec, pred):
    return {"seq": rec["seq"], "name": rec["name"], "vid": rec["vid"], "pid": rec["pid"], "prediction": pred,
            "summary": pred["summary"] if pred else "no charger list", "note": pred["note"] if pred else ""}


def _twin_predict(link, rec):
    p = _twin(link, [TW_PREDICT, rec["seq"]])
    return None if p[:1] == bytes([TW_ERR_NO_CAPS]) else twin_proto.decode_predict(p)


def _twin_run(link, a):
    if not a.confirm:
        raise FcRefused("a live proof negotiates with the charger as each twin (the contract changes, the output moves to the twin's "
                        "voltage for about a second): add --confirm")
    seqs = a.ids or _twin_numbers(link)
    if not seqs:
        raise TwinFailed("twin run: no twins")
    r = twin_proto.decode_run(_twin(link, [TW_RUN, TW_RUN_CONFIRM, len(seqs)] + list(seqs)))
    if not r["started"]:
        hint = {"no charger": " (attach to a charger first: `pd attach`)", "link inline": " (a real sink is behind the K2)"}.get(r["refusal"], "")
        raise TwinFailed(f"twin run: {r['refusal']}{hint}")
    deadline = time.monotonic() + a.wait
    try:
        while True:
            st = twin_proto.decode_status(_twin(link, [TW_STATUS]))   # also keeps the dead-man lease fed
            if not st["running"]:
                break
            if time.monotonic() > deadline:
                raise TwinFailed(f"twin run: still running after {a.wait:g} s (it goes on; `twin status`, `twin cancel`)")
            time.sleep(0.5)
    except KeyboardInterrupt:
        _twin(link, [TW_CANCEL])
        raise
    rows = []
    for s in seqs:
        slot = twin_proto.decode_slot(_twin(link, [TW_RESULT, s]))
        rec = _twin_record(link, s)
        pred = _twin_predict(link, rec)
        row = _twin_row(rec, pred)
        row.update(verdict=slot["verdict"], skip=slot["skip"], measured_mv=slot["measured_mv"],
                   proof=twin_proto.proof(slot["verdict"], slot["measured_mv"], pred) if pred else slot["verdict"])
        rows.append(row)
    return {"twin": "run", "run": st, "rows": rows}


IQ_HINTS = {"no device inline": " (the device must draw from its charger THROUGH the K2)",
            "the K2 holds its own contract": " (`pd release` first: the K2 must not be the sink)",
            "the K2 runs on this VBUS": " (power the K2 from its HID port, not from the measured line)",
            "a test or trigger owns the ports": " (`stop`, or wait for the run to end)",
            "the spoof target is unknown": " (no such saved cable or built-in, or a spoof is armed already: `emarker spoof off`)"}


def _twin_learn_inline(link, a, sleep=time.sleep, clock=time.monotonic):
    """Interrogate the device inline: the K2 hard-resets the link (unless a fresh contract was sniffed), asks the device as its
    source (Discover Identity, Get_Sink_Cap, Get_Sink_Cap_Extended, Get_Revision, EPR_Get_Sink_Cap of a PD 3.x device, SVIDs,
    Modes), hard-resets again, and learns a twin from the answers (saved unless --dry). With --spoof the K2 shows the charger a
    cable identity for the run only. Polls the status until the K2 says it is over; Ctrl-C stops it (the final reset still goes
    out)."""
    if not a.confirm:
        raise FcRefused("an inline interrogation hard-resets the link twice (VBUS drops to 0 V and comes back, the device "
                        "renegotiates): add --confirm")
    name = _twin_name(a.name) if a.name else b""
    spoof = spoof_target(a.spoof, "--spoof") if getattr(a, "spoof", None) else None
    r = twin_proto.decode_iq_start(_twin(link, twin_proto.encode_iq_start(a.dry, name, spoof)))
    if not r["started"]:
        raise TwinFailed(f"twin learn inline: {r['refusal']}{IQ_HINTS.get(r['refusal'], '')}")
    wait = getattr(a, "wait", TW_IQ_WAIT_S)
    deadline = clock() + wait
    try:
        while True:
            st = twin_proto.decode_iq_status(_twin(link, [TW_INLINE, twin_proto.IQ_STATUS]))
            if not st["running"] and not st["pending"]:
                break
            if clock() > deadline:
                _twin(link, [TW_INLINE, twin_proto.IQ_ABORT])
                raise TwinFailed(f"twin learn inline: still running after {wait:g} s (stopped; the final reset goes out)")
            sleep(0.25)
    except KeyboardInterrupt:
        _twin(link, [TW_INLINE, twin_proto.IQ_ABORT])
        raise
    answers = {}
    for part in range(twin_proto.IQ_PARTS):
        x = twin_proto.decode_iq_answers(_twin(link, [TW_INLINE, twin_proto.IQ_ANSWERS, part]))
        x.pop("part")
        answers.update(x)
    return {"twin": "learn", "source": "inline", "dry": a.dry, "inline": st, "answers": answers}


def _render_learn_inline(r):
    s, x = r["inline"], r["answers"]
    end = s["phase"] + (f" ({s['why']})" if s["why"] != "none" else "")
    lines = [f"inline interrogation: {end} after {s['ms'] / 1000:.1f} s, asked as PD {'3.x' if s['rev'] >= 2 else '2.0'}, "
             f"{s['sent']} questions sent, {s['dev_acks']} GoodCRC from the device, resets {s['resets_sent']} sent"
             + (f" / {s['resets_seen']} seen" if s["resets_seen"] else "")
             + (" (first reset skipped: a fresh contract was sniffed)" if s["skipped_first_reset"] else "")]
    for k in ("asked", "answered", "refused", "silent"):
        lines.append(f"  {k}: {', '.join(s[k]) or 'none'}")
    if s["late"]:   # also counted as answered: the reply came after the step had been given up as silent
        lines.append(f"  late: {', '.join(s['late'])} (answered after the step was given up)")

    def contract(c):
        return f"PDO {c['pos']} RDO 0x{c['rdo']:08X}" if c["ready"] else "none"
    lines.append(f"  contract before: {contract(s['first'])}; after: {contract(s['second'])} ({s['match']})")
    if s["spoof"] and s.get("sopp_real"):
        lines.append("  cable spoof: a real e-marked cable answered the charger; the spoof cannot reach it, use a cable without a chip"
                     f" (SOP' was queried {s['sopp_queries']} times, our spoof sent {s['sopp_replies']} replies)")
    elif s["spoof"]:
        lines.append(f"  cable spoof: SOP' cable queried {s['sopp_queries']} times (the charger's or the device's), "
                     f"{s['sopp_replies']} replies"
                     if s["sopp_queries"] else
                     "  cable spoof: nobody queried the cable (no reply was due; the K2 cannot present an Ra toward the charger "
                     "inline, so a charger that reads the cable by Ra does not ask)")
    if s["vid"] or s["pid"]:
        lines.append(f"  identity: {_ids(s['vid'], s['pid'])}" + (f", VDOs {' '.join(f'0x{v:08X}' for v in x['identity_vdos'])}"
                                                                    if x.get("identity_vdos") else ""))
    lines += [f"  sink PDO {i + 1}: {twin_proto.pdo_text(p)}  raw=0x{p:08X}" for i, p in enumerate(x.get("sink_pdos", []))]
    lines += [f"  EPR sink PDO {i + 1}: {twin_proto.pdo_text(p)}  raw=0x{p:08X}" for i, p in enumerate(x.get("epr_pdos", []))]
    if x.get("epr_pdos") and x.get("epr_partial"):
        lines.append("  (only the first chunk of the EPR_Sink_Capabilities was read: the PDOs past it are missing)")
    if x.get("sink_ext"):
        lines.append(f"  Sink_Capabilities_Extended: {x['sink_ext']}")
    if s["revision"]:
        lines.append(f"  Revision: 0x{s['revision']:08X}")
    if x.get("svids"):
        lines.append("  SVIDs: " + " ".join(f"0x{v:04X}" for v in x["svids"])
                     + "".join(f"; mode 0x{m['svid']:04X}: 0x{m['vdo']:08X}" for m in x.get("modes", [])))
    learn = s["learn"]
    if not s["done"]:
        lines.append("  learned nothing (stopped)")
    elif learn["how"] == "nothing sniffed":   # twin_hw::Learn::NoContract: no answer and no contract to learn from
        lines.append("  learned nothing: the device answered nothing to learn from")
    elif learn["how"] != "ok":
        lines.append(f"  learned nothing: {learn['how']}" + (f" ({learn['store_err']})" if learn["how"] == "not stored" else ""))
    elif r["dry"]:
        lines.append("  learned (dry run, nothing saved)")
    else:
        lines.append(f"  saved as twin {learn['seq']}" + (" (already known" + (", unchanged)" if learn["unchanged"] else ", merged)")
                                                        if learn["existed"] else ""))
    return "\n".join(lines)


def cmd_twin(link, a):
    """Device twins: what a charger would give a learned device, and a live proof of it."""
    c = a.twin_cmd
    if c == "list":
        return {"twin": "list", "list": [_twin_record(link, s) for s in _twin_numbers(link)]}
    if c == "show":
        return {"twin": "show", "record": _twin_record(link, a.id), "usb": _twin_usb(link, a.id)}
    if c == "predict":
        rows = []
        for s in a.ids or _twin_numbers(link):
            rec = _twin_record(link, s)
            rows.append(_twin_row(rec, _twin_predict(link, rec)))
        return {"twin": "predict", "rows": rows}
    if c == "run":
        return _twin_run(link, a)
    if c == "status":
        return {"twin": "status", "status": twin_proto.decode_status(_twin(link, [TW_STATUS]))}
    if c == "result":
        return {"twin": "result", "result": twin_proto.decode_slot(_twin(link, [TW_RESULT, a.id]))}
    if c == "cancel":
        p = _twin(link, [TW_CANCEL])
        twin_proto.check(p, 2, "cancel")
        return {"twin": "cancel", "was_running": bool(p[1])}
    if c == "learn" and a.source == "inline":
        return _twin_learn_inline(link, a)
    if c == "learn":
        if getattr(a, "spoof", None):
            raise FcRefused("--spoof belongs to the inline interrogation (`twin learn inline --confirm --spoof TARGET`)")
        name = _twin_name(a.name) if a.name else b""
        how = 0 if a.source == "identify" else 1
        r = twin_proto.decode_learn(_twin(link, [TW_LEARN, how, TW_LEARN_DRY if a.dry else 0] + list(name)))
        return {"twin": "learn", "source": a.source, "dry": a.dry, "learn": r}
    if c == "import":
        return _twin_import(link, a)
    if c == "rename":
        twin_proto.check(_twin(link, [TW_RENAME, a.id] + list(_twin_name(a.name))), 2, "rename")
        return {"twin": "rename", "seq": a.id, "name": a.name}
    if c == "delete":
        if not a.confirm:
            raise FcRefused("delete removes a twin: add --confirm")
        twin_proto.check(_twin(link, [TW_DELETE, a.id, 1]), 2, "delete")
        return {"twin": "delete", "seq": a.id}
    if c == "usb":
        return {"twin": "usb", "seq": a.id, "usb": _twin_usb(link, a.id) if a.which is None else
                {a.which: twin_proto.decode_usb(_twin(link, [TW_USB, a.id, twin_proto.USB_WHICH.index(a.which)]))["text"]}}
    if c == "export":
        recs = []
        for s in _twin_numbers(link):
            rec = _twin_record(link, s)
            rec["usb"] = _twin_usb(link, s)
            recs.append(rec)
        with open(a.out, "w") as f:
            json.dump(recs, f, indent=1)
            f.write("\n")
        return {"twin": "export", "file": a.out, "count": len(recs)}
    raise FcRefused(f"unknown twin command {c}")


def _twin_flags(rec):
    return ", ".join(n for n, v in (("request", rec["request"]), ("declared", rec["declared"]), ("observed", rec["observed"])) if v) or "-"


def render_twin(r):
    k = r["twin"]
    if k == "list":
        if not r["list"]:
            return "no twins: learn one with `twin learn identify`"
        return "\n".join(f"  {t['seq']:3} {t['name'] or '(unnamed)':24} {_ids(t['vid'], t['pid']):9} {len(t['pdos'])} sink PDOs"
                         f"{' +' + str(len(t['epr'])) + ' EPR' if t['epr'] else ''}  "
                         f"{_twin_flags(t):28} {t['bytes']} B" for t in r["list"])
    if k == "show":
        t = r["record"]
        lines = [f"twin {t['seq']}: {t['name']}  {_ids(t['vid'], t['pid'])}  id header 0x{t['id_hi']:04X}  PD rev {({1: '2.0', 2: '3.x'}).get(t['pd_rev'], t['pd_rev'])}  "
                 f"({t['bytes']} bytes, format {t['version']})", f"  learned: {t['learned']}"]
        lines += [f"  sink PDO {i + 1}: {twin_proto.pdo_text(p)}  raw=0x{p:08X}" for i, p in enumerate(t["pdos"])]
        lines += [f"  EPR sink PDO {8 + i}: {twin_proto.pdo_text(p)}  raw=0x{p:08X}" for i, p in enumerate(t["epr"])]
        if t["pref"] != "none":
            lines.append(f"  kind preference: {t['pref']} (learned from a sniff that saw it choose)")
        if not t["pdos"]:
            lines.append("  no sink PDOs (made from a sniffed Request: the live proof speaks the K2's own capabilities)")
        if t["request"]:
            lines.append(f"  sniffed Request 0x{t['request']['rdo']:08X} against source PDO 0x{t['request']['pdo']:08X}")
        lines.append("  declared: " + (r["usb"]["declared"] or "no declared USB data (run Identify with the device alone)"))
        lines.append("  observed: " + (r["usb"]["observed"] or "no observed USB data (learn it from a sniff inline)"))
        lines.append(twin_proto.USB_HONESTY)
        return "\n".join(lines)
    if k in ("predict", "run"):
        if not r["rows"]:
            return "no twins: learn one with `twin learn identify`"
        lines = []
        for w in r["rows"]:
            tail = w["note"] + (" [mismatch]" if w["prediction"] and w["prediction"]["mismatch"] else "")
            if w["prediction"] and w["prediction"]["caution"]:
                tail += "; " + w["prediction"]["caution"]
            if k == "run":
                tail = f"{w['proof']}" + (f" ({w['skip']})" if w["skip"] else "") + f"   predicted {w['summary']}, {w['note']}"
                lines.append(f"  {w['seq']:3} {w['name']:24} {tail}")
            else:
                lines.append(f"  {w['seq']:3} {w['name']:24} {w['summary']:18} {tail}")
        full = sum(1 for w in r["rows"] if w["prediction"] and w["note"] in ("full", "the device takes no more"))
        lines.append(f"{full} of {len(r['rows'])} full on this charger" if k == "predict" else f"run {r['run']['reason']}")
        return "\n".join(lines)
    if k == "status":
        s = r["status"]
        return (f"twin run: {'running' if s['running'] else 'idle'}, {s['done']} of {s['count']} done"
                + (f", now twin {s['current']}" if s["running"] else f", last {s['reason']}")
                + (", restoring" if s["restoring"] else "") + f"; verdicts held for {s['with_verdict'] or 'none'}")
    if k == "result":
        x = r["result"]
        return f"twin {x['seq']}: {x['verdict']}" + (f" ({x['skip']})" if x["skip"] else "") + (f" {twin_proto.volts(x['measured_mv'])}" if x["measured_mv"] else "")
    if k == "cancel":
        return "run cancelled" if r["was_running"] else "no run was going"
    if k == "learn" and r.get("source") == "inline":
        return _render_learn_inline(r)
    if k == "learn":
        x = r["learn"]
        what = f"{_ids(x['vid'], x['pid'])}, {x['num_pdos']} sink PDOs" + (f", {', '.join(x['has'])}" if x["has"] else "")
        if r["dry"]:
            return f"learned (dry run, nothing saved): {what}"
        return f"saved as twin {x['seq']}: {what}" + (" (already known" + (", unchanged)" if x["unchanged"] else ", merged)") if x["existed"] else "")
    if k == "import":
        return f"{'replaced' if r['replaced'] else 'imported as'} twin {r['seq']}: {r['name']}"
    if k == "rename":
        return f"twin {r['seq']} is now {r['name']}"
    if k == "delete":
        return f"deleted twin {r['seq']}"
    if k == "usb":
        lines = [f"  {w}: {t or 'nothing held'}" for w, t in r["usb"].items()]
        return "\n".join(lines + [twin_proto.USB_HONESTY])
    if k == "export":
        return f"wrote {r['count']} twins to {r['file']}"
    return "ok"


def cmd_emarker(link, a):
    sc = getattr(a, "em_cmd", None)
    if sc in ("learn", "learned"):
        return cmd_emlearn(link, a)
    if sc == "unmatched":
        return cmd_emunmatched(link, a)
    if sc == "probe":
        return cmd_emprobe(link, a)
    if sc:
        return cmd_emlib(link, a)
    return cmd_emarker_data(link, a)


def decode_ra_probe(p):
    """EmarkerProbe reply: refusal flags n sw0 sw1 pc vconn_pc (1 byte each) vbus_max_mv (u16), then n x [cc1_raw u16,
    cc2_raw u16]. Raw 0xFFFF = no reading; vbus_max 0xFFFF = no monitor reading. Samples run in phase order
    (idle x3, VCONN on CC1 x3, VCONN on CC2 x3) at RA_PROBE_SAMPLE_MS after each phase started."""
    _need(p, 9, "emarker probe")
    refusal, flags, n, sw0, sw1, pc, vconn_pc = p[:7]
    vbus_max = p[7] | p[8] << 8
    _need(p, 9 + 4 * n, "emarker probe samples")
    per = len(RA_PROBE_SAMPLE_MS)
    samples = []
    for k in range(n):
        cc1, cc2 = struct.unpack_from("<HH", p, 9 + 4 * k)
        samples.append({
            "phase": RA_PROBE_PHASES[k // per] if k // per < len(RA_PROBE_PHASES) else k // per,
            "t_ms": RA_PROBE_SAMPLE_MS[k % per],
            "cc1_raw": None if cc1 == 0xFFFF else cc1, "cc2_raw": None if cc2 == 0xFFFF else cc2,
            "cc1_mv": None if cc1 == 0xFFFF else cc1 * 3300 // 4096, "cc2_mv": None if cc2 == 0xFFFF else cc2 * 3300 // 4096,
        })
    return {"refusal": refusal, "aborted": bool(flags & 1), "restored": bool(flags & 2),
            "snapshot": {"sw0": f"0x{sw0:02X}", "sw1": f"0x{sw1:02X}", "pc": pc}, "vconn_pc": vconn_pc,
            "vbus_max_mv": None if vbus_max == 0xFFFF else vbus_max, "samples": samples}


def cmd_emprobe(link, a):
    """The silent-cable-chip probe: raw samples only, the K2 returns no verdict here. The K2 blocks ~330 ms."""
    payload = b"" if a.vconn_pc is None else bytes([a.vconn_pc])
    saved, link.timeout_s = link.timeout_s, max(link.timeout_s, RA_PROBE_TIMEOUT_S)
    try:
        p = link.call(CMD_EMARKER_PROBE, payload).payload
    finally:
        link.timeout_s = saved
    return {"emlib": "probe", "ra_probe": decode_ra_probe(p)}


def render_ra_probe(r):
    p = r["ra_probe"]
    head = ("emarker probe: " + ("ABORTED, VBUS rose (VCONN went off at once); " if p["aborted"] else "")
            + ("restored" if p["restored"] else "RESTORE NOT CONFIRMED")
            + f" (was sw0={p['snapshot']['sw0']} sw1={p['snapshot']['sw1']} pc={p['snapshot']['pc']}; "
            f"vconn levels pc={p['vconn_pc']}; vbus max {p['vbus_max_mv']} mV)")

    def mv(v):
        return "-" if v is None else f"{v}"
    rows = [f"  {s['phase']:9} t={s['t_ms']:3} ms  CC1 {mv(s['cc1_raw']):>4} ({mv(s['cc1_mv']):>4} mV)  "
            f"CC2 {mv(s['cc2_raw']):>4} ({mv(s['cc2_mv']):>4} mV)" for s in p["samples"]]
    return "\n".join([head] + rows)


def cmd_emlib(link, a):
    """Saved-cable library: ids are the stable sequence numbers shown by list."""
    c = a.em_cmd
    if c == "list":
        seqs, start = [], 0
        while True:
            p = _emlib(link, [0, start], "list")
            _need(p, 3, "emarker list")
            total, n = p[1], p[2]
            _need(p, 3 + 2 * n, "emarker list")
            seqs += [int.from_bytes(p[3 + 2 * i:5 + 2 * i], "little") for i in range(n)]
            start += n
            if n == 0 or start >= total:
                break
        return {"emlib": "list", "cables": [_em_get(link, q) for q in seqs]}
    if c == "save":
        p = _emlib(link, [2], "save")
        _need(p, 4, "emarker save")
        r = {"emlib": "save", "existed": bool(p[3]), "seq": int.from_bytes(p[1:3], "little"),
             "updated": len(p) >= 6 and bool(p[4]), "cut": p[5] if len(p) >= 6 else 0}   # older firmware: four bytes
        r["cable"] = _em_get(link, r["seq"])
        return r
    if c == "export":
        return {"emlib": "export", "seq": a.id, "document": cable_document(_em_record(link, a.id))}
    if c == "delete":
        if not a.confirm:
            raise FcRefused("delete removes a saved cable: add --confirm")
        _emlib(link, [3, a.id & 255, a.id >> 8, 1], "delete")
        return {"emlib": "delete", "seq": a.id}
    if c == "rename":
        name = a.name.encode("ascii", errors="strict")
        if not 1 <= len(name) <= 24:
            raise FcRefused("name is 1..24 characters of A-Z a-z 0-9 space - _ .")
        p = _emlib(link, [4, a.id & 255, a.id >> 8] + list(name), "rename")
        return {"emlib": "rename", "seq": a.id, "cable": _em_get(link, a.id)}
    if c == "spoof":
        t = a.target
        if t == "status":
            p = link.call(CMD_EM_LIB, bytes([5, 0])).payload
            _need(p, 1, "emarker spoof")
        elif t == "off":
            p = _emlib(link, [5, 2], "spoof")
        else:
            kind, ident = spoof_target(t, "spoof")
            p = _emlib(link, [5, 3, ident] if kind == twin_proto.IQ_SPOOF_BUILTIN else [5, 1, ident & 255, ident >> 8], "spoof")
        return {"emlib": "spoof", **_em_status(p)}
    raise FcRefused(f"unknown emarker command {c}")


def cmd_emarker_data(link, a):
    p0 = link.call(CMD_GET_EMARKER, bytes([0])).payload
    p1 = link.call(CMD_GET_EMARKER, bytes([1])).payload
    p2 = link.call(CMD_GET_EMARKER, bytes([2])).payload
    p3 = p4 = None
    try:   # parts 3 and 4 (the full read) are absent from older firmware
        p3 = link.call(CMD_GET_EMARKER, bytes([3])).payload
        p4 = link.call(CMD_GET_EMARKER, bytes([4])).payload
    except RemoteError as e:
        if e.status != STATUS_BAD_ARG:
            raise
    out = decode_emarker(p0, p1, p2, p3, p4)
    link_f = _link_fields(link, ("cable_scanned", "cable_stale", "cable_age_s"))
    if link_f:
        out.update({"stale": link_f["cable_stale"], "age_s": link_f["cable_age_s"],
                    "scanned": link_f["cable_scanned"]})
    return out


def cmd_identity(link, a):
    out = decode_identity(link.call(CMD_GET_IDENTITY).payload)
    out.update(_link_fields(link, ("stale", "waiting", "age_s")))
    if out["valid"]:
        try:
            out.update(_usb_detail(link, decode_usb_link(link.call(CMD_USB_LINK).payload)))
        except RemoteError:
            pass   # a build without USB_LINK
    return out


def rle565_decode(data, expected):
    """Decode the firmware's RLE565 stream into a list of RGB565 values (see rle565.hpp)."""
    out, i, n = [], 0, len(data)
    while i < n:
        t = data[i]
        i += 1
        if t < 0x80:
            if i + 2 > n:
                raise FrameError("truncated run token")
            out.extend([data[i] | (data[i + 1] << 8)] * (t + 1))
            i += 2
        else:
            cnt = t - 0x7F
            if i + 2 * cnt > n:
                raise FrameError("truncated literal token")
            out.extend(data[i + 2 * k] | (data[i + 2 * k + 1] << 8) for k in range(cnt))
            i += 2 * cnt
    if len(out) != expected:
        raise FrameError(f"strip decodes to {len(out)} pixels, expected {expected}")
    return out


SHOT_OPT_CDC = 1                # request option: stream over the CDC bulk pipe (firmware kShotOptCdc)
SHOT_REFUSED_TIMING = 1         # the one byte of a refused screenshot (Busy): a PD timing run is on the wire (kShotRefusedTiming)
SHOT_OPT_CDC_PACKED = 2         # also ask for compact CDC bulk chunks (firmware kShotOptCdcPacked)
SHOT_VIA_HID, SHOT_VIA_CDC, SHOT_VIA_CDC_BULK = 0, 1, 2
SHOT_BULK_MAGIC = b"\xa6\x4b\x8a"
SHOT_BULK_HEADER = 8
SHOT_BULK_MAX = 600
CDC_STALL_S = 1.0               # no byte from the CDC pipe for this long: give up and use HID


def decode_screen_info(p):
    _need(p, 7, "screen info")
    w, h, rows, strips, fmt = struct.unpack("<HHBBB", p[:7])
    if fmt != SHOT_FORMAT_RLE565:
        raise FrameError(f"unsupported screenshot format {fmt}")
    if rows * strips != h:
        raise FrameError(f"strips {strips} x {rows} rows do not cover height {h}")
    return {"width": w, "height": h, "strip_rows": rows, "num_strips": strips,
            "transport": p[7] if len(p) > 7 else SHOT_VIA_HID}


def rgb565_to_rgb888(px):
    out = bytearray(len(px) * 3)
    for i, v in enumerate(px):
        r, g, b = (v >> 11) & 31, (v >> 5) & 63, v & 31
        out[3 * i] = (r << 3) | (r >> 2)
        out[3 * i + 1] = (g << 2) | (g >> 4)
        out[3 * i + 2] = (b << 3) | (b >> 2)
    return bytes(out)


def scale_rgb(rgb, w, h, n):
    if n == 1:
        return rgb, w, h
    rows = []
    for y in range(h):
        base = y * w * 3
        row = b"".join(rgb[base + 3 * x:base + 3 * x + 3] * n for x in range(w))
        rows.extend([row] * n)
    return b"".join(rows), w * n, h * n


def png_bytes(rgb, w, h):
    """Minimal 8-bit RGB PNG, no Pillow needed."""
    def chunk(tag, body):
        c = tag + body
        return struct.pack(">I", len(body)) + c + struct.pack(">I", zlib.crc32(c) & 0xFFFFFFFF)
    raw = b"".join(b"\x00" + rgb[y * w * 3:(y + 1) * w * 3] for y in range(h))
    return (b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", w, h, 8, 2, 0, 0, 0))
            + chunk(b"IDAT", zlib.compress(raw, 6)) + chunk(b"IEND", b""))


def assemble_screenshot(info, strips):
    """strips: {index: [rgb565, ...]} -> RGB565 list of the full screen."""
    px = []
    for i in range(info["num_strips"]):
        if i not in strips:
            raise FrameError(f"strip {i} missing")
        px.extend(strips[i])
    return px


class CdcStream:
    """The K2's CDC-ACM port as a raw byte pipe (no pyserial): the screenshot stream goes over its bulk IN endpoint,
    which moves a whole FIFO per completion where HID moves one 64-byte report per 1.5-2 ms. The device writes the
    same 64-byte stream frames as on HID; shell text and noise around them are skipped by magic and header checks."""

    def __init__(self, path):
        import termios
        self.fd = os.open(path, os.O_RDWR | os.O_NOCTTY | os.O_NONBLOCK)    # DTR rises: the device sees the session
        try:
            attr = termios.tcgetattr(self.fd)
            attr[0] = attr[1] = attr[3] = 0
            attr[2] = termios.CS8 | termios.CREAD | termios.CLOCAL
            attr[6][termios.VMIN], attr[6][termios.VTIME] = 0, 0
            termios.tcsetattr(self.fd, termios.TCSANOW, attr)
            termios.tcflush(self.fd, termios.TCIFLUSH)
        except Exception:
            os.close(self.fd)
            raise
        self.buf = bytearray()

    def close(self):
        os.close(self.fd)

    def _fill(self, timeout_s):
        import select
        if not select.select([self.fd], [], [], max(0.0, timeout_s))[0]:
            return False
        try:
            chunk = os.read(self.fd, 4096)
        except BlockingIOError:
            return False
        self.buf += chunk
        return bool(chunk)

    def read_frame(self, timeout_s):
        """Next whole 64-byte response-magic frame, or None on timeout."""
        deadline = time.monotonic() + timeout_s
        while True:
            i = self.buf.find(RSP_MAGIC)
            if i < 0:
                del self.buf[:max(0, len(self.buf) - 1)]      # keep a trailing half magic
            else:
                del self.buf[:i]
                if len(self.buf) >= FRAME_SIZE:
                    raw = bytes(self.buf[:FRAME_SIZE])
                    if raw[5] <= FRAME_SIZE - RSP_HEADER and raw[2] == CMD_SCREEN_DATA:
                        del self.buf[:FRAME_SIZE]
                        return raw
                    del self.buf[:1]                         # magic bytes inside text: resync
                    continue
            left = deadline - time.monotonic()
            if left <= 0 or (not self._fill(left) and time.monotonic() >= deadline):
                return None

    def read_bulk_chunk(self, expected_seq, num_strips, timeout_s):
        """Next compact CDC bulk chunk (strip, flags, data, raw), or None on timeout."""
        deadline = time.monotonic() + timeout_s
        while True:
            i = self.buf.find(SHOT_BULK_MAGIC)
            if i < 0:
                del self.buf[:max(0, len(self.buf) - (len(SHOT_BULK_MAGIC) - 1))]
            else:
                del self.buf[:i]
                if len(self.buf) >= SHOT_BULK_HEADER:
                    seq, strip, flags, length = struct.unpack_from("<BBBH", self.buf, 3)
                    valid = (
                        (flags & ~(SHOT_FLAG_LAST | SHOT_FLAG_ABORT)) == 0
                        and length <= SHOT_BULK_MAX
                        and (length == 0 if (flags & SHOT_FLAG_ABORT) else strip < num_strips)
                    )
                    if not valid:
                        del self.buf[:1]
                        continue
                    total_len = SHOT_BULK_HEADER + length
                    if len(self.buf) >= total_len:
                        raw = bytes(self.buf[:total_len])
                        del self.buf[:total_len]
                        if seq != expected_seq:
                            continue
                        return strip, flags, raw[SHOT_BULK_HEADER:], raw
            left = deadline - time.monotonic()
            if left <= 0 or (not self._fill(left) and time.monotonic() >= deadline):
                return None


def find_cdc_port():
    """The K2 shell's tty on Linux: the /dev/serial/by-id entry of the Open-K2 Logger, else None."""
    import glob
    if k2_select.current():     # K2s with older firmware share one by-id name: the selected K2's tty comes from sysfs
        return k2_select.cdc_port()
    hits = sorted(glob.glob("/dev/serial/by-id/usb-WITRN_Open-K2_Logger_*-if*"))
    return hits[0] if hits else None


def open_cdc(a):
    """A CdcStream, or None when the host has no usable port or the user passed --no-cdc."""
    if getattr(a, "no_cdc", False):
        return None
    port = find_cdc_port()
    if port is None:
        return None
    try:
        return CdcStream(port)
    except (OSError, ImportError):
        return None


def receive_screenshot(link, a, out):
    """One screenshot. The stream goes over the CDC bulk pipe when the port opens (about 4x faster than HID reports),
    else, or when that pipe stalls, over HID. The pixels are identical either way."""
    cdc = open_cdc(a)
    if cdc is not None:
        try:
            return _receive_screenshot(link, a, out, cdc)
        except RemoteTimeout:
            pass                                     # the pipe stalled: take the screenshot again over HID
        finally:
            cdc.close()
    return _receive_screenshot(link, a, out, None)


def _next_stream_frame(link, seq, cdc):
    if cdc is None:
        return link.read_stream(seq)
    while True:
        raw = cdc.read_frame(CDC_STALL_S)
        if raw is None:
            raise RemoteTimeout("screenshot CDC stream stalled")
        if link.tap:
            link.tap(raw)
        rsp = parse_response(raw)
        if rsp.seq == seq:
            return rsp


def _next_stream_chunk(link, seq, info, cdc):
    if info["transport"] == SHOT_VIA_CDC_BULK:
        chunk = cdc.read_bulk_chunk(seq, info["num_strips"], CDC_STALL_S)
        if chunk is None:
            raise RemoteTimeout("screenshot CDC stream stalled")
        idx, flags, data, raw = chunk
        if link.tap:
            link.tap(raw)
        return idx, flags, data
    f = _next_stream_frame(link, seq, cdc)
    if len(f.payload) < 2:
        raise FrameError("short stream frame")
    return f.payload[0], f.payload[1], f.payload[2:]


def _receive_screenshot(link, a, out, cdc):
    try:
        opts = (SHOT_OPT_CDC | SHOT_OPT_CDC_PACKED) if cdc is not None else 0
        rsp = link.call(CMD_SCREENSHOT, bytes([opts]) if opts else b"")
    except RemoteError as e:
        if cdc is None or e.status != STATUS_BAD_LENGTH:
            raise
        cdc = None                                   # a firmware from before the option: plain request, HID stream
        rsp = link.call(CMD_SCREENSHOT)
    info = decode_screen_info(rsp.payload)
    if info["transport"] not in (SHOT_VIA_CDC, SHOT_VIA_CDC_BULK):
        cdc = None                                   # the device did not take the offer
    per_strip = info["width"] * info["strip_rows"]
    strips, buf, total, stats = {}, {}, 0, []
    while len(strips) < info["num_strips"]:
        idx, flags, data = _next_stream_chunk(link, rsp.seq, info, cdc)
        if flags & SHOT_FLAG_ABORT:
            raise RemoteError(STATUS_BUSY, CMD_SCREENSHOT)
        if idx >= info["num_strips"]:
            raise FrameError(f"strip index {idx} out of range")
        buf[idx] = buf.get(idx, b"") + data
        total += len(data)
        if flags & SHOT_FLAG_LAST:
            enc = buf.pop(idx)
            strips[idx] = rle565_decode(enc, per_strip)
            stats.append({"strip": idx, "pixels": len(strips[idx]), "colours": len(set(strips[idx])),
                          "bytes": len(enc)})
            if a.debug:
                out(f"[strip {idx:2}] {len(strips[idx])} px, {len(set(strips[idx]))} colours, {len(enc)} B")
    return info, strips, total, stats


def cmd_screenshot(link, a, out=print):
    t0 = time.monotonic()
    raw_log = [] if a.dump_raw else None
    link.tap = raw_log.append if raw_log is not None else None
    try:
        info, strips, total, stats = receive_screenshot(link, a, out)
    finally:
        link.tap = None
        if raw_log is not None:                  # written even when decoding failed
            Path(a.dump_raw).write_bytes(b"".join(raw_log))
    elapsed = time.monotonic() - t0
    w, h = info["width"], info["height"]
    rgb, ow, oh = scale_rgb(rgb565_to_rgb888(assemble_screenshot(info, strips)), w, h, a.scale)
    try:
        from PIL import Image
        import io
        bio = io.BytesIO()
        Image.frombytes("RGB", (ow, oh), rgb).save(bio, "PNG")
        png = bio.getvalue()
    except ImportError:
        png = png_bytes(rgb, ow, oh)
    Path(a.out).write_bytes(png)
    return {"file": a.out, "width": ow, "height": oh, "rle_bytes": total,
            "ms": round(elapsed * 1000), "strip_stats": stats}


def cmd_adc_raw(link, a):
    return decode_adc_raw(link.call(CMD_ADC_RAW).payload)


def ripple_png(samples, period_ns, tb, vref=0, width=512, height=256):
    """The scope picture of a capture: 4 x 4 divisions, 0 mV in the middle, auto mV/div, the line drawn as the K2 draws it."""
    st = ripple_scope.analyze(samples, period_ns, tb)
    div = ripple_scope.auto_div(ripple_scope.to_mv(max(st["hi"] * 16 - st["mean"], st["mean"] - st["lo"] * 16), vref))
    px = bytearray(b"\x14\x14\x1e" * (width * height))

    def dot(x, y, rgb):
        px[(y * width + x) * 3:(y * width + x) * 3 + 3] = rgb
    for k in range(1, 4):
        for x in range(0, width, 4):
            dot(x, height * k // 4, b"\x50\x50\x64")
        for y in range(0, height, 4):
            dot(width * k // 4, y, b"\x50\x50\x64")
    row = ripple_scope.make_row(st["mean"], div, vref, height)
    for x, (top, bottom) in enumerate(ripple_scope.project(samples, st, row, width)):
        for y in range(top, bottom + 1):
            dot(x, y, b"\x40\xe0\x40")
    return png_bytes(bytes(px), width, height)


def _ripple_capture(link, payload=b""):
    rsp = link.call(CMD_RIPPLE, payload)
    info = decode_ripple_info(rsp.payload)
    n = info["count"]
    samples, got = [None] * n, 0
    while got < n:
        f = link.read_stream(rsp.seq, timeout_s=max(2 * link.timeout_s, 0.05), cmd=CMD_RIPPLE_DATA,
                             what="ripple")
        _need(f.payload, 2, "ripple data")
        off = int.from_bytes(f.payload[:2], "little")
        data = f.payload[2:]
        for i in range(len(data) // 2):
            if off + i >= n:
                raise FrameError("ripple sample index out of range")
            if samples[off + i] is None:
                got += 1
            samples[off + i] = int.from_bytes(data[2 * i:2 * i + 2], "little")
    info["samples"] = samples
    return info


def cmd_ripple(link, a):
    """One capture. The numbers are this capture's alone; the K2's page puts half a second of captures together."""
    info = _ripple_capture(link, b"" if a.code is None else bytes([a.code]))
    tb = max(i for i, (_, code) in enumerate(ripple_scope.TIMEBASES) if code <= info["code"])
    st = ripple_scope.analyze(info["samples"], info["period_ns"], tb)
    out = ripple_scope.readout(st)
    info.update(vpp_mv=out["vpp"], vrms_mv=out["vrms"], freq_hz=out["freq"], below_floor=out["floor"], clipped=out["clipped"],
                calibrated=ripple_scope.CALIBRATED, text=list(ripple_scope.fmt(out)))
    if a.png:
        Path(a.png).write_bytes(ripple_png(info["samples"], info["period_ns"], tb))
        info["png"] = a.png
        info["us_per_div"] = ripple_scope.TIMEBASES[tb][0]
    return info


def cmd_ripple_cal(link, a):
    """PA1 counts per VBUS volt, from PA1 captures and INA readings taken in turn over the same seconds. Reads only."""
    vref = decode_adc_raw(link.call(CMD_ADC_RAW).payload)["scan"]["vref"]
    if not vref:
        raise FrameError("the K2 has no supply reading (VREFINT 0): try again")
    pa1, ina, clipped, vbus = [], [], False, []
    t0 = time.monotonic()
    while time.monotonic() - t0 < a.seconds:
        cap = _ripple_capture(link, b"\x07")
        now = time.monotonic() - t0
        used = cap["samples"][ripple_scope.SKIP:]
        clipped = clipped or min(used) == 0 or max(used) >= ripple_scope.FULL
        pa1 += [(now, m) for m in ripple_scope.block_means(cap["samples"], cap["period_ns"], a.ina_us)]
        vbus.append(decode_state(link.call(CMD_GET_STATE).payload)["vbus_mv"])
        ina.append((time.monotonic() - t0, vbus[-1]))
    out = ripple_scope.calibrate(pa1, ina, vref, clipped)
    out.update(seconds=round(time.monotonic() - t0, 1), vref=vref, vbus_mv=[min(vbus, default=0), max(vbus, default=0)])
    return out


class FcRefused(Exception):
    """A request above 5 V or a scan without --confirm; nothing was sent."""


# pd::CmdDetach in order: PD_DETACH's result byte. 0 and 1 are ok, the rest are refusals (nothing changed).
PD_DETACH_RESULTS = ["detached", "already detached", "a sink is inline", "a run or scan owns the ports",
                     "the K2 is powered from this port", "pinned Rd"]


class PdDetachRefused(FcRefused):
    """`pd detach` did not detach. `result` is what --json prints: result "refused" (with "reason") or "not-supported"
    (a firmware without the command: detach by reboot)."""

    def __init__(self, message, result):
        super().__init__(message)
        self.result = result


def pd_detach(link):
    """PD_DETACH: {"result": "detached" | "already detached", "t_ms": K2 millis() when the CC line opened, "vbus_mv": VBUS then
    (0 when already detached)}. Raises PdDetachRefused."""
    try:
        p = link.call(CMD_PD_DETACH).payload
    except RemoteError as e:
        if e.status == STATUS_UNKNOWN_CMD:
            raise PdDetachRefused("pd detach is not supported by this firmware (detach by reboot)",
                                  {"pd_cmd": "detach", "result": "not-supported"}) from None
        if e.status == STATUS_BUSY and e.payload:
            why = PD_DETACH_RESULTS[e.payload[0]] if e.payload[0] < len(PD_DETACH_RESULTS) else str(e.payload[0])
            raise PdDetachRefused(f"pd detach: {why}; nothing changed",
                                  {"pd_cmd": "detach", "result": "refused", "reason": why}) from None
        raise
    _need(p, 7, "pd detach")
    return {"pd_cmd": "detach", "result": PD_DETACH_RESULTS[min(p[0], 1)], "t_ms": int.from_bytes(p[1:5], "little"),
            "vbus_mv": int.from_bytes(p[5:7], "little")}


def decode_fc(p):
    _need(p, 10, "fc")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    n = p[9]
    _need(p, 10 + 4 * n, "fc results")
    name = lambda table, i: table[i] if i < len(table) else str(i)
    results = [{"proto": name(FC_PROTOS, p[10 + 4 * i]).upper(), "outcome": name(FC_OUTCOMES, p[11 + 4 * i]),
                "mv": u16(12 + 4 * i)} for i in range(n)]
    for x in results:   # the K2 only detects the VOOC family (no voltage is asked of it): its "accepted" mv is the VBUS reading
        if x["proto"] == "VOOC" and x["outcome"] == "accepted":
            x["outcome"] = "detected"
    return {"state": name(FC_STATES, p[0]), "proto": name(FC_PROTOS, p[1]).upper(), "fail": name(FC_FAILS, p[2]),
            "target_mv": u16(5), "vbus_mv": u16(7),
            "scan": {"running": bool(p[3] & 1), "done": bool(p[3] & 2), "step": p[4], "results": results}}


# --- vooc-monitor (k2/vooc-detect) ---
# FC op 4: the inline VOOC monitor (passive, never drives D+/D-). Page 0 is the summary, pages 1 / 2 the command
# rows (8 each). Reply words are raw 10-bit values printed in hex; the command names in docs/protocols/FASTCHARGE_PROTOCOLS.md
# are guesses, and no reply word is turned into volts or amps here.
VOOC_SUMMARY_BYTES = 57
VOOC_ROWS_PER_PAGE = 8
VOOC_NO_REPLY = 0xFFFF


def _vooc_word(v, width=3):
    return None if v == VOOC_NO_REPLY else f"0x{v:0{width}X}"


def decode_vooc_summary(p):
    _need(p, VOOC_SUMMARY_BYTES, "vooc")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    u32 = lambda o: int.from_bytes(p[o:o + 4], "little")
    f = p[0]
    return {"enabled": bool(f & 1), "running": bool(f & 2), "session_active": bool(f & 4), "handshake": bool(f & 8),
            "sessions": u16(1), "wakes": u16(3), "partials": u16(5),
            "edges": u32(7), "frames": u32(11), "pairs": u32(15),
            "hs_pairs": p[19], "ident": f"0x{p[20]:02X}", "ident_reply": _vooc_word(u16(21)),
            "r82": {"last": _vooc_word(u16(23)), "min": _vooc_word(u16(25)), "max": _vooc_word(u16(27)), "n": u16(29)},
            "p82_us": {"last": u32(31), "mean": u32(35), "n": u16(39)},
            "ncmds": p[41], "other": u16(42),
            # the D+/D- edge-storm guard: paused = data traffic on the lines, the monitor waits retry_ms for a probe
            "guard": {"paused": bool(f & 16), "storms": u16(44), "last_edges": u16(46), "last_ms": u16(48),
                      "retry_ms": u32(50)},
            # the trailing run of one command the phone left unanswered; stalled = the firmware's threshold (flags bit5)
            "stalled": bool(f & 32),
            "stall": {"cmd": f"0x{p[54]:02X}" if u16(55) else None, "silent": u16(55)}}


def decode_vooc_rows(p):
    _need(p, 1, "vooc rows")
    n = p[0]
    _need(p, 1 + 5 * n, "vooc rows")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    return [{"cmd": f"0x{p[1 + 5 * i]:02X}", "count": u16(2 + 5 * i), "last": _vooc_word(u16(4 + 5 * i))}
            for i in range(n)]


def cmd_fc_vooc(link, a):
    head = bytes([FC_OP_VOOC, 0]) + (bytes([0]) if a.off else bytes([1]) if a.on else b"")
    s = decode_vooc_summary(link.call(CMD_FC, head).payload)
    cmds = []
    for page in range(1, 3):
        if len(cmds) >= s["ncmds"]:
            break
        cmds += decode_vooc_rows(link.call(CMD_FC, bytes([FC_OP_VOOC, page])).payload)
    s["cmds"] = cmds
    return {"vooc": s}


def render_vooc(v):
    state = ("on" if v["enabled"] else "off") + (", running" if v["running"] else ", idle")
    lines = [f"vooc monitor {state} (passive inline; raw words, names are guesses)",
             f"  sessions {v['sessions']}" + (" (one active)" if v["session_active"] else "")
             + f", wakes {v['wakes']}, partials {v['partials']}, edges {v['edges']}, frames {v['frames']}",
             f"  last session: handshake {'yes' if v['handshake'] else 'no'}"
             + (f" (ident {v['ident']} reply {v['ident_reply']}, {v['hs_pairs']} pairs)" if v["handshake"] else "")
             + f", pairs {v['pairs']}"]
    r, p = v["r82"], v["p82_us"]
    if r["n"]:
        lines.append(f"  0x82 replies n={r['n']} last {r['last']} min {r['min']} max {r['max']}")
    if p["n"]:
        lines.append(f"  0x82 period last {p['last'] / 1000:.1f} ms, mean {p['mean'] / 1000:.1f} ms (n={p['n']})")
    for c in v["cmds"]:
        lines.append(f"  {c['cmd']}  x{c['count']:<4} last {c['last'] or '-'}")
    if v.get("stalled"):
        st = v["stall"]
        lines.append(f"  stalled on {st['cmd']}, {st['silent']} silent replies")
    if v["other"]:
        lines.append(f"  other commands: {v['other']} pairs (table full)")
    g = v.get("guard", {})
    if g.get("paused"):
        lines.append(f"  paused: data traffic on D+/D-, retry in {g['retry_ms'] / 1000:.1f} s")
    if g.get("storms"):
        lines.append(f"  storms {g['storms']} (last {g['last_edges']} edges in {g['last_ms']} ms)")
    return "\n".join(lines)
# --- end vooc-monitor ---


# --- svooc-trigger ---
# FC op 5: the guarded NO-LOAD SuperVOOC trigger (k2/fastcharge/svooc_trig.hpp). The K2 stands in for a phone and
# answers the adapter's commands on D- with the words captured from a OnePlus 15; nothing draws current. The firmware
# refuses or aborts on its own guards (k2/fastcharge/svooc_run.hpp); this side only starts it, keeps the lease alive by
# polling, sends `stop` on Ctrl-C and prints the report. The name lists follow svooc_run.hpp / svooc_script.hpp in order.
FC_OP_SVOOC = 5
SVOOC_STATUS, SVOOC_START, SVOOC_STOP, SVOOC_LOG = 0, 1, 2, 3
SVOOC_USB_A = 4                 # start flags bit 2: waive the far-sink refusal (legacy A port, no PD anywhere)
SVOOC_PHONE = 8                 # start flags bit 3: answer like a phone (ramp, escapes, moving 0x82 word)
SVOOC_PROBE = 16                # start flags bit 4: the ceiling probe (0x86 ladder); not with the phone profile
SVOOC_PROFILES = ["fixed", "phone", "probe"]   # svooc::Profile (include/k2/fastcharge/svooc_script.hpp)
SVOOC_ASKS_HEADER, SVOOC_ASK_BYTES = 4, 5      # status page 2: profile(1) ceiling_word(2) n(1), then n x t_ms(2) word(2) polls_after(1)
SVOOC_MA_PER_COUNT = 100        # a 0x86 word counts 100 mA
SVOOC_SUMMARY_BYTES = 35        # the base layout; a 36th byte (inline cause) is read when the firmware sends it
SVOOC_SUMMARY_CAUSE = 35
SVOOC_SUMMARY_EXT = 36          # 36..44, read when the firmware sends them: i86_first i86_esc r82 vtarget(2) esc_at_s escape esc_t(2)
SVOOC_SUMMARY_EXT_BYTES = 45
SVOOC_SUMMARY_DIAG = 45         # 45..53, read when the firmware sends them: edges(2) last_edge_ms(2) poll_gap_max_ms(2) rec_edges(2) rec_end
SVOOC_SUMMARY_DIAG_BYTES = 54
SVOOC_REC_ENDS = ["recording", "full", "idle", "detach", "timeout", "cancelled", "storm", "released"]   # edges::End
SVOOC_NO_REC = "no recording kept: another tool took its RAM, so the counters and pairs of this run are gone"
SVOOC_TIMING_BYTES = 15         # status page 1: stall_us(4) at_ms(2) stage(1) ticked_ms(2) rel_timer rel_loop rel_edge (2 each)
SVOOC_MASKED_MS = 5             # a stage this much longer than the ms clock moved ran with interrupts masked
STAGE_NAMES = ["none", "idle", "usb", "shell", "msc", "remote", "capture", "fctrig", "transcap", "service", "buttons",
               "fusb302", "power", "psource", "dpsniff", "pdtrace", "diaglive", "adc", "loopguard", "accel", "fastcharge",
               "boottrace", "session", "rdcomeback", "handback", "rescan", "survey", "bbpersist", "reportcard",
               "bootscreen", "ui", "stack", "heartbeat", "battery", "memstat", "eekeep", "specsave", "fsprep", "jstage", "guard"]   # k2::stage::Id (include/k2/core/stage_meter.hpp)
SVOOC_START_EXT = 10            # the start request with the responder parameters (op 5 / 1 / flags / cap / 6 bytes)
SVOOC_I86_DEFAULT, SVOOC_I86_MIN, SVOOC_I86_MAX = 0x005, 1, 0x023   # the 0x86 answer, a count of about 100 mA
SVOOC_R82_DEFAULT, SVOOC_R82_MAX = 0x051, 0x07E                    # the steady 0x82 answer (0x07F is the escape word)
SVOOC_VTARGET_MAX_MV = 11000
SVOOC_ESCAPES = ["off", "armed", "sent", "got 86", "no 86"]
SVOOC_LOG_HEADER = 5            # kept(2) from(2) n(1), then n rows of cmd(1) word(2) t_ms(2) vbus_mv(2)
SVOOC_LOG_ROW = 7
SVOOC_SHOWN_PAIRS = 40          # svooc-trigger / svooc-status print the first pairs; `svooc-log` reads the whole list
SVOOC_CAP_MAX_S = 20
SVOOC_NO_WORD = 0xFFFF
SVOOC_STAGES = ["idle", "wake", "listen", "rest", "answer", "exit", "done"]
SVOOC_REFUSALS = ["none", "not confirmed", "D+/D- busy", "no host link", "no power monitor", "sink on the bottom port",
                  "inline mode", "PD contract not own 5 V", "current over 50 mA", "VBUS not 5 V", "no RAM: shared buffer in use",
                  "USB-A waiver but PD is active"]
SVOOC_ABORTS = ["none", "VBUS over 12 V", "current over 50 mA", "charger off-script", "host gone", "power monitor lost",
                "sink appeared", "PD contract appeared", "D+/D- edge storm", "no adapter answer", "time cap", "stopped", "PD contract lost", "PD contract changed"]
# svooc_ceiling::abort_word: the Results row's short form of each abort (at most 10 characters)
SVOOC_ABORT_WORDS = ["", "over 12V", "current", "off-script", "host gone", "no monitor", "sink", "PD", "edge storm", "no adapter",
                     "time cap", "stopped", "PD lost", "PD changed"]
SVOOC_CONTRACTS = ["none", "own 5 V", "other"]
SVOOC_INLINE_REFUSAL = SVOOC_REFUSALS.index("inline mode")
SVOOC_INLINE_ABORT = SVOOC_ABORTS.index("sink appeared")
SVOOC_PHASES = ["ident", "handshake", "ramp"]


def _svooc_cap(text):
    try:
        n = int(text)
    except ValueError:
        raise argparse.ArgumentTypeError(f"not a number of seconds: {text!r}") from None
    if not 0 <= n <= SVOOC_CAP_MAX_S:
        raise argparse.ArgumentTypeError(f"{n} is outside 0..{SVOOC_CAP_MAX_S} (0 = the full {SVOOC_CAP_MAX_S} s)")
    return n


def _svooc_ranged(lo, hi, what):
    """argparse type: an integer (decimal or 0x hex) in lo..hi."""
    def parse(text):
        try:
            n = int(text, 0)
        except ValueError:
            raise argparse.ArgumentTypeError(f"not a number: {text!r}") from None
        if not lo <= n <= hi:
            raise argparse.ArgumentTypeError(f"{what} {n} is outside {lo}..{hi}")
        return n
    return parse


def svooc_start_payload(a):
    """The start request: the 4-byte original when every responder parameter is at its default (an older firmware keeps
    working), else the 10-byte extended one."""
    flags = (FC_CONFIRM | (SVOOC_USB_A if a.usb_a else 0) | (SVOOC_PHONE if getattr(a, "phone", False) else 0) |
             (SVOOC_PROBE if getattr(a, "probe", False) else 0))
    first = getattr(a, "i86_first", None)
    esc = getattr(a, "i86", None)
    r82, vtarget, at = getattr(a, "r82", None), getattr(a, "vtarget", None), getattr(a, "i86_at", None)
    if all(v is None for v in (first, esc, r82, vtarget, at)):
        return bytes([FC_OP_SVOOC, SVOOC_START, flags, a.cap])
    first = SVOOC_I86_DEFAULT if first is None else first
    esc = SVOOC_I86_DEFAULT if esc is None else esc
    r82 = SVOOC_R82_DEFAULT if r82 is None else r82
    vtarget, at = vtarget or 0, at or 0
    return bytes([FC_OP_SVOOC, SVOOC_START, flags, a.cap, first, esc, r82, vtarget & 255, vtarget >> 8, at])


def decode_svooc_summary(p):
    _need(p, SVOOC_SUMMARY_BYTES, "svooc")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    name = lambda names, i: names[i] if i < len(names) else str(i)
    cause = name(INLINE_CAUSES, p[SVOOC_SUMMARY_CAUSE]) if len(p) > SVOOC_SUMMARY_CAUSE else "none"
    refusal, abort = name(SVOOC_REFUSALS, p[1]), name(SVOOC_ABORTS, p[2])
    if cause != "none" and p[1] == SVOOC_INLINE_REFUSAL:   # what latched the inline state, e.g. "inline mode (cause: far rd)"
        refusal += f" (cause: {cause})"
    if cause != "none" and p[2] == SVOOC_INLINE_ABORT:
        abort += f" (cause: {cause})"
    ext = {}
    if len(p) >= SVOOC_SUMMARY_EXT_BYTES:   # a firmware that reports its responder parameters and the escape outcome
        o = SVOOC_SUMMARY_EXT
        ext = {"params": {"i86_first": f"0x{p[o]:03X}", "i86_esc": f"0x{p[o + 1]:03X}", "r82": f"0x{p[o + 2]:03X}",
                          "vtarget_mv": u16(o + 3), "esc_at_s": p[o + 5]},
               "escape": name(SVOOC_ESCAPES, p[o + 6]), "escape_t_ms": u16(o + 7)}
    if len(p) >= SVOOC_SUMMARY_DIAG_BYTES:   # a firmware that reports the wire's edges, the main-loop gap and the recording
        o = SVOOC_SUMMARY_DIAG
        ext["diag"] = {"edges": u16(o), "last_edge_ms": u16(o + 2), "poll_gap_max_ms": u16(o + 4), "rec_edges": u16(o + 6),
                       "rec_end": name(SVOOC_REC_ENDS, p[o + 8])}
    return {**ext, "stage": name(SVOOC_STAGES, p[0]), "refusal": refusal, "abort": abort, "inline_cause": cause,
            "wakes": p[3], "accepted": bool(p[4] & 1), "exit_checked": bool(p[4] & 2), "exit_ok": bool(p[4] & 4),
            "driving": bool(p[4] & 8), "usb_a_waiver": bool(p[4] & 16), "phase": name(SVOOC_PHASES, p[5]), "off_run": p[6],
            "last_cmd": f"0x{p[7]:02X}",
            "commands": u16(8), "replies": u16(10), "missed": u16(12), "cut": u16(14), "partials": u16(16),
            "pairs_total": u16(18), "pairs_kept": p[20], "cap_ms": u16(21), "elapsed_ms": u16(23),
            "vbus_start_mv": u16(25), "vbus_max_mv": u16(27), "vbus_exit_mv": u16(29), "ibus_max_ma": u16(31),
            "contract_start": name(SVOOC_CONTRACTS, p[33]), "contract_end": name(SVOOC_CONTRACTS, p[34])}


def decode_svooc_log(p):
    """One log page -> (kept, from, rows); each row is the pair's index, wake-relative time, VBUS and the two words."""
    _need(p, SVOOC_LOG_HEADER, "svooc log")
    kept, first, n = int.from_bytes(p[0:2], "little"), int.from_bytes(p[2:4], "little"), p[4]
    _need(p, SVOOC_LOG_HEADER + SVOOC_LOG_ROW * n, "svooc log")
    rows = []
    for i in range(n):
        o = SVOOC_LOG_HEADER + SVOOC_LOG_ROW * i
        word = int.from_bytes(p[o + 1:o + 3], "little")
        rows.append({"i": first + i, "t_ms": int.from_bytes(p[o + 3:o + 5], "little"),
                     "vbus_mv": int.from_bytes(p[o + 5:o + 7], "little"), "cmd": f"0x{p[o]:02X}",
                     "word": None if word == SVOOC_NO_WORD else f"0x{word:03X}"})
    return kept, first, rows


def svooc_log(link, start=0, count=None):
    """The run's command>reply pairs from index `start` (at most `count`), paged 7 rows per request."""
    kept, rows, i = 0, [], start
    while True:
        kept, first, page = decode_svooc_log(link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_LOG, i & 255, i >> 8])).payload)
        rows += page
        i = first + len(page)
        if not page or i >= kept or (count is not None and len(rows) >= count):
            break
    return kept, (rows if count is None else rows[:count])


def decode_svooc_timing(p):
    """Status page 1 (src/core/remote_proto.cpp encode_svooc_timing)."""
    u16 = lambda o: p[o] | p[o + 1] << 8
    stage = STAGE_NAMES[p[6]] if p[6] < len(STAGE_NAMES) else str(p[6])
    return {"stall_us": int.from_bytes(p[0:4], "little"), "stall_at_ms": u16(4), "stall_stage": stage,
            "stall_ticked_ms": u16(7), "rel_timer": u16(9), "rel_loop": u16(11), "rel_edge": u16(13)}


def svooc_amps(word):
    """A 0x86 word as amps text: 100 mA per count, e.g. 0x03F -> '6.3 A'."""
    return f"{word * SVOOC_MA_PER_COUNT / 1000:.1f} A"


def decode_svooc_asks(p):
    """Status page 2 (src/core/remote_proto.cpp encode_svooc_asks): the 0x86 asks and the ceiling. The ceiling is the
    highest ask the adapter kept the session going under: the K2's own word, never a measured or a drawn current."""
    _need(p, SVOOC_ASKS_HEADER, "svooc asks")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    n = p[3]
    _need(p, SVOOC_ASKS_HEADER + SVOOC_ASK_BYTES * n, "svooc asks")
    asks = []
    for i in range(n):
        o = SVOOC_ASKS_HEADER + SVOOC_ASK_BYTES * i
        asks.append({"t_ms": u16(o), "word": f"0x{u16(o + 2):03X}", "ma": u16(o + 2) * SVOOC_MA_PER_COUNT, "polls_after": p[o + 4]})
    word = u16(1)
    return {"profile": SVOOC_PROFILES[p[0]] if p[0] < len(SVOOC_PROFILES) else str(p[0]),
            "ceiling": {"word": word, "ma": word * SVOOC_MA_PER_COUNT} if word else None, "asks": asks}


def _svooc_read(link):
    s = decode_svooc_summary(link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STATUS, 0])).payload)
    try:   # page 1, the timing diagnostics (a firmware without it answers BadArg)
        p = link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STATUS, 1])).payload
        if len(p) >= SVOOC_TIMING_BYTES:
            s["timing"] = decode_svooc_timing(p)
    except RemoteError as e:
        if e.status != STATUS_BAD_ARG:
            raise
    try:   # page 2, the 0x86 asks and the ceiling (a firmware without it answers BadArg)
        s.update(decode_svooc_asks(link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STATUS, 2])).payload))
    except RemoteError as e:
        if e.status != STATUS_BAD_ARG:
            raise
    kept, s["pairs"] = svooc_log(link, 0, SVOOC_SHOWN_PAIRS) if s["pairs_kept"] else (0, [])
    s["pairs_kept"] = kept   # the summary's count saturates at 255
    return s


def cmd_fc_svooc(link, a, sleep=time.sleep, poll_s=0.25):
    if a.fc_cmd == "svooc-status":
        return {"svooc": _svooc_read(link)}
    if a.fc_cmd == "svooc-log":
        kept, pairs = svooc_log(link, a.start, a.count)
        head = decode_svooc_summary(link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STATUS, 0])).payload)   # for the header
        out = {"kept": kept, "start": a.start, "pairs": pairs}
        if head.get("diag", {}).get("rec_end") == "released":
            out["lost"] = True
            return {"svooc_log": out}
        for k in ("params", "escape", "escape_t_ms"):
            if k in head:
                out[k] = head[k]
        return {"svooc_log": out}
    if a.fc_cmd == "svooc-stop":
        link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STOP]))
        return {"svooc": _svooc_read(link)}
    if not a.confirm:
        raise FcRefused("the SuperVOOC trigger answers the adapter on D- and the adapter may raise VBUS (up to the 12 V "
                        "guard): add --confirm (SUPERVOOC adapter alone, NO load, nothing else on the K2)")
    if getattr(a, "i86", None) is not None and not getattr(a, "i86_at", None):
        raise FcRefused("--i86 answers the 0x86 that follows the escape: add --i86-at S (--i86-first sets the post-handshake answer)")
    if getattr(a, "vtarget", None) and getattr(a, "r82", None) is not None:
        raise FcRefused("--vtarget (closed loop) replaces --r82 (constant): give one of them")
    try:
        link.call(CMD_FC, svooc_start_payload(a))
    except RemoteError as e:
        if e.status == STATUS_BUSY and len(e.payload) >= SVOOC_SUMMARY_BYTES:
            raise FcRefused(f"svooc trigger refused: {decode_svooc_summary(e.payload)['refusal']}") from e
        raise
    # Every status read is a request, so it holds the lease; the firmware ends the run itself (guards, cap, exit watch).
    stopped = False
    while True:
        try:
            sleep(poll_s)
            s = decode_svooc_summary(link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STATUS, 0])).payload)
            if s["stage"] in ("done", "idle"):
                break
        except KeyboardInterrupt:
            if stopped:
                raise
            link.call(CMD_FC, bytes([FC_OP_SVOOC, SVOOC_STOP]))
            stopped = True
    return {"svooc": _svooc_read(link)}


def _svooc_params_lines(s):
    """The responder's operator parameters and the escape outcome, when the firmware reported them."""
    pm = s.get("params")
    if not pm:
        return []
    r82 = (f"closed loop to {pm['vtarget_mv']} mV (0x82 word from the measured VBUS)" if pm["vtarget_mv"]
           else f"constant {pm['r82']}")
    lines = [f"  responder: 0x86 answer {pm['i86_first']} after the handshake, 0x82 answer {r82}"]
    if pm["esc_at_s"]:
        when = f" at {s['escape_t_ms']} ms" if s["escape_t_ms"] else ""
        lines.append(f"  escape at {pm['esc_at_s']} s (0x07F{when}), then 0x86 answered {pm['i86_esc']}: {s['escape']}")
    return lines


def _svooc_ceiling_lines(s):
    """The 0x86 asks and the ceiling (status page 2), when the firmware reported them. The words are the K2's own."""
    if "asks" not in s:
        return []
    if s["ceiling"]:
        v = s["vbus_max_mv"]
        volts = f", VBUS peaked {v / 1000:.1f} V" if v > 5500 else ""
        head = (f"  ceiling {svooc_amps(s['ceiling']['word'])} (0x{s['ceiling']['word']:03X}) of the {s['profile']} profile{volts}: "
                "the highest 0x86 ask the charger kept the session going under, not a drawn current")
    else:
        head = f"  no ceiling: the charger did not keep the {s['profile']} profile's session going past any 0x86 ask"
    lines = [head]
    if s["asks"]:
        lines.append("  0x86 asks (t ms after the wake, word, 82 polls kept after it): " +
                     "; ".join(f"{a['t_ms']} {a['word']} {a['polls_after']}" for a in s["asks"]))
    return lines


def render_svooc(s):
    lines = [f"svooc trigger {s['stage']}: " + (f"ended by {s['abort']}" if s["abort"] != "none" else "running")
             + f" after {s['elapsed_ms'] / 1000:.1f} s (cap {s['cap_ms'] / 1000:.0f} s), wakes {s['wakes']}"]
    lost = s.get("diag", {}).get("rec_end") == "released"
    accepted = f"  handshake accepted: {'yes' if s['accepted'] else 'no'}"
    lines.append(f"{accepted}; {SVOOC_NO_REC}" if lost else
                 f"{accepted} (phase {s['phase']}); commands {s['commands']}, "
                 f"replies {s['replies']}, missed {s['missed']}, cut {s['cut']}, partials {s['partials']}")
    exit_txt = ("not checked yet" if not s["exit_checked"] else
                f"{s['vbus_exit_mv']} mV" + ("" if s["exit_ok"] else " - STILL ABOVE 5.5 V after the exit watch"))
    lines.append(f"  VBUS start {s['vbus_start_mv']} mV, max {s['vbus_max_mv']} mV, exit {exit_txt}; "
                 f"max |I| {s['ibus_max_ma']} mA")
    lines.append(f"  PD contract: start {s['contract_start']}, end {s['contract_end']}")
    d = s.get("diag")
    if not lost:   # the responder's part went with the recording
        lines += _svooc_params_lines(s)
        lines += _svooc_ceiling_lines(s)
    if d and not lost:
        lines.append(f"  diag: {d['edges']} edges to the wire, the last at {d['last_edge_ms']} ms after the wake; "
                     f"longest main-loop gap {d['poll_gap_max_ms']} ms; Black Box recording {d['rec_edges']} edges, "
                     f"ended {d['rec_end']}")
    t = s.get("timing")
    if t:
        masked = t["stall_us"] // 1000 - t["stall_ticked_ms"]
        clock = f"ms clock +{t['stall_ticked_ms']}" + (f": interrupts masked ~{masked} ms" if masked > SVOOC_MASKED_MS else "")
        lines.append(f"  timing: longest main-loop stage {t['stall_stage']} {t['stall_us'] / 1000:.1f} ms at "
                     f"{t['stall_at_ms']} ms after the wake ({clock}); D- let go by the timer {t['rel_timer']}, "
                     f"the main loop {t['rel_loop']}, the next frame {t['rel_edge']}")
    if s["usb_a_waiver"]:
        lines.append("  far-sink / inline check waived (USB-A): the operator's waiver, no PD anywhere at the start")
    if s["inline_cause"] != "none":
        lines.append(f"  inline latch cause: {s['inline_cause']}")
    if s["pairs"]:
        words = [f"{p['cmd'][2:]}>{p['word'][2:] if p['word'] else '---'}" for p in s["pairs"]]
        more = "; the whole list: `fc svooc-log`" if s["pairs_kept"] > len(words) else ""
        lines.append(f"  pairs ({len(words)} of {s['pairs_total']}, cmd>reply, --- = not answered{more}):")
        lines += ["    " + " ".join(words[i:i + 8]) for i in range(0, len(words), 8)]
    return "\n".join(lines)


def render_svooc_log(r):
    if r.get("lost"):
        return f"svooc pairs: {SVOOC_NO_REC}"
    lines = [f"svooc pairs: {len(r['pairs'])} shown of {r['kept']} kept (from {r['start']}); t = ms after the wake, "
             "VBUS when the pair closed, cmd>reply, --- = not answered"]
    lines += _svooc_params_lines(r)
    for p in r["pairs"]:
        vbus = f"{p['vbus_mv'] / 1000:5.2f} V" if p["vbus_mv"] else "   -   "
        lines.append(f"  {p['i']:4d} {p['t_ms']:6d} ms {vbus}  {p['cmd'][2:]}>{p['word'][2:] if p['word'] else '---'}")
    return "\n".join(lines)
# --- end svooc-trigger ---


def cmd_fc(link, a):
    if a.fc_cmd == "vooc":   # vooc-monitor
        return cmd_fc_vooc(link, a)
    if a.fc_cmd.startswith("svooc-"):   # svooc-trigger
        return cmd_fc_svooc(link, a)
    if a.fc_cmd == "status":
        payload = bytes([FC_OP_STATUS])
    elif a.fc_cmd == "reset":
        payload = bytes([FC_OP_RESET])
    elif a.fc_cmd == "scan":
        if not a.confirm:
            raise FcRefused("the scan goes up to 9 V on the output: add --confirm "
                            "(known charger, nothing valuable attached)")
        payload = bytes([FC_OP_SCAN, FC_CONFIRM | (FC_ALLOW_INLINE if a.allow_inline else 0)])
    else:
        mv = round(a.volts * 1000)
        if not 0 < mv <= 0xFFFF:
            raise FcRefused(f"bad voltage {a.volts}")
        if mv > FC_SAFE_MV and not a.confirm:
            raise FcRefused(f"{a.volts:g} V is above 5 V: add --confirm "
                            "(known charger, nothing valuable attached)")
        if a.allow_inline and not a.confirm:
            raise FcRefused("--allow-inline drives D+/D- with a sink possibly attached, at any voltage: "
                            "it needs --confirm too (both flags)")
        payload = bytes([FC_OP_TRIGGER, FC_PROTOS.index(a.proto)]) + mv.to_bytes(2, "little") + bytes([(FC_CONFIRM if a.confirm else 0) | (FC_ALLOW_INLINE if a.allow_inline else 0)])
    try:
        return decode_fc(link.call(CMD_FC, payload).payload)
    except RemoteError as e:
        # A refusal reads BadArg; the status call names the reason (e.g. "PD or load active").
        if a.fc_cmd in ("scan", "trigger"):
            why = decode_fc(link.call(CMD_FC, bytes([FC_OP_STATUS])).payload)["fail"]
            if why != "none":
                raise FcRefused(f"{why}" + (" (a PD contract or load is behind the K2: add --allow-inline "
                                            "only if you accept the risk)" if why == "PD or load active" else "")) from e
        raise


STORE_ERRS = ["Ok", "Full", "BadSlot", "Empty", "Invalid", "TooBig", "Foreign", "FlashRefused", "FlashBusy",
              "FlashKey", "FlashProgram", "FlashWriteProtect", "FlashVerify"]   # k2::store::Err
class StoreFailed(Exception):
    pass


STORE_OP_READ_LOG = 8   # remote_proto.hpp kStoreReadLog: [8, off u16] -> off(2) total(2) n(1) data


def read_saved_log(link):
    """The saved log snapshot (/log.txt, written by `store save-log`) as bytes, read in chunks; b"" when none."""
    out, off, total = bytearray(), 0, None
    while total is None or off < total:
        p = link.call(CMD_STORE, bytes([STORE_OP_READ_LOG]) + off.to_bytes(2, "little")).payload
        _need(p, 5, "store read-log")
        total, n = int.from_bytes(p[2:4], "little"), p[4]
        _need(p, 5 + n, "store read-log")
        if n == 0:
            break
        out += p[5:5 + n]
        off += n
    return bytes(out)


def cmd_store(link, a):
    """Explicit flash-store actions; the K2 only writes flash when asked here."""
    if a.store_cmd == "read-log":
        data = read_saved_log(link)
        r = {"action": "read-log", "bytes": len(data), "text": data.decode("latin-1")}
        if getattr(a, "out", None):
            Path(a.out).write_bytes(data)
            r["file"] = a.out
        return r
    payload = bytes([{"list": 0, "save-emarker": 1, "save-log": 3}[a.store_cmd]])
    p = link.call(CMD_STORE, payload).payload
    _need(p, 8, "store")
    err = p[0]
    r = {"err": STORE_ERRS[err] if err < len(STORE_ERRS) else str(err), "count": p[1],
         "native_slot": bool(p[2] & 1), "foreign": bool(p[2] & 2), "saved_log": bool(p[2] & 4),
         "slot": p[3], "log_len": int.from_bytes(p[4:6], "little"), "bank": p[6], "native_records": p[7], "action": a.store_cmd}
    if p[2] & 8:
        r["cut"] = True   # save-emarker: the cable answered more than a clone holds
    if err:
        raise StoreFailed(f"store {a.store_cmd}: {r['err']}")
    return r


def cmd_cable_r(link, a):
    """The cable in a CT003 four-wire load (tools/cable_r.py): reads GET_STATE only."""
    def read():
        return {**decode_state(link.call(CMD_GET_STATE).payload), "busy": (_state_part(link, 1, decode_session) or {}).get("busy", "none")}
    return cable_r.measure(read, time.monotonic, time.sleep, a.wait, lambda text: print(text, file=sys.stderr, flush=True))


def cmd_qrtest(link, a):
    """The QR scan-test rig (Cmd::QrTest): list the fit table, stop the test screen, or show one full-screen test QR."""
    args = a.args
    if args[0] == "list":
        if len(args) != 1:
            raise SystemExit("qrtest list takes no arguments")
        chunks, off, total = [], 0, None
        while total is None or off < total:
            p = link.call(CMD_QRTEST, bytes([QRTEST_LIST]) + off.to_bytes(2, "little")).payload
            _need(p, 5, "qrtest list")
            n = p[4]
            _need(p, 5 + n, "qrtest list")
            if int.from_bytes(p[0:2], "little") != off:
                raise FrameError("qrtest list: the reply answers a different window; the firmware does not match this tool")
            if total is not None and int.from_bytes(p[2:4], "little") != total:
                raise FrameError("qrtest list: the table length changed between chunks; run it again")
            total = int.from_bytes(p[2:4], "little")
            chunks.append(bytes(p[5:5 + n]))
            off += n
            if n == 0:
                break
        text = b"".join(chunks).decode("ascii")
        if len(text) != total:
            raise FrameError(f"qrtest list: got {len(text)} of {total} bytes")
        return {"qrtest_list": text}
    if args[0] == "stop":
        if len(args) != 1:
            raise SystemExit("qrtest stop takes no arguments")
        p = link.call(CMD_QRTEST, bytes([QRTEST_STOP])).payload
        _need(p, 1, "qrtest stop")
        return {"qrtest_stop": bool(p[0])}
    if len(args) not in (2, 3):
        raise SystemExit("usage: qrtest list | qrtest stop | qrtest VERSION PX [QUIET]")
    try:
        version, px = int(args[0]), int(args[1])
        quiet = int(args[2]) if len(args) == 3 else 4
    except ValueError:
        raise SystemExit("qrtest: VERSION, PX and QUIET are integers")
    if not (1 <= version <= 40 and 2 <= px <= 3 and 1 <= quiet <= 4):
        raise SystemExit("qrtest: version 1..40, px 2..3, quiet 1..4 (the K2 also checks the box fit and answers the reason)")
    p = link.call(CMD_QRTEST, bytes([QRTEST_SHOW, version, px, quiet])).payload
    _need(p, 3, "qrtest show")
    return {"qrtest_show": {"version": p[0], "px": p[1], "quiet": p[2]}}


def _name_of(table, i):
    return table[i] if i < len(table) else i


def ufcs_status(link):
    """Status block of CMD_UFCS: state, last verdict / class, the last probe start refusal, blob length."""
    return decode_ufcs_status(link.call(CMD_UFCS, bytes([UFCS_STATUS])).payload)


def decode_ufcs_status(p):
    _need(p, 7, "ufcs status")
    return {"state": _name_of(UFCS_STATES, p[0]), "verdict": _name_of(UFCS_VERDICTS, p[1]),
            "class": _name_of(UFCS_CLASSES, p[2]), "start": _name_of(UFCS_STARTS, p[3]),
            "blob_len": p[4] | p[5] << 8, "fields": p[6]}


def decode_ufcs_field(p):
    _need(p, 17, "ufcs field")
    u = lambda o: int.from_bytes(p[o:o + 4], "little")
    name = UFCS_FIELDS[p[0]][0] if p[0] < len(UFCS_FIELDS) else p[0]
    return {"field": name, "value": u(1), "lo": u(5), "hi": u(9), "default": u(13)}


def ufcs_field_index(name):
    for i, f in enumerate(UFCS_FIELDS):
        if f[0] == name:
            return i
    raise SystemExit(f"unknown ufcs field {name!r}; fields: " + " ".join(f[0] for f in UFCS_FIELDS))


def ufcs_set(link, name, value):
    return decode_ufcs_field(link.call(CMD_UFCS, bytes([UFCS_SET, ufcs_field_index(name)]) + int(value).to_bytes(4, "little")).payload)


def ufcs_get(link, name):
    return decode_ufcs_field(link.call(CMD_UFCS, bytes([UFCS_GET, ufcs_field_index(name)])).payload)


def ufcs_read_blob(link):
    """The probe result blob, read in kUfcsChunk pieces."""
    out = bytearray()
    total = None
    while total is None or len(out) < total:
        p = link.call(CMD_UFCS, bytes([UFCS_READ]) + len(out).to_bytes(2, "little")).payload
        _need(p, 5, "ufcs read")
        total = p[2] | p[3] << 8
        n = p[4]
        _need(p, 5 + n, "ufcs read")
        if n == 0:
            break
        out += p[5:5 + n]
    return bytes(out)


UFCS_BLOB_HEADER = 38


def decode_ufcs_blob(b):
    """Probe result blob (k2/fastcharge/ufcs_probe.hpp): header, then events {ms u16, kind u8 (0 TX, 1 RX), n u8, bytes}."""
    _need(b, UFCS_BLOB_HEADER, "ufcs blob")
    u = lambda o: int.from_bytes(b[o:o + 2], "little")
    s = lambda o: int.from_bytes(b[o:o + 2], "little", signed=True)
    r = {"version": b[0], "state": _name_of(UFCS_STATES, b[1]), "verdict": _name_of(UFCS_VERDICTS, b[2]),
         "class": _name_of(UFCS_CLASSES, b[3]),
         "hs_us": {"rise1": s(4), "fall1": s(6), "rise2": s(8), "fall2": s(10), "final": s(12)},
         "tx_frames": b[14], "rx_frames": b[15], "rx_bytes": u(16),
         "errors": {"framing": u(18), "noise": u(20), "overrun": u(22), "parity": u(24)},
         "vbus_mv": {"start": u(26), "min": u(28), "max": u(30)}, "total_ms": u(32), "log_bytes": u(34),
         "truncated": bool(b[36] & 1), "events": []}
    off = UFCS_BLOB_HEADER
    end = min(len(b), UFCS_BLOB_HEADER + r["log_bytes"])
    while off + 4 <= end:
        n = b[off + 3]
        if off + 4 + n > end:
            break
        r["events"].append({"ms": u(off), "dir": "tx" if b[off + 2] == 0 else "rx", "hex": b[off + 4:off + 4 + n].hex()})
        off += 4 + n
    return r


def _ufcs_fields(name, b):
    """The decoded fields of an information payload, {} when its length has no layout (reference 4.2)."""
    w = lambda o: b[o] << 8 | b[o + 1]
    temp = lambda v: v - 50 if v else None
    if name == "source_info" and len(b) == 8:
        return {"output_mv": w(4) * 10, "output_ma": w(6) * 10, "internal_temp_c": temp(b[2]), "port_temp_c": temp(b[3]),
                "sink_info_period_ms": (b[1] & 0xF) * 100}
    if name == "device_info" and len(b) == 8:
        return {"vendor_id": w(0), "vendor_defined_id": w(2), "hw_version": w(4), "sw_version": w(6)}
    if name == "cable_info" and len(b) == 10:
        return {"vendor_id": w(0), "vendor_defined_id": w(2), "impedance_mohm": w(4), "max_mv": w(6) * 10, "max_ma": w(8) * 10}
    if name == "cable_info" and len(b) == 8:   # the 2022 layout
        return {"impedance_mohm": w(4), "max_mv": b[6] * 1000, "max_ma": b[7] * 1000}
    if name == "error_info" and len(b) == 4:
        bits = w(0) << 16 | w(2)
        return {"bits": bits, "faults": [UFCS_FAULTS.get(i, f"reserved bit {i}") for i in range(32) if bits >> i & 1]}
    return {}


def decode_ufcs_info(p):
    """live(1: 0 over, 1 running, 2 the last session was with another charger and nothing of it follows), then per question state, Refuse reason and payload length, and the payload bytes."""
    n = len(UFCS_ASKS)
    _need(p, 1 + 3 * n + 30, "ufcs info")
    live = p[0] == 1
    out = {"live": live}
    if p[0] == 2:
        out["other_charger"] = True
    for i, name in enumerate(UFCS_ASKS):
        status = _name_of(UFCS_ANSWERS, p[1 + i])
        q = {"status": "cut" if status == "pending" and not live else status}
        if status == "refused":
            code = p[1 + n + i]
            q.update(reason_code=code, reason=UFCS_REFUSE.get(code, "reserved"))
        off, size = UFCS_SLOTS[i]
        if status == "answered" and size:
            raw = bytes(p[1 + 3 * n + off:1 + 3 * n + off + min(p[1 + 2 * n + i], size)])
            q["raw"] = raw.hex()
            q.update(_ufcs_fields(name, raw))
        out[name] = q
    return out


def ufcs_info(link, ask=0, timeout=3.0):
    """The answers of the last session. ask: the live session asks its first `ask` questions (each once a session), waited for."""
    r = decode_ufcs_info(link.call(CMD_UFCS, bytes([UFCS_INFO, ask] if ask else [UFCS_INFO])).payload)
    end = time.monotonic() + timeout
    # An accepted Verify_Request may still get its Verify_Response (1 s): a second look once everything else is in.
    while ask and r["live"] and time.monotonic() < end and (
            any(r[n]["status"] in ("pending", "not-asked") for n in UFCS_ASKS[:ask]) or r["verify_request"]["status"] == "accepted"):
        time.sleep(0.1)
        r = decode_ufcs_info(link.call(CMD_UFCS, bytes([UFCS_INFO])).payload)
    return r


def render_ufcs(r):
    if "ufcs_info" in r:
        x = r["ufcs_info"]
        if x.get("other_charger"):
            return "no UFCS session with this charger yet (the last one was with another charger, its answers are not shown)"
        asked = any(x[name]["status"] != "not-asked" for name in UFCS_ASKS)
        lines = ["UFCS session running" if x["live"] else "no UFCS session running (" + ("answers of the last one)" if asked else "nothing asked yet)")]
        for name in UFCS_ASKS:
            q = dict(x[name])
            status = q.pop("status")
            tail = " ".join(f"{k}={v}" for k, v in q.items() if k != "reason_code")
            lines.append(f"{name}: {status}" + (f" {tail}" if tail else ""))
        return "\n".join(lines)
    if "ufcs" in r:
        s = r["ufcs"]
        return (f"ufcs probe {s['state']}, verdict {s['verdict']}, class {s['class']}, last start {s['start']}, "
                f"blob {s['blob_len']} bytes")
    if "ufcs_field" in r:
        f = r["ufcs_field"]
        return f"{f['field']} = {f['value']} (default {f['default']}, range {f['lo']}..{f['hi']})"
    if "ufcs_fields" in r:
        return "\n".join(f"{f['field']:<10} {f['value']:>7}  default {f['default']:>7}  range {f['lo']}..{f['hi']}"
                         for f in r["ufcs_fields"])
    x = r["ufcs_result"]
    h, e = x["hs_us"], x["errors"]
    lines = [f"verdict {x['verdict']}, handshake {x['class']} (rise1 {h['rise1']} fall1 {h['fall1']} rise2 {h['rise2']} "
             f"fall2 {h['fall2']} final {h['final']} us), VBUS {x['vbus_mv']['start']}/{x['vbus_mv']['min']}/{x['vbus_mv']['max']} mV, "
             f"{x['total_ms']} ms",
             f"tx {x['tx_frames']} frames, rx {x['rx_bytes']} bytes in {x['rx_frames']} frames, errors framing {e['framing']} "
             f"noise {e['noise']} overrun {e['overrun']} parity {e['parity']}" + (" (log truncated)" if x["truncated"] else "")]
    lines += [f"  {v['ms']:>5} ms {v['dir']} {v['hex']}" for v in x["events"]]
    return "\n".join(lines)


def cmd_ufcs(link, a):
    c = a.ufcs_cmd
    if c == "status":
        return {"ufcs": ufcs_status(link)}
    if c == "show":
        return {"ufcs_fields": [ufcs_get(link, f[0]) for f in UFCS_FIELDS]}
    if c == "get":
        return {"ufcs_field": ufcs_get(link, a.field)}
    if c == "set":
        return {"ufcs_field": ufcs_set(link, a.field, a.value)}
    if c in ("reset", "probe", "stop"):
        op = {"reset": UFCS_RESET, "probe": UFCS_PROBE, "stop": UFCS_STOP}[c]
        return {"ufcs": decode_ufcs_status(link.call(CMD_UFCS, bytes([op])).payload)}
    if c == "result":
        return {"ufcs_result": decode_ufcs_blob(ufcs_read_blob(link))}
    if c == "info":
        return {"ufcs_info": ufcs_info(link, len(UFCS_ASKS) if a.more else UFCS_ASKS_INFO if a.ask else 0)}
    raise SystemExit("unknown ufcs command")


# ---- PD limiter (k2/pd/pd_limiter.hpp): CMD_PD_LIMIT 0x4E ----
# Same order as pd::LimState / LimWhy / LimRefusal; tests/test_k2_remote.py checks the sync.
LIM_STATES = ["off", "armed", "negotiating", "pending", "injected", "limited"]
LIM_WHYS = ["none", "turned off", "detached", "EPR is not covered", "too many lists", "the charger resets", "the sink resets",
            "the sink ignores it", "not on this charger", "the charger refuses re-offers"]
LIM_REFUSALS = ["none", "limit outside 5..100 W", "another feature is running"]
LIM_OP_STATUS, LIM_OP_ARM, LIM_OP_OFF, LIM_OP_ARM_CFG, LIM_OP_CONFIG = 0, 1, 2, 3, 4


def _parse_tech_limit(spec, *, avs=False):
    """Parse 'off', '<V>V', '<A>A', or '<V>V/<A>A' -> (enabled, mv, ma); currents to 10 mA (0.25 A steps or an offer's maximum)."""
    s = spec.strip().lower()
    if s == "off":
        return False, 0, 0
    if s in ("on", "max"):
        return True, 0, 0
    mv, ma = 0, 0
    for part in s.split("/"):
        part = part.strip()
        if not part:
            raise SystemExit(f"pd-limit: empty field in '{spec}'")
        if part.endswith("v"):
            try:
                v = float(part[:-1])
            except ValueError:
                raise SystemExit(f"pd-limit: bad voltage '{part}'")
            val = int(round(v * 1000))
            if avs:
                if val not in (15000, 20000):
                    raise SystemExit("pd-limit: AVS voltage must be 15V or 20V")
            elif not (3300 <= val <= 21000 and val % 100 == 0):
                raise SystemExit("pd-limit: voltage out of 3.3..21.0 V (0.1 V steps)")
            mv = val
        elif part.endswith("a"):
            try:
                a = float(part[:-1])
            except ValueError:
                raise SystemExit(f"pd-limit: bad current '{part}'")
            val = int(round(a * 1000))
            if not (100 <= val <= 5000 and val % 10 == 0):
                raise SystemExit("pd-limit: current must be 0.1..5.0 A in 0.01 A steps")
            ma = val
        else:
            raise SystemExit(f"pd-limit: expected V or A suffix in '{part}'")
    return True, mv, ma


def decode_pd_limit(p):
    """48-byte status: armed state why injections rejects ignores forged_n req_pos (u8), limit_mw req_mw req_rdo (u32), 7 x u32 forged PDOs."""
    _need(p, 48, "pd-limit")
    u32 = lambda o: p[o] | p[o + 1] << 8 | p[o + 2] << 16 | p[o + 3] << 24
    n = min(p[6], 7)
    return {"armed": bool(p[0]), "state": _name_of(LIM_STATES, p[1]), "why": _name_of(LIM_WHYS, p[2]), "injections": p[3],
            "rejects": p[4], "ignores": p[5], "req_pos": p[7], "limit_mw": u32(8), "req_mw": u32(12), "req_rdo": u32(16),
            "forged": [u32(20 + 4 * i) for i in range(n)]}


def decode_pd_limit_config(p):
    """op 4: pd::lim_pack form, flags (1 Fixed, 2 PPS, 4 AVS) then V/A per kind as u16 mV/mA (0 = Max), limit_mw u32."""
    _need(p, 17, "pd-limit config")
    u16 = lambda o: p[o] | p[o + 1] << 8
    tech = lambda bit, o: {"enabled": bool(p[0] & bit), "max_mv": u16(o), "max_ma": u16(o + 2)}
    return {"fixed": tech(1, 1), "pps": tech(2, 5), "avs": tech(4, 9), "limit_mw": u16(13) | u16(15) << 16,
            "keep_cut": bool(p[0] & 8)}


def _tech_text(t):
    if not t["enabled"]:
        return "off"
    v = f"{t['max_mv'] / 1000:g}V" if t["max_mv"] else "Max V"
    i = f"{t['max_ma'] / 1000:g}A" if t["max_ma"] else "Max A"
    return f"{v}/{i}"


def cmd_pd_limit(link, a):
    """pd-limit <watts>|off|status|[set --fixed .. --pps .. --avs .. --watts ..]."""
    fixed_s = getattr(a, "fixed", None)
    pps_s = getattr(a, "pps", None)
    avs_s = getattr(a, "avs", None)
    watts_o = getattr(a, "watts", None)
    has_cfg = any(x is not None for x in (fixed_s, pps_s, avs_s, watts_o))
    what = a.what.lower() if getattr(a, "what", None) is not None else ("set" if has_cfg else "status")
    if what in ("status", "off") and not has_cfg:
        payload = bytes([LIM_OP_STATUS if what == "status" else LIM_OP_OFF])
    elif not has_cfg:
        try:
            mw = int(round(float(what) * 1000))
        except ValueError:
            raise SystemExit("pd-limit: watts, 'off', 'status', or --fixed/--pps/--avs")
        if not 5000 <= mw <= 100000:
            raise SystemExit("pd-limit: the limit is 5..100 W")
        payload = bytes([LIM_OP_ARM]) + mw.to_bytes(4, "little")
    else:
        if what not in ("set", "arm", "cfg"):
            raise SystemExit("pd-limit: combine --fixed/--pps/--avs/--watts with 'set' (not a positional wattage)")
        fx = _parse_tech_limit(fixed_s) if fixed_s is not None else (True, 0, 0)
        if fx[0] and fx[1] != 0 and fx[1] < 5000:
            raise SystemExit("pd-limit: Fixed voltage must be >= 5V")
        pp = _parse_tech_limit(pps_s) if pps_s is not None else (True, 0, 0)
        av = _parse_tech_limit(avs_s, avs=True) if avs_s is not None else (True, 0, 0)
        if not (fx[0] or pp[0] or av[0]):
            raise SystemExit("pd-limit: at least one of Fixed/PPS/AVS must stay enabled (use 'off')")
        mw = 0
        if watts_o is not None:
            mw = int(round(float(watts_o) * 1000))
            if not 5000 <= mw <= 100000:
                raise SystemExit("pd-limit: --watts is 5..100 W")
        if mw == 0 and fx == (True, 0, 0) and pp == (True, 0, 0) and av == (True, 0, 0):
            raise SystemExit("pd-limit: no limit specified")
        flags = (1 if fx[0] else 0) | (2 if pp[0] else 0) | (4 if av[0] else 0) | (8 if getattr(a, "keep_cut_low", False) else 0)
        payload = (bytes([LIM_OP_ARM_CFG, flags])
                   + fx[1].to_bytes(2, "little") + fx[2].to_bytes(2, "little")
                   + pp[1].to_bytes(2, "little") + pp[2].to_bytes(2, "little")
                   + av[1].to_bytes(2, "little") + av[2].to_bytes(2, "little")
                   + mw.to_bytes(4, "little"))
    s = decode_pd_limit(link.call(CMD_PD_LIMIT, payload).payload)
    if payload[0] == LIM_OP_STATUS and s["state"] != "off":
        try:   # firmware before op 4 answers BadArg: the status alone then
            s["config"] = decode_pd_limit_config(link.call(CMD_PD_LIMIT, bytes([LIM_OP_CONFIG])).payload)
        except RemoteError as e:
            if e.status != STATUS_BAD_ARG:
                raise
    return {"pd_limit": s}


def render_pd_limit(r):
    s = r["pd_limit"]
    head = f"pd-limit {s['state']}" + (f" ({s['why']})" if s["state"] == "off" and s["why"] != "none" else "")
    # Off keeps the last arm's numbers on the K2: the limit is none then. A per-tech limit (Max V/A) has no watt ceiling.
    limit = "limit none" if s["state"] == "off" else f"limit {s['limit_mw'] / 1000:g} W" if s["limit_mw"] else "no watt cap"
    lines = [head + f", {limit}, {s['injections']} lists, {s['rejects']} rejected, {s['ignores']} ignored"]
    if "config" in s:
        c = s["config"]
        cut = "keep 0.25A" if c["keep_cut"] else "drop"
        lines.append(f"  fixed {_tech_text(c['fixed'])}, pps {_tech_text(c['pps'])}, avs {_tech_text(c['avs'])}, cut {cut}")
    if s["req_pos"]:
        lines.append(f"  sink Request pos {s['req_pos']}: {s['req_mw'] / 1000:g} W (RDO 0x{s['req_rdo']:08X})")
    lines += [f"  forged pos {i + 1}: PDO 0x{x:08X}" for i, x in enumerate(s["forged"])]
    return "\n".join(lines)
# ---- end PD limiter ----


# ---- PD Stress (docs/features/PD_SPEC_CHECK.md): CMD_PD_STRESS 0x55 ----
def decode_pdstress_status(p):
    """19-byte status block: state stop start seq_idx seq_total seq_cur reboots (u8), transitions u16, elapsed_ms u32,
    score_cp u32 (hundredths of a point per 100 transitions), blob_len u16."""
    _need(p, 19, "pd-stress status")
    u16 = lambda o: p[o] | p[o + 1] << 8
    u32 = lambda o: u16(o) | u16(o + 2) << 16
    return {"state": _name_of(PDS_STATES, p[0]), "stop": _name_of(PDS_STOPS, p[1]), "start": _name_of(PDS_STARTS, p[2]),
            "seq_idx": p[3], "seq_total": p[4], "seq_cur": p[5], "reboots": p[6], "transitions": u16(7),
            "elapsed_ms": u32(9), "score_cp": u32(13), "score": u32(13) / 100.0, "blob_len": u16(17)}


def pdstress_status(link):
    return decode_pdstress_status(link.call(CMD_PD_STRESS, bytes([PDS_STATUS])).payload)


def pdstress_start(link, mask=0, cycles_pct=0, pace=0, max_s=0, max_trans=0, confirm=False):
    """Start a run. 0 in a numeric field means the K2's default. PD Stress sends many renegotiations, so it needs `confirm`."""
    if not confirm:
        raise SystemExit("pd-stress start renegotiates the charger hard (inside the PD rules): add --confirm")
    flags = PDS_FLAG_CONFIRM
    args = (int(mask).to_bytes(2, "little") + int(cycles_pct).to_bytes(2, "little") + bytes([int(pace)]) +
            int(max_s).to_bytes(2, "little") + int(max_trans).to_bytes(2, "little") + bytes([flags]))
    return decode_pdstress_status(link.call(CMD_PD_STRESS, bytes([PDS_START]) + args).payload)


def pdstress_stop(link):
    return decode_pdstress_status(link.call(CMD_PD_STRESS, bytes([PDS_STOP])).payload)


def pdstress_read_blob(link):
    """The result blob, read in PDS_CHUNK pieces (layout: include/k2/pdstress/result.hpp)."""
    out = bytearray()
    total = None
    while total is None or len(out) < total:
        p = link.call(CMD_PD_STRESS, bytes([PDS_READ]) + len(out).to_bytes(2, "little")).payload
        _need(p, 5, "pd-stress read")
        total = p[2] | p[3] << 8
        n = p[4]
        _need(p, 5 + n, "pd-stress read")
        if n == 0:
            break
        out += p[5:5 + n]
    return bytes(out)


def render_pdstress(r):
    if "pdstress" in r:
        s = r["pdstress"]
        return (f"pd-stress {s['state']}" + (f", stop: {s['stop']}" if s["state"] == "finished" else "") +
                f", start {s['start']}, sequence {s['seq_idx']}/{s['seq_total']} (id {s['seq_cur']}), reboots {s['reboots']}, "
                f"{s['transitions']} transitions, {s['elapsed_ms'] / 1000:.1f} s, score {s['score']:.2f} (0 = ideal, per 100 transitions)")
    import pdstress_blob
    return pdstress_blob.render_text(r["pdstress_result"])


def cmd_pd_stress(link, a):
    c = a.pdstress_cmd
    if c == "status":
        return {"pdstress": pdstress_status(link)}
    if c == "start":
        return {"pdstress": pdstress_start(link, a.mask, a.cycles, a.pace, a.max_s, a.max_trans, a.confirm)}
    if c == "stop":
        return {"pdstress": pdstress_stop(link)}
    if c == "result":
        import pdstress_blob
        return {"pdstress_result": pdstress_blob.decode_blob(pdstress_read_blob(link))}
    raise SystemExit("unknown pd-stress command")
# ---- end PD Stress ----


# ---- PD Spec Check (docs/features/PD_SPEC_CHECK.md): CMD_PD_SPEC 0x5A ----
def decode_pdspec_status(p):
    """17-byte status block: state stop start family item items families fails passes skips flags (u8), score u16 (penalty points,
    0 = ideal), elapsed_s u16, blob_len u16. flags bit0: the end-of-run return to 5 V was not confirmed; bit1: the START is waiting for the
    charger's caps (the state then reads "waiting"; a refusal after the wait shows as idle with the start byte); bit2: the START is held at
    the list warning (the charger lists other PDOs than its card's last run; the state reads "listwarn" until it is continued or cancelled);
    bit3: the START detached the attached charger itself to present the picked cable; bits4-6: why that cable was not presented;
    bit7: the finished run was not saved whole to its card (the section or the run file: storage full). Bytes 17.. (newer firmware):
    save (PSC_SAVES: same = the card's saved run has this outcome, counted, nothing written; summary = the card has no charger test, so
    only the section is kept; kept = a partial run, not saved over the card's full one) and seen (same: how often that outcome was seen);
    None on older firmware. Byte 19 (newer still): bit0
    chained = a finished charger test started this run (Then PD Spec); bits1-3 chain = what the last charger test's Then PD Spec did
    (PSC_CHAIN: none, pending = the card is being stored, started, skipped, refused, cancelled = the list changed); None on older firmware."""
    _need(p, 17, "pd-spec status")
    u16 = lambda o: p[o] | p[o + 1] << 8
    fam = p[3]
    return {"state": "listwarn" if p[10] & 4 and p[0] == 0 else "waiting" if p[10] & 2 and p[0] == 0 else _name_of(PSC_STATES, p[0]), "stop": _name_of(PSC_STOPS, p[1]),
            "start": _name_of(PSC_STARTS, p[2]), "family": _name_of(PSC_FAMILIES, fam), "item": p[4], "items": p[5], "families": p[6],
            "families_text": ", ".join(f for i, f in enumerate(PSC_FAMILIES) if p[6] >> i & 1) or "none",
            "fails": p[7], "passes": p[8], "skips": p[9], "release_unconfirmed": bool(p[10] & 1),
            "reattach": bool(p[10] & 8), "cable_refusal": _name_of(PSC_CABLE_WHY, p[10] >> 4 & 7) if p[10] & 0x70 else None,
            "save_failed": bool(p[10] & 0x80),
            "save": _name_of(PSC_SAVES, p[17]) if len(p) >= 19 else None, "seen": p[18] if len(p) >= 19 else None,
            "chained": bool(p[19] & 1) if len(p) >= 20 else None,
            "chain": _name_of(PSC_CHAIN, p[19] >> 1 & 7) if len(p) >= 20 else None,
            "score": u16(11), "elapsed_s": u16(13), "blob_len": u16(15)}


def parse_families(text):
    """A family mask from "all", a number (0x9fff) or a comma list of names (fixed, pps, avs, epr-avs, pps-timeout, epr-timeout, reset,
    detach, r20 .. r33, and the groups caps, transitions, timeouts, hard-reset, sweeps). 0 = all. A name list sets bit 15 (the new form)."""
    if text is None or text == "all":
        return 0
    try:
        v = int(text, 0)
    except ValueError:
        v = None
    if v is not None:
        if v & ~PSC_FAMILY_MASK:
            raise SystemExit(f"--families: 0x{v:x} has bits beyond the families (0x{PSC_FAMILY_MASK:x})")
        return v
    norm = lambda s: s.strip().lower().replace(" ", "-").replace("_", "-").replace("/", "-")
    bits = dict(PSC_FAM_BITS)
    mask = 0x8000
    for part in text.split(","):
        k = norm(part)
        k = PSC_FAMILY_ALIASES.get(k, k)
        if k in PSC_FAM_GROUPS:
            mask |= PSC_FAM_GROUPS[k]
        elif k in bits:
            mask |= bits[k]
        else:
            raise SystemExit(f"--families: unknown family {part!r}; families: " + ", ".join(list(bits) + list(PSC_FAM_GROUPS)))
    return mask


def parse_pdspec_cable(text):
    """The presented cable: off, 3a, 5a, epr (default), vendor:N (built-in vendor identity N of the Cable list) or saved:N (saved clone
    N), or the raw pick number (pdspec kPick*)."""
    if text is None:
        return 0
    t = text.strip().lower()
    if t in PSC_CABLES:
        return PSC_CABLES[t]
    for name, base in (("vendor:", 16), ("saved:", 64)):
        if t.startswith(name) and t[len(name):].isdigit():
            return base + int(t[len(name):])
    try:
        v = int(t, 0)
    except ValueError:
        raise SystemExit(f"--cable: unknown cable {text!r}; use off, 3a, 5a, epr, vendor:N, saved:N")
    if not 0 <= v <= 255:
        raise SystemExit("--cable: pick out of range")
    return v


def pdspec_status(link):
    return decode_pdspec_status(link.call(CMD_PD_SPEC, bytes([PSC_STATUS])).payload)


def pdspec_start(link, families=0, confirm=False, full20=False, cable=0, phone=False, unlocks=False):
    """Start a run over the families in the mask (0 = all). The charger is stepped through its levels, Hard Reset and detached
    (inside the PD rules, no load), so it needs `confirm`. `full20`: the PPS 20 mV pass covers the whole APDO window; `phone`: only
    the fine zones plus 6.6-11 V and 13.6-21 V (else the fine zones alone). A charger whose
    list differs from its card's last run holds the START (the state reads "listwarn"): a second START goes past it."""
    if not confirm:
        raise SystemExit("pd-spec start steps the charger through its levels, Hard Resets it and detaches (no load): add --confirm")
    if families & ~PSC_FAMILY_MASK:
        raise SystemExit(f"pd-spec start: family mask 0x{families:x} out of range")
    flags = PSC_FLAG_CONFIRM | (PSC_FLAG_FULL20 if full20 else 0) | (PSC_FLAG_PHONE if phone else 0) | (PSC_FLAG_UNLOCKS if unlocks else 0)
    if families < 0x100 and not cable:   # the first form: op, u8 unit mask, flags (a unit mask runs every caps family)
        return decode_pdspec_status(link.call(CMD_PD_SPEC, bytes([PSC_START, families, flags])).payload)
    return decode_pdspec_status(link.call(CMD_PD_SPEC, bytes([PSC_START, families & 0xFF, flags, families >> 8, cable])).payload)


def pdspec_stop(link):
    return decode_pdspec_status(link.call(CMD_PD_SPEC, bytes([PSC_STOP])).payload)


def pdspec_read_blob(link, card=None):
    """The result blob, read in PSC_CHUNK pieces (layout: include/k2/pdspec/result.hpp): the RAM run, else the newest saved one; with
    `card`, the run saved with that card (b"" when it keeps none). A build before saved runs answers `card` with BadArg (RemoteError)."""
    out = bytearray()
    total = None
    head = bytes([PSC_READ]) if card is None else bytes([PSC_SAVED]) + int(card).to_bytes(2, "little")
    while total is None or len(out) < total:
        p = link.call(CMD_PD_SPEC, head + len(out).to_bytes(2, "little")).payload
        _need(p, 5, "pd-spec read")
        total = p[2] | p[3] << 8
        n = p[4]
        _need(p, 5 + n, "pd-spec read")
        if n == 0:
            break
        out += p[5:5 + n]
    return bytes(out)


def pdspec_saved_runs(link):
    """{card number: blob} for every card that keeps a saved PD Spec run (the 4 newest cards with one keep it); {} on a build before saved runs."""
    out = {}
    for no in _card_numbers(link):
        try:
            blob = pdspec_read_blob(link, no)
        except RemoteError as e:
            if e.status in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
                continue
            raise
        if blob:
            out[no] = blob
    return out


def pdspec_seen(link, card=0):
    """How often card `card`'s saved run (0 = the newest) was seen and when last (PSC_SEEN, 16 bytes): None on firmware before it (BadArg).
    times 0: the card keeps no run; 1: never repeated (no stamp). A repeat in this boot is aged from the uptimes (`ago_s`, and `at`, the
    host's local time then), an older one in boots (`boots_ago`)."""
    try:
        p = link.call(CMD_PD_SPEC, bytes([PSC_SEEN]) + int(card).to_bytes(2, "little")).payload
    except RemoteError as e:
        if e.status not in (STATUS_BAD_ARG, STATUS_BAD_LENGTH):
            raise
        return None
    _need(p, 16, "pd-spec seen")
    u16 = lambda o: p[o] | p[o + 1] << 8
    u32 = lambda o: u16(o) | u16(o + 2) << 16
    s = {"card": u16(0), "times": u16(2), "boots": u16(4), "uptime_s": u32(6), "now_boots": u16(10), "now_uptime_s": u32(12),
         "ago_s": None, "at": None, "boots_ago": None}
    if s["times"] >= 2:
        d = (s["now_boots"] - s["boots"]) & 0xFFFF
        if d == 0:
            import datetime
            s["ago_s"] = max(0, s["now_uptime_s"] - s["uptime_s"])
            s["at"] = (datetime.datetime.now() - datetime.timedelta(seconds=s["ago_s"])).strftime("%Y-%m-%d %H:%M")
        else:
            s["boots_ago"] = d
    return s


def pdspec_seen_text(s):
    """One line for a saved run's seen record: "card 3: seen 3 times, last 5 min ago (2026-12-09 14:05)"."""
    if s is None:
        return "seen count: not reported by this firmware"
    if s["times"] == 0:
        return f"card {s['card']}: no saved run" if s["card"] else "no saved run"
    head = f"card {s['card']}: seen "
    if s["times"] == 1:
        return head + "once (never repeated)"
    if s["ago_s"] is not None:
        a = s["ago_s"]
        ago = f"{a // 3600} h {a % 3600 // 60} min" if a >= 3600 else f"{a // 60} min" if a >= 60 else "under a minute"
        return head + f"{s['times']} times, last {ago} ago ({s['at']}, this boot)"
    return head + f"{s['times']} times, last {s['boots_ago']} boot{'s' if s['boots_ago'] != 1 else ''} ago"


def render_pdspec(r):
    if "pdspec_result" in r and r["pdspec_result"] is None:
        why = r["pdspec_last_start"]
        return "pd-spec: no result" + (f" (last start refused: {why})" if why != "ok" else "")
    if "pdspec" in r:
        s = r["pdspec"]
        head = f"pd-spec {s['state']}"
        if s["state"] == "running":
            head += f", {s['family']} {s['item']}/{s['items']}"
        elif s["state"] == "waiting":
            head += " for the charger"
        elif s["state"] == "listwarn":
            head += ": the charger lists other PDOs than its card's last run; start again to go on, stop to cancel"
        elif s["state"] == "finished":
            head += f", stop: {s['stop']}"
        if s["start"] != "ok":
            head += f", last start refused: {s['start']}"
        if s.get("chained"):
            head += ", started by the charger test (Then PD Spec)"
        elif s.get("chain") in ("skipped", "refused", "cancelled"):
            head += f", Then PD Spec {s['chain']}"
        if s.get("reattach"):
            head += ", re-attached the charger to present the cable"
        if s.get("cable_refusal"):
            head += f", cable not presented: {s['cable_refusal']}"
        out = (head + f"; families {s['families_text']}; {s['passes']}P {s['fails']}F {s['skips']}S, "
               f"score {s['score']} (0 = ideal), {s['elapsed_s']} s")
        if s["release_unconfirmed"]:
            out += "\nWARNING: the return to 5 V was not confirmed: unplug the charger"
        if s.get("save_failed"):
            out += "\nWARNING: the run was not saved whole to its card (storage full?): read it now with pd-spec result"
        if s.get("save") == "summary":
            out += "\nNOTE: only the summary was saved (older firmware: the full run is kept only on a card with a protocol scan)"
        elif s.get("save") == "same":
            out += f"\nSame outcome as the card's saved run (seen {s['seen']} times): nothing new written"
        elif s.get("save") == "kept":
            out += "\nFull run kept: this partial run is not saved to the card (read it now with pd-spec result)"
        elif s.get("save") == "none" and s["state"] == "finished" and s["stop"] != "done":
            out += f"\nNOTE: not saved: only a finished run is saved, this one stopped ({s['stop']}); read it now with pd-spec result"
        return out
    if "pdspec_saved" in r:
        return "\n".join(x["line"] for x in r["pdspec_saved"]) or "pd-spec: no card keeps a saved run"
    import pdspec_blob
    out = pdspec_blob.render_text(r["pdspec_result"])
    if "pdspec_seen" in r:   # a saved run: how often its outcome was seen
        out += "\nSaved run, " + pdspec_seen_text(r["pdspec_seen"])
    return out


def cmd_pd_spec(link, a):
    c = a.pdspec_cmd
    if c == "status":
        return {"pdspec": pdspec_status(link)}
    if c == "start":
        return {"pdspec": pdspec_start(link, parse_families(a.families), a.confirm, a.pps_full, parse_pdspec_cable(a.cable), a.phone, a.unlocks)}
    if c == "stop":
        return {"pdspec": pdspec_stop(link)}
    if c == "result":
        import pdspec_blob
        card = getattr(a, "card", None)
        blob = pdspec_read_blob(link, card)
        if not blob and card is not None:
            return {"pdspec_result": None, "pdspec_last_start": "ok"}
        if card is None:
            st = pdspec_status(link)
            if not blob:   # no run yet, or the last start was refused: say so in one line (the status names the refusal)
                return {"pdspec_result": None, "pdspec_last_start": st["start"]}
            if st["blob_len"]:   # the run in RAM, not a saved one
                return {"pdspec_result": pdspec_blob.decode_blob(blob)}
        return {"pdspec_result": pdspec_blob.decode_blob(blob), "pdspec_seen": pdspec_seen(link, card or 0)}
    if c == "saved":   # one line per card that keeps a run; `result --card N` reads one
        import pdspec_blob
        out = []
        for no, b in pdspec_saved_runs(link).items():
            r = pdspec_blob.decode_blob(b)
            out.append({"card": no, "line": pdspec_blob.run_line(no, r), "sig": r.get("fp"), "score": r["score"], "fails": r["tally"]["fail"],
                        "stop": r["stop"], "presentation": (r.get("segment") or {}).get("pass", 0) + 1})
        return {"pdspec_saved": out}
    raise SystemExit("unknown pd-spec command")
# ---- end PD Spec Check ----


# ---- Loop probe (docs/features/LOOP_PROBE.md): CMD_LOOP_PROBE 0x57 ----
def loop_probe_read_file(link, sel=0):
    """The stored result file /lp/last.rec (sel 0) or the Host report's /lp/host.rec (sel 1), read in LOOP_CHUNK pieces;
    b"" when the K2 holds none (a K2_HOST_REPORT=0 build answers total 0 for sel 1)."""
    out = bytearray()
    total = None
    while total is None or len(out) < total:
        p = link.call(CMD_LOOP_PROBE, len(out).to_bytes(2, "little") + (bytes([sel]) if sel else b"")).payload
        _need(p, 5, "loop-probe")
        total = p[2] | p[3] << 8
        n = p[4]
        _need(p, 5 + n, "loop-probe")
        if n == 0:
            break
        out += p[5:5 + n]
    return bytes(out)


# ---- Battery efficiency recorder (docs/features/BATTERY_RECORDER.md): CMD_BATTERY 0x58 ----
BATTERY_OPS = {"status": 0, "start": 1, "end": 2, "next": 3, "finish": 4, "config": 5, "list": 6, "read": 7, "continue": 8}


def battery_status(link, op="status", args=b""):
    import battery_rec
    p = link.call(CMD_BATTERY, bytes([BATTERY_OPS[op]]) + args).payload
    _need(p, battery_rec.STATUS_BYTES, "battery " + op)
    return battery_rec.decode_status(p)


def battery_read_record(link, rid):
    """One run record (id 0 = the run in RAM), read in BATTERY_CHUNK pieces; b"" when the K2 has no such run."""
    out = bytearray()
    total = None
    while total is None or len(out) < total:
        p = link.call(CMD_BATTERY, bytes([BATTERY_OPS["read"]]) + rid.to_bytes(2, "little") + len(out).to_bytes(2, "little")).payload
        _need(p, 5, "battery read")
        total = p[2] | p[3] << 8
        n = p[4]
        _need(p, 5 + n, "battery read")
        if n == 0:
            break
        out += p[5:5 + n]
    return bytes(out)


def battery_list(link):
    p = link.call(CMD_BATTERY, bytes([BATTERY_OPS["list"]])).payload
    _need(p, 1, "battery list")
    _need(p, 1 + 2 * p[0], "battery list")
    return [p[1 + 2 * i] | p[2 + 2 * i] << 8 for i in range(p[0])]


def cmd_battery(link, a):
    import battery_rec
    op = a.battery_cmd
    if op == "status":
        return {"battery": battery_status(link)}
    if op == "list":   # with the efficiency of separate runs (battery_rec.pair) over the stored runs
        ids = battery_list(link)
        recs = []
        for rid in ids:
            try:
                recs.append(battery_rec.decode_record(battery_read_record(link, rid)))
            except battery_rec.BadRecord:
                pass
        return {"battery_runs": ids, "battery_pair": battery_rec.pair(recs)}
    if op == "read":
        ids = battery_list(link) if a.all else [a.id]
        recs = []
        for rid in ids:
            raw = battery_read_record(link, rid)
            if not raw:
                if not a.all:
                    raise SystemExit(f"battery read: no run {rid}" if rid else "battery read: no run since boot")
                continue
            try:
                recs.append(battery_rec.decode_record(raw))
            except battery_rec.BadRecord as e:
                raise SystemExit(f"battery read {rid}: {e}")
        return {"battery_records": recs, "battery_pair": battery_rec.pair(recs)} if a.all else {"battery_record": recs[0]}
    if op == "start":
        wiring = a.wiring if a.wiring is not None else battery_status(link)["next_wiring"]
        args = bytes([battery_rec.MODES.index(a.mode), battery_rec.WIRINGS.index(wiring)])
        s = battery_status(link, "start", args)
    elif op == "config":
        cur = battery_status(link)
        end_ma = a.end_ma if a.end_ma is not None else cur["end_ma"]
        end_s = a.end_s if a.end_s is not None else cur["end_s"]
        wiring = a.wiring if a.wiring is not None else cur["next_wiring"]
        s = battery_status(link, "config", struct.pack("<HHB", end_ma, end_s, battery_rec.WIRINGS.index(wiring)))
    elif op == "continue":
        s = battery_status(link, "continue", a.id.to_bytes(2, "little"))
    else:
        s = battery_status(link, op)
    if s["result"] != "ok":
        raise SystemExit(f"battery {op}: refused ({s['result']})")
    return {"battery": s}


def render_battery(r):
    import battery_rec
    if "battery_runs" in r:
        return ("stored runs (newest first): " + (", ".join(str(i) for i in r["battery_runs"]) or "none")
                + ("\n" + battery_rec.render_pair(r["battery_pair"]) if "battery_pair" in r else ""))
    if "battery_record" in r:
        return battery_rec.render_record(r["battery_record"])
    if "battery_records" in r:
        return ("\n".join(battery_rec.render_record(x) for x in r["battery_records"]) or "no runs stored") \
            + ("\n" + battery_rec.render_pair(r["battery_pair"]) if r["battery_records"] else "")
    return battery_rec.render_status(r["battery"])
# ---- end Battery ----


# ---- Power guard (tools/k2_guard.py): CMD_GUARD 0x5F ----
def cmd_fuse(link, a):
    import k2_guard
    return k2_guard.cmd_fuse(link, a)


def cmd_charge_limit(link, a):
    import k2_guard
    return k2_guard.cmd_limit(link, a)


def cmd_supply(link, a):
    import k2_guard
    return k2_guard.cmd_supply(link, a)
# ---- end Power guard ----


def cmd_loop_probe(link, a):
    if getattr(a, "host", False):
        import host_report_rec
        f = loop_probe_read_file(link, 1)
        if not f:
            return {"host_report": None}
        try:
            return {"host_report": host_report_rec.decode_file(f)}
        except host_report_rec.BadRecord as e:
            raise SystemExit(f"loop-probe --host: {e}")
    import loop_probe_rec
    f = loop_probe_read_file(link)
    if not f:
        return {"loop_probe": None}
    try:
        return {"loop_probe": loop_probe_rec.decode_file(f)}
    except loop_probe_rec.BadRecord as e:
        raise SystemExit(f"loop-probe: {e}")


def render_host_report(h):
    if h is None:
        return "no Host report stored (arm it on the K2: Tools > Loop probe, PLUS; needs a K2_HOST_REPORT=1 build)"
    pd = h["pd"]
    lines = [f"host report v{h['version']}, fw {h['fw']}: {h['state']}, end {h['end']}, boots {h['boots']}"
             + (f", refused: {h['refusal']}" if h["refusal"] != "none" else ""),
             f"  start: cc{h['cc']} Rp {h['rp']}, VBUS {h['vbus_mv']} mV, D+ {h['dp_mv']} mV, D- {h['dm_mv']} mV",
             f"  PD rev raw {pd['rev_raw']}, caps x{pd['caps_seen']}, contract after {pd['contract_ms']} ms: "
             + " ".join(pd["pdos"]),
             f"  hard resets {pd['hard_resets']}, soft resets {pd['soft_resets']}, no-GoodCRC {pd['tx_fails']}"
             + (", ended as DFP" if pd["dfp_at_end"] else "")]
    for name, q in pd["queries"].items():
        lines.append(f"  {name:<13}{q['answer']}" + (f" ({q['skip']})" if q["skip"] else "")
                     + (f", {q['attempts']} tries, t {q['t_ms']} ms" if q["attempts"] else ""))
    if pd["identity"]:
        lines.append("  identity " + " ".join(pd["identity"]))
    if pd["svids"]:
        lines.append("  svids " + " ".join(pd["svids"]))
    u = h["usb"]
    lines.append(f"  USB: {u['events_total']} events" + (" (trace full)" if u["overflow"] else "")
                 + (", SOF" if u["sof"] else "") + (", configured" if u["configured"] else "")
                 + f"; OS guess {h['os_guess']} (unverified rules)")
    lines.append("raw values and the request trace: --json")
    return "\n".join(lines)


def render_loop_probe(r):
    if "host_report" in r:
        return render_host_report(r["host_report"])
    lp = r["loop_probe"]
    if lp is None:
        return "no loop probe result stored (run it on the K2: Tools > Loop probe)"
    lines = [f"loop probe v{lp['version']}, fw {lp['fw']}, started at {lp['start_ms']} ms uptime"
             + (", in progress (the K2 rebooted or is still running it)" if lp["in_progress"] else "")]
    for name, s in lp["steps"].items():
        lines.append(f"  {name:<9}{s['status']}" + (f" ({s['why']})" if s["why"] else "")
                     + (f", t {s['t_ms']} ms, {s['dur_ms']} ms" if s["status"] != "not_run" else ""))
    lines.append("raw values: --json, or the LOOP QR via tools/k2_qr.py decode")
    return "\n".join(lines)
# ---- end Loop probe ----


LAB_REASONS = ["none", "timeout", "vbus_low", "vbus_high", "mcu_hot", "external", "done"]


def decode_lab(p):
    _need(p, 17, "lab")
    sg = lambda o: int.from_bytes(p[o:o + 2], "little", signed=True)
    u = lambda o: int.from_bytes(p[o:o + 2], "little")
    return {"reason": LAB_REASONS[p[0]] if p[0] < len(LAB_REASONS) else p[0], "duty": p[1], "ms": u(2),
            "idle_ma": sg(4), "peak_ma": sg(6), "min_vbus_mv": u(8), "vbus_before_mv": u(10),
            "temp_before_c": sg(12) / 10, "temp_after_c": sg(14) / 10, "pin_high_pct": p[16]}


SNIFF_END = {0: "none", 1: "full", 2: "idle", 3: "detach", 4: "timeout", 5: "cancel",
             6: "storm",      # vooc-monitor: the edge-storm guard ended it (data traffic on D+/D-)
             7: "released"}   # no recording any more: another tool took its RAM


LISTEN_END = {0: "none", 1: "done", 2: "stopped", 3: "lost the port"}   # pd::ListenEnd
LISTEN_REFUSALS = {1: "bad argument", 2: "busy: a protocol scan, PD Stress, a trigger or another tool owns the link",
                   3: "inline: a sink or host is attached behind the K2", 4: "Rd is pinned at boot (self-powered)",
                   5: "the e-marker spoof or Ra mode is armed", 6: "a listen window is already running"}   # pd::ListenRefusal
LISTEN_PORTS = {"auto": 0, "top": 1, "bottom": 2}   # a label only: the top plug and the bottom receptacle share the CC nets


def decode_listen(p):
    _need(p, 7, "lab listen-attach")
    return {"state": {0: "idle", 1: "listening", 2: "dropping"}.get(p[0], p[0]), "end": LISTEN_END.get(p[1], p[1]), "secs": p[2], "left_s": p[3],
            "frames": p[4] | p[5] << 8, "port": {v: k for k, v in LISTEN_PORTS.items()}.get(p[6], p[6])}


def cmd_listen_attach(link, a):
    """Force a detach (Rd off until VBUS < 0.8 V or 1.5 s), then present Rd with Auto-CRC off and listen for --secs; the K2 never
    transmits. --no-detach skips the detach. Frames land in the Black Box (k2_stream timeline)."""
    secs = a.secs
    if not 1 <= secs <= 30:
        raise SystemExit("lab listen-attach: --secs must be 1..30")
    try:
        req = bytes([2, 1, secs, LISTEN_PORTS[a.port]]) + (bytes([1]) if getattr(a, "no_detach", False) else b"")
        d = decode_listen(link.call(CMD_LAB, req).payload)
    except RemoteError as e:
        if e.status == STATUS_BUSY and e.payload:
            raise SystemExit(f"lab listen-attach refused: {LISTEN_REFUSALS.get(e.payload[0], e.payload[0])}") from None
        raise
    deadline = time.monotonic() + secs + 7   # the detach wait takes up to 1.5 s before the window opens
    while d["state"] in ("dropping", "listening") and time.monotonic() < deadline:
        time.sleep(0.5)
        d = decode_listen(link.call(CMD_LAB, bytes([2, 2])).payload)
    return d


LEGACY_KNOBS = ["quiet_ms", "steady_ms", "first_wait_ms", "gap_ms", "hold_ms", "chain_level", "accp_exit", "sweep_early"]   # charger_test::LegacyKnob order (chain_level: 0 off, 1 SCP rows share a session, 2 SCP joins FCP's session and QC3+ rides the QC3 session too; accp_exit: 0 FCP/SCP sessions end with the 0 V bus reset, 1 the 700 ms timeout exit; sweep_early: 1 a UFCS/SCP/PD sweep point may close on 10 fresh conversions over 60 ms, 0 after 100 ms as always)


def cmd_charger_legacy_tune(link, a):
    """Read or set one Legacy timing knob of the charger test (RAM only, the constants again at boot). Without a value the knob is
    read back; without a knob all of them are. Returns {knob: ms} as now in force."""
    names = LEGACY_KNOBS if a.knob is None else [a.knob]
    out = {}
    for name in names:
        i = LEGACY_KNOBS.index(name)
        args = bytes([3, i]) + (a.value.to_bytes(4, "little") if a.value is not None and a.knob is not None else b"")
        try:
            p = link.call(CMD_LAB, args).payload
        except RemoteError as e:
            if a.knob is None and e.status == STATUS_BAD_ARG:   # an older firmware has fewer knobs: the list stops at its last one
                break
            raise
        _need(p, 5, "charger legacy tune")
        out[name] = int.from_bytes(p[1:5], "little")
    return out


def cmd_lab(link, a):
    if a.lab_cmd == "listen-attach":
        return cmd_listen_attach(link, a)
    if a.lab_cmd == "load":
        args = bytes([0, a.duty | (0x80 if a.live else 0)]) + a.ms.to_bytes(2, "little") + bytes([1 if a.confirm else 0])
        return decode_lab(link.call(CMD_LAB, args).payload)
    if a.lab_cmd == "sniff":
        sub = {"cancel": 0, "arm": 1, "status": 2, "selftest": 3}[a.sniff_cmd]
        args = bytes([1, sub]) + (bytes([1]) if sub == 3 and a.confirm else b"")
        p = link.call(CMD_LAB, args).payload
        _need(p, 5, "lab sniff")
        return {"state": ["idle", "armed", "recording"][min(p[0], 2)], "reason": SNIFF_END.get(p[1], p[1]),
                "overflow": bool(p[2] & 1), "stored": bool(p[2] & 2), "edges": p[3] | p[4] << 8}
    raise SystemExit("unknown lab command")


def blackbox_call(link, op, arg=None):
    """One BLACKBOX request. Returns (flags, next_cursor, head, records bytes); flags bit0 = the cursor
    was overwritten, bit1 = frozen, bit2 = the cursor was beyond head (device rebooted)."""
    payload = bytes([op])
    if op == BB_READ and arg is not None:
        payload += struct.pack("<I", arg & 0xFFFFFFFF)
    elif op == BB_FREEZE:
        payload += bytes([1 if arg else 0])
    p = link.call(CMD_BLACK_BOX, payload).payload
    _need(p, 9, "blackbox")
    return p[0], struct.unpack_from("<I", p, 1)[0], struct.unpack_from("<I", p, 5)[0], bytes(p[9:])


CAP_TRIGGERS = {0: "empty", 1: "contract", 2: "hard_reset", 3: "vbus_dip", 4: "detach", 5: "edges", 6: "refusal", 7: "reboot"}
# The boot's look at the retained ring and slots (pdtrace::Retain), after the per-slot flags of the capture list (1.4.3 on).
NOINIT_RESULTS = ["none", "por", "unsealed", "bad header", "bad crc", "kept"]
BB_CAP_LIST_BYTES = 4 + 3 * 7           # now_ms, then 3 x trigger(1) len(2) age_ms(4)
BB_RAM_NOTE = ("captures are RAM only now: previous-boot captures survive a warm reset (reboot, fault), "
               "not a power-off; flash captures of older firmware were removed")


def blackbox_noinit_of(p):
    """The RetainInfo trailer of a capture list: {result, kept, tail_bytes}, None on firmware without it."""
    if len(p) < BB_CAP_LIST_BYTES + 3 + 4:
        return None
    o = BB_CAP_LIST_BYTES + 3
    return {"result": _tc_name(NOINIT_RESULTS, p[o]), "kept": p[o + 1], "tail_bytes": p[o + 2] | p[o + 3] << 8}


def blackbox_captures(link):
    """The trigger-frozen captures: [{slot, trigger, bytes, age_ms}], empty slots omitted. Firmware with RAM-only captures
    adds previous_boot (kept over a warm reset; age_ms 0)."""
    return blackbox_captures_of(link.call(CMD_BLACK_BOX, bytes([BB_CAP_LIST])).payload)


def blackbox_captures_of(p):
    _need(p, BB_CAP_LIST_BYTES, "blackbox captures")
    flags = p[BB_CAP_LIST_BYTES:BB_CAP_LIST_BYTES + 3] if len(p) >= BB_CAP_LIST_BYTES + 3 else None
    out = []
    for k in range(3):
        trig, n, age = struct.unpack_from("<BHI", p, 4 + 7 * k)
        if trig:
            c = {"slot": k, "trigger": CAP_TRIGGERS.get(trig, str(trig)), "bytes": n, "age_ms": age}
            if flags is not None:
                c["previous_boot"] = bool(flags[k] & 1)
            out.append(c)
    return out


def blackbox_noinit(link):
    """What this boot kept of the previous boot's Black Box (the warm-reset check)."""
    r = blackbox_noinit_of(link.call(CMD_BLACK_BOX, bytes([BB_CAP_LIST])).payload)
    if r is None:
        raise SystemExit("blackbox noinit: not in this firmware (captures were kept on flash before 1.4.3)")
    r["note"] = BB_RAM_NOTE
    return r


def blackbox_capture_read(link, slot):
    """All record bytes of one capture slot. -> (bytes, still_recording)"""
    data, off = bytearray(), 0
    while True:
        p = link.call(CMD_BLACK_BOX, bytes([BB_CAP_READ, slot]) + struct.pack("<H", off)).payload
        _need(p, 9, "blackbox capture")
        flags, nxt, ln = p[0], struct.unpack_from("<I", p, 1)[0], struct.unpack_from("<I", p, 5)[0]
        data += p[9:]
        if nxt == off or nxt >= ln:
            return bytes(data), bool(flags & 8)
        off = nxt


# The Black Box download file (the web dashboard's Download buttons and "blackbox save" write it): JSON, the raw ring records
# base64 in records_b64, so pd_trace.py decode / diagnose and "blackbox decode" read it. kind "capture" (slot, trigger,
# previous_boot, age_ms_at_read) or "live" (the ring snapshot: head, overwritten). Writers may add decoded extras (identity,
# link, events); readers ignore unknown keys.
BB_FILE = "k2-blackbox"
BB_FILE_VERSION = 1


def blackbox_file(kind, data, **meta):
    return {"format": BB_FILE, "version": BB_FILE_VERSION, "kind": kind, **meta, "bytes": len(data),
            "records_b64": base64.b64encode(bytes(data)).decode("ascii")}


def blackbox_file_load(path):
    """A Black Box file -> (meta or None, record bytes). Reads the k2-blackbox JSON and a raw ring dump (pd_trace.py --raw)."""
    b = Path(path).read_bytes()
    if b[:1] != b"{":
        return None, b
    d = json.loads(b)
    if d.get("format") != BB_FILE or "records_b64" not in d:
        raise SystemExit(f"{path}: not a {BB_FILE} file with records (a download from before the RAM-only captures holds "
                         "decoded events only)")
    if d.get("version", 1) > BB_FILE_VERSION:
        raise SystemExit(f"{path}: {BB_FILE} version {d['version']} is newer than this tool reads ({BB_FILE_VERSION})")
    meta = {k: v for k, v in d.items() if k not in ("records_b64", "events", "identity", "link")}
    return meta, base64.b64decode(d["records_b64"])


def blackbox_live(link):
    """The whole live ring once, oldest record first. -> (bytes, head, overwritten)"""
    data, cur, over, head = bytearray(), None, False, 0
    for _ in range(512):
        flags, nxt, head, recs = blackbox_call(link, BB_READ, cur)
        over |= bool(flags & 1) and cur is not None   # the ring overwrote records between two reads: a gap in the file
        data += recs
        if nxt >= head or not recs:
            break
        cur = nxt
    return bytes(data), head, over


def blackbox_save(link, what, out):
    if what == "live":
        data, head, over = blackbox_live(link)
        doc = blackbox_file("live", data, head=head, overwritten=over)
    else:
        slot = int(what)
        caps = {c["slot"]: c for c in blackbox_captures(link)}
        if slot not in caps:
            raise SystemExit(f"blackbox save: slot {slot} is empty")
        c = caps[slot]
        data, filling = blackbox_capture_read(link, slot)
        doc = blackbox_file("capture", data, slot=slot, trigger=c["trigger"], previous_boot=c.get("previous_boot", False),
                            age_ms_at_read=c["age_ms"], filling=filling)
    Path(out).write_text(json.dumps(doc, indent=1) + "\n")
    return {"saved": str(out), "kind": doc["kind"], "bytes": doc["bytes"]}


def blackbox_decode_main(a):
    """blackbox decode FILE: offline, no K2. Prints the timeline as pd_trace.py decode does (--json: meta + events)."""
    import pd_trace
    meta, data = blackbox_file_load(a.file)
    evs, _, _ = pd_trace.decode_buffer(data)
    if a.json:
        print(json.dumps({"meta": meta, "events": evs}))
        return 0
    if meta:
        what = (f"slot {meta.get('slot')} {meta.get('trigger')}" + (", previous boot" if meta.get("previous_boot") else "")
                if meta.get("kind") == "capture" else "live ring" + (", with a gap" if meta.get("overwritten") else ""))
        print(f"# {what}, {len(data)} bytes")
    sink = pd_trace.Sink(None)
    for ev in evs:
        sink.event(ev)
    sink.close()
    return 0


def cmd_blackbox(link, a):
    if a.bb_cmd == "save":
        return blackbox_save(link, a.what, a.out)
    if a.bb_cmd == "captures":
        p = link.call(CMD_BLACK_BOX, bytes([BB_CAP_LIST])).payload
        if blackbox_noinit_of(p) is not None:   # RAM-only firmware: an empty list after the update is not a loss to hide
            print(f"note: {BB_RAM_NOTE}", file=sys.stderr)
        return blackbox_captures_of(p)
    if a.bb_cmd == "noinit":
        return blackbox_noinit(link)
    if a.bb_cmd == "clear-captures":
        link.call(CMD_BLACK_BOX, bytes([BB_CAP_CLEAR]))
        return {"cleared": True}
    op, arg = {"status": (BB_STATUS, None), "clear": (BB_CLEAR, None),
               "freeze": (BB_FREEZE, 1), "resume": (BB_FREEZE, 0)}[a.bb_cmd]
    flags, oldest, head, _ = blackbox_call(link, op, arg)
    return {"frozen": bool(flags & 2), "oldest": oldest, "head": head, "used": head - oldest}


TC_STATES = ["off", "armed", "post", "frozen"]
TC_REASONS = ["none", "manual", "shutoff", "no-psrdy", "hardreset", "detach", "timeout", "voltage", "other"]
TC_ARM_RESULTS = ["ok", "busy", "no-monitor"]


def _tc_name(table, i):
    return table[i] if i < len(table) else str(i)


TC_TOOLS = ["remote", "charger-test", "pd-spec", "3"]
TC_TAG_HOLD, TC_TAG_EARLY, TC_TAG_PASS = 4, 8, 0x8000


def decode_transcap_status(p):
    """0x71 op 0: 26 bytes, 38 with the tag (1.4 on): run_id, step, seq (counts arms), pos, mv and the owner / hold / early bits.
    Older firmware leaves the tag keys None."""
    _need(p, 26, "transcap status")
    samples, = struct.unpack_from("<H", p, 3)
    lost, span, gap, age, seq = struct.unpack_from("<IIIII", p, 6)
    r = {"state": _tc_name(TC_STATES, p[0]), "reason": _tc_name(TC_REASONS, p[1]), "fast": bool(p[2] & 1),
         "keep": bool(p[2] & 2), "samples": samples, "markers": p[5], "lost": lost, "span_us": span,
         "max_gap_us": gap, "trigger_age_ms": age, "saved_seq": seq,
         "run_id": None, "step": None, "seq": None, "pos": None, "mv": None, "tool": None, "hold": None, "early": None, "pass_row": None}
    if len(p) >= 38:
        run_id, step, cseq, pos, mv, fl = struct.unpack_from("<IHHBHB", p, 26)
        tool = TC_TOOLS[fl & 3]
        r.update({"run_id": run_id, "step": step, "seq": cseq, "pos": pos, "mv": mv, "tool": tool,
                  "hold": bool(fl & TC_TAG_HOLD), "early": bool(fl & TC_TAG_EARLY),
                  "pass_row": bool(step & TC_TAG_PASS) if tool == "pd-spec" else None})
    return r


def transcap_status(link):
    return decode_transcap_status(link.call(CMD_TRANS_CAP, bytes([TC_STATUS])).payload)


def transcap_list(link):
    """The stored captures, newest first: [{seq, run_id, step, reason}]."""
    p = link.call(CMD_TRANS_CAP, bytes([TC_LIST])).payload
    _need(p, 1, "transcap list")
    _need(p, 1 + 11 * p[0], "transcap list")
    out = []
    for i in range(p[0]):
        seq, run_id, step, reason = struct.unpack_from("<IIHB", p, 1 + 11 * i)
        out.append({"seq": seq, "run_id": run_id, "step": step, "reason": _tc_name(TC_REASONS, reason)})
    return out


class TransCapChanged(Exception):
    """The live capture was re-armed while it was read (its seq moved): the bytes are a mix of two captures."""


def transcap_read(link, seq=None):
    """The whole encoded stream: the live frozen capture (seq None) or a stored one. Chunks of up to 58 bytes. A live read checks
    the status seq before and after (1.4 on): 0 bytes means the end or a re-arm, and a moved seq raises TransCapChanged."""
    before = transcap_status(link)["seq"] if seq is None else None
    data = _transcap_stream(link, seq)
    if before is not None and transcap_status(link)["seq"] != before:
        raise TransCapChanged("the live capture was re-armed during the read")
    return data


def _transcap_stream(link, seq):
    data = bytearray()
    while True:
        if seq is None:
            req = bytes([TC_LIVE]) + struct.pack("<I", len(data))
        else:
            req = bytes([TC_STORED]) + struct.pack("<II", seq, len(data))
        chunk = link.call(CMD_TRANS_CAP, req).payload
        if not chunk:
            return bytes(data)
        data += chunk


def cmd_transcap(link, a):
    c = a.tc_cmd
    if c == "status":
        return transcap_status(link)
    if c == "list":
        return transcap_list(link)
    if c == "arm":
        p = link.call(CMD_TRANS_CAP, bytes([TC_ARM])).payload
        _need(p, 1, "transcap arm")
        return {"armed": p[0] == 0, "result": _tc_name(TC_ARM_RESULTS, p[0])}
    if c == "trigger":
        p = link.call(CMD_TRANS_CAP, bytes([TC_TRIGGER])).payload
        _need(p, 1, "transcap trigger")
        return {"triggered": bool(p[0])}
    if c == "save":
        p = link.call(CMD_TRANS_CAP, bytes([TC_SAVE])).payload
        _need(p, 4, "transcap save")
        return {"seq": struct.unpack_from("<I", p)[0]}
    op = {"disarm": TC_DISARM, "clear": TC_CLEAR}[c]
    link.call(CMD_TRANS_CAP, bytes([op]))
    return {c: True}


DG_STATES = ["none", "open", "last"]
DG_SEV = ["fail", "warn", "info", "ok"]
DG_LINK = ["healthy", "degraded", "unstable"]
DG_KIND = ["verdict", "title", "note", "healthy", "lanes"]
DG_POWER = ["", "power short", "power OK", "need not known", "contract missed", "no contract made",
            "K2 is the sink", "no PD", "draw over contract"]
DG_GROUP = ["power", "contract", "quality", "link", "roles"]


def diagnose_read(link):
    """The Black Box diagnosis the K2 shows: status, every line (read in chunks through `off`), every finding."""
    p = link.call(CMD_DIAGNOSE, bytes([DG_STATUS])).payload
    _need(p, 16, "diagnose status")
    sessions, start_us, dur_ms = struct.unpack_from("<HII", p, 6)
    out = {"state": _tc_name(DG_STATES, p[0]), "power": _tc_name(DG_POWER, p[1]), "link": _tc_name(DG_LINK, p[2]),
           "worst": _tc_name(DG_SEV, p[3]), "sessions": sessions, "start_us": start_us, "dur_ms": dur_ms,
           "lines": [], "findings": []}
    for i in range(p[5]):
        text, kind, sev, num, total = b"", 0, 0, 0, None
        while total is None or len(text) < total:
            q = link.call(CMD_DIAGNOSE, bytes([DG_LINE, i, len(text)])).payload
            _need(q, 5, "diagnose line")
            kind, sev, num, total = q[1], q[2], q[3], q[4]
            if len(q) == 5:
                break
            text += q[5:]
        out["lines"].append({"kind": _tc_name(DG_KIND, kind), "sev": _tc_name(DG_SEV, sev), "num": num,
                             "text": text.decode("utf-8", "replace")})
    for i in range(p[4]):
        q = link.call(CMD_DIAGNOSE, bytes([DG_FINDING, i])).payload
        _need(q, 24, "diagnose finding")
        t_ms, va, vb, vc, vd = struct.unpack_from("<Iiiii", q, 4)
        out["findings"].append({"sev": _tc_name(DG_SEV, q[1]), "group": _tc_name(DG_GROUP, q[2]),
                                "code": q[3], "name": q[24:].decode("ascii", "replace"), "t_ms": t_ms,
                                "a": va, "b": vb, "c": vc, "d": vd})
    return out


def cmd_diagnose(link, a):
    return diagnose_read(link)


def diagnose_text(r):
    """The diagnosis as the K2 lists it: the verdict, then each finding's title with its notes indented."""
    if r["state"] == "none":
        return "no PD session yet"
    rows = [f"session: {r['state']}, {r['dur_ms'] / 1000:.1f} s, {r['sessions']} seen"]
    for ln in r["lines"]:
        tag = {"fail": "FAIL ", "warn": "WARN ", "info": "     ", "ok": "     "}[ln["sev"]] if ln["kind"] == "title" else ""
        indent = "      " if ln["kind"] == "note" else "  "
        rows.append(f"{indent}{tag}{ln['text']}")
    return "\n".join(rows)


def _wait_em_scan(link, timeout_s=ACTION_TIMEOUT_S, poll_s=0.05, sleep=time.sleep, clock=time.monotonic):
    """Read cable runs stepped on the K2 (the action answers at once): wait until the session's em_scanning flag drops, so
    `action emarker` still ends with the read and its CC cycle over. An older firmware (no session part) blocked already."""
    deadline = clock() + timeout_s
    while True:
        s = _state_part(link, 1, decode_session)
        if s is None or not s["flags"]["em_scanning"]:
            return
        if clock() >= deadline:
            raise RemoteTimeout(f"action emarker: the read still runs after {timeout_s:.0f} s")
        sleep(poll_s)


def cmd_action(link, a):
    saved, link.timeout_s = link.timeout_s, max(link.timeout_s, ACTION_TIMEOUT_S)
    try:
        p = link.call(CMD_ACTION, bytes([ACTIONS[a.name], 1 if getattr(a, "confirm", False) else 0])).payload
    finally:
        link.timeout_s = saved
    if a.name == "emarker":
        _wait_em_scan(link)
    if a.name == "link-reset" and p:
        return {"action": a.name, "result": _name_of(LINK_RESET_RESULTS, p[0])}
    if a.name == "epr-read" and p:
        return {"action": a.name, "result": _name_of(EPR_READ_RESULTS, p[0])}
    return {"action": a.name}


def cmd_pd(link, a):
    """Active PD. `pd request` above 5 V needs --confirm; inline the K2 refuses all of them
    (--over-load lifts the refusal only while the far sink is a passive load, lab only;
    the other exception is the lab-only `pd reset --inline --confirm`)."""
    sub = a.pd_cmd
    if sub == "detach":
        return pd_detach(link)   # its own reply: the K2 time of the opening, no trigger snapshot read after it
    if sub == "oppo-probe":
        return cmd_pd_oppo_probe(link, a)
    if sub == "oppo-power":
        return cmd_pd_oppo_power(link, a)
    if sub == "interrogate":
        # The lab face of `twin learn inline`: the same run on the K2 (Cmd::Twin INLINE), dry unless --save.
        if not getattr(a, "inline", False):
            raise FcRefused("pd interrogate: only --inline exists (a device alone is read by `identify-device`)")
        a.dry = not getattr(a, "save", False)
        return _twin_learn_inline(link, a)
    if sub == "request":
        mv, ma = getattr(a, "mv", 0) or 0, getattr(a, "ma", 0) or 0
        flags = (1 if getattr(a, "confirm", False) else 0) | (2 if getattr(a, "over_load", False) else 0)
        link.call(CMD_PD_REQUEST, bytes([a.pos, flags]) + mv.to_bytes(2, "little") + ma.to_bytes(2, "little"))
    elif sub == "reset":
        # flags byte: bit0 confirm, bit1 inline (lab-only Hard Reset while a live sink is attached; the
        # firmware refuses it unless both are set, and while a charger test runs). No flags -> the old empty
        # payload, so an older firmware still accepts the plain reset.
        flags = (1 if getattr(a, "confirm", False) else 0) | (2 if getattr(a, "inline", False) else 0)
        link.call(CMD_PD_RESET, bytes([flags]) if flags else b"")
    elif sub == "handback":
        # Lab op (ROADMAP "An inline latch leaves the far sink on Type-C current"; the K2 also runs it on its own): the whole Fix
        # sequence - wait for /rd.rec to be gone, drop the Rd, ONE Hard Reset - runs on the K2 only when the
        # decision allows it (contract owned + inline, no far Request this attach, first hand-back this attach);
        # otherwise the reply's verdict byte says why. Refused during a charger test; needs --confirm.
        # `pd reset --inline --confirm` stays the raw single reset.
        flags = 1 if getattr(a, "confirm", False) else 0
        rsp = link.call(CMD_PD_HANDBACK, bytes([flags]) if flags else b"")
        return {"pd_cmd": sub, "verdict": HANDBACK_VERDICTS[rsp.payload[0]] if rsp.payload else "?"}
    elif sub == "release":
        link.call(CMD_PD_RELEASE)
    elif sub == "attach":
        # Default 5 V. Above 5 V the firmware needs the confirm flag (bit0 of the optional third field, the
        # PD_REQUEST bit), and it refuses outright while a sink is attached inline or a run owns the ports.
        mv = asked = getattr(a, "mv", 5000)
        ma = getattr(a, "ma", 0)
        confirm = getattr(a, "confirm", False)
        # A level the charger does not offer, or above this K2's ceiling, is refused by the K2: nothing is lowered here.
        if not 0 <= mv <= 0xFFFF:
            raise FcRefused(f"pd attach: {mv} mV is not offered")
        payload = mv.to_bytes(2, "little")
        cable = getattr(a, "cable", None)
        if cable is not None:
            st = _pd_attach_cable(link, cable, mv, ma, confirm)
        else:
            if ma > 0 or confirm:
                payload += ma.to_bytes(2, "little")
            if confirm:
                payload += bytes([1])
            st = decode_pd_trigger(link.call(CMD_PD_ATTACH, payload).payload)
        if mv != 5000 or ma > 0:   # a named level: given, or refused with a non-zero exit
            st = pd_outcome(link, sub, st)
        if cable is None:
            st = {**_pd_wait_cable(link, st), "plain_attach": True}
        return _attach_reply(mv, ma, st)
    st = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    if sub == "request":
        st = pd_outcome(link, sub, st)
    return {"pd_cmd": sub, **st}


def _attach_reply(mv, ma, st):
    """`level_met` says whether the port is at the asked level (None: a 5 V attach that has no contract yet). The K2 refuses a
    level it cannot give; firmware before that took the nearest offer, which shows here. An AVS level goes out in 100 mV steps."""
    met = 0 <= mv - st["mv"] < 100 if st["state"] == "ready" else False if mv > 5000 else None
    return {"pd_cmd": "attach", **st, "asked_mv": mv, "target_mv": mv, "target_ma": ma, "level_met": met}


def _attach_warning(r):
    if r.get("level_met") is not False:
        return ""
    now = f"the port is at {r['mv']} mV" if r["state"] == "ready" else f"no contract ({r['state']})"
    return f"\nWARNING: asked {r['asked_mv']} mV, {now}"


def _not_offered(r):
    """The refused level of `pd attach`, for the status line and the error."""
    at = f" at {r['asked_ma']} mA" if r["asked_ma"] else ""
    return f"{r['asked_mv']} mV{at}", r["offered_ma"]


PD_OUTCOME_S = 14.0   # the K2 follows a level for 10 s at most (attach_wait::kWaitMs), then one more Request
PD_WHY = {"bad-choice": "the list after the new attach is not the one asked from, or does not offer this level",
          "timeout": "no answer or no offers in time", "aborted": "the charger went away, or the port is taken",
          "hard-reset": "a Hard Reset ended it (not asked again)", "tx-failed": "the charger did not acknowledge it"}


def pd_outcome(link, sub, st, sleep=time.sleep, clock=time.monotonic):
    """A level is "requesting" until the charger has given or refused it, also across a new attach; -> the last snapshot.
    Raises FcRefused when it ended without the level: 5 V on the port is then no success."""
    deadline = clock() + PD_OUTCOME_S
    while st["state"] in ("requesting", "transition", "epr-entering", "epr-wait-caps") and clock() < deadline:
        sleep(0.1)
        st = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    if st["state"] == "requesting":
        raise FcRefused(f"pd {sub}: still requesting after {PD_OUTCOME_S:.0f} s (see the log)")
    if st["result"] == "not-offered" and st["asked_mv"]:
        level, most = _not_offered(st)
        have = f" (that voltage goes up to {most} mA)" if most else ""
        raise FcRefused(f"pd {sub}: {level} is not offered{have}; no Request for it was sent (now {st['state']}, {st['mv']} mV)")
    if st["result"] not in ("none", "ok"):
        why = PD_WHY.get(st["result"])
        raise FcRefused(f"pd {sub}: {st['result']}" + (f", {why}" if why else "") + f" (now {st['state']}, {st['mv']} mV)")
    return st


CABLE_ATTACH_S = 6.0       # the detach gap (1.5 s), the attach and the contract
CABLE_SETTLE_S = 1.0       # a one-wire cable is seen 0.5 s after the attach and drops the identity


def _pd_attach_cable(link, text, mv, ma, confirm, sleep=time.sleep, clock=time.monotonic):
    """`pd attach --cable`: never attaches without the cable silently. The K2 answers before the detach gap is over, so the
    state is polled until the port is attached, then once more; -> the trigger snapshot. Raises FcRefused."""
    seq = saved_cable_id(text)
    want = CABLE_SAVED if seq else parse_port_cable(text)
    if want is None:
        raise FcRefused("--cable takes none, a saved cable (saved:N) or a built-in one: " + ", ".join(CABLE_NAMES.values())
                        + " (or its id 0..4, 8)")
    if len(link.call(CMD_PD_TRIGGER_STATUS).payload) < CABLE_TRIGGER_LEN:
        raise FcRefused("--cable is not supported by this firmware")
    payload = mv.to_bytes(2, "little") + ma.to_bytes(2, "little") + bytes([1 if confirm else 0, want])
    if seq:
        payload += seq.to_bytes(2, "little")
    try:
        st = decode_pd_trigger(link.call(CMD_PD_ATTACH, payload).payload)
    except RemoteError as e:
        if seq and e.status == STATUS_BAD_LENGTH:
            raise FcRefused("--cable saved:N needs newer firmware") from None
        if seq and e.status == STATUS_BAD_ARG and e.payload[:1] in (b"", b"\0"):
            raise FcRefused(f"pd attach: no saved cable {seq} that can be presented (`emarker list`)") from None
        raise
    deadline = clock() + CABLE_ATTACH_S
    while (st["detached"] or st["state"] != "ready") and clock() < deadline:
        sleep(0.2)
        st = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    if st["detached"]:
        raise FcRefused("pd attach --cable: the port is still detached (see the log)")
    sleep(CABLE_SETTLE_S)
    st = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    shown = cable_name(CABLE_OTHER if seq else want)
    name = f"saved:{seq}" if seq else shown
    if st["cable"] not in (shown, name):   # "other": firmware that does not send the saved clone's id
        raise FcRefused(f"pd attach: the cable '{name}' was dropped, the port has '{st['cable']}' "
                        "(through a cable? the charger has to be straight in the top plug; see the log)")
    return {**st, "cable": name}


def _pd_wait_cable(link, st, sleep=time.sleep, clock=time.monotonic):
    """A plain `pd attach` with a cable on the port that was not asked yet: waits for the list, which is when it is known."""
    deadline = clock() + CABLE_ATTACH_S
    while st["cable"] != "none" and not st["cable_asked"] and not st["pos"] and clock() < deadline:
        sleep(0.2)
        st = decode_pd_trigger(link.call(CMD_PD_TRIGGER_STATUS).payload)
    return st


def _cable_words(r):
    """The port's cable in a status line. A charger reads a cable before its list, so with a contract it either has or has not."""
    if r.get("cable", "none") == "none":
        return ""
    if r.get("cable_asked"):
        return f" cable={r['cable']} (charger asked it)"
    seen = r.get("pos") and not r.get("detached")
    return f" cable={r['cable']}" + (" (charger did not ask for it)" if seen else "")


def _ra_advice(r):
    """After a `pd attach` with no --cable whose cable was not asked: `emarker spoof` arms an identity, not its Ra."""
    if not r.get("plain_attach") or "did not ask" not in _cable_words(r):
        return ""
    name = "saved:N" if r["cable"] == "other" else r["cable"]
    return ("\nNOTE: `emarker spoof` puts no Ra on, so a charger in the top plug does not ask for the cable: "
            f"`emarker spoof off`, then `pd attach --cable {name}`")


def cmd_identify_device(link, a, sleep=time.sleep, clock=time.monotonic):
    """Starts the Identify sequence (idle CC only), waits for it, then reads the identity."""
    op = 2 if getattr(a, "confirm", False) else 1
    prog = decode_identify_progress(link.call(CMD_IDENTIFY_DEVICE, bytes([op])).payload)
    deadline = clock() + getattr(a, "wait", ID_POLL_S)
    while prog["state"] in ("running", "idle") and clock() < deadline:
        sleep(0.1)
        prog = decode_identify_progress(link.call(CMD_IDENTIFY_DEVICE, bytes([0])).payload)
    try:   # the second part: an older firmware refuses op 3 (BadArg) and the first part stands alone
        prog.update(decode_identify_ext(link.call(CMD_IDENTIFY_DEVICE, bytes([ID_OP_EXT])).payload))
    except RemoteError:
        pass
    out = {"identify": prog}
    out["identity"] = decode_identity(link.call(CMD_GET_IDENTITY).payload)
    return out


def page_index(text):
    """Page to show, by name or index: a rotation page, `connection`/`diag`, or a Connection tab
    (`source` `cable` `sink`; the old names `pd` `emarker` `identify` map to the tabs), `cables` = the Cable library.
    ValueError otherwise."""
    t = str(text).strip().lower()
    if t.startswith("connection") and len(t) > len("connection"):
        t = t[len("connection"):].strip()   # the long form "connection sink" = the Connection tab "sink"
    if t in PAGES[:ROTATION_PAGES]:
        return PAGES.index(t)
    if t in CONN_ALIASES:
        return CONN_ALIASES[t]
    if t == CABLE_LIBRARY:
        return PAGES.index("emarker")
    if t in OPENABLE_MENUS:
        return PAGES.index(t)
    if t.isdigit() and int(t) < ROTATION_PAGES:
        return int(t)
    if t in RETIRED_MENUS:
        raise ValueError(f"{t}: removed in {RETIRED_MENUS[t]}")
    names = list(dict.fromkeys(list(PAGES[:ROTATION_PAGES]) + list(OPENABLE_MENUS) + [CABLE_LIBRARY] + list(CONN_TABS)))
    raise ValueError(f"page must be one of {', '.join(names)} (old names: pd emarker identify) or 0..{ROTATION_PAGES - 1}")


def _page_arg(text):
    try:
        return page_index(text)
    except ValueError as e:
        raise argparse.ArgumentTypeError(str(e))


def cmd_page(link, a):
    link.call(CMD_SET_PAGE, bytes([a.page]))
    return {"page": a.page, "page_name": page_name(a.page)}


def parse_pd_msg(text, sop_name="sop"):
    """`text` = hex of a PD message as on the wire: 2 header bytes then the data objects (an optional
    0xE0/0xC0/0xA0 SOP token first is dropped when --sop is not given). Raises ValueError."""
    try:
        raw = bytes.fromhex(text.replace(" ", "").replace(":", "").replace("0x", ""))
    except ValueError as e:
        raise ValueError(f"not hex: {e}") from None
    if len(raw) < 2:
        raise ValueError("need at least the 2 header bytes")
    header = raw[:2]
    objects = raw[2:]
    n = (int.from_bytes(header, "little") >> 12) & 7
    if len(objects) != 4 * n:
        raise ValueError(f"header says {n} data objects ({4 * n} bytes), got {len(objects)} bytes")
    return SOPS[sop_name], header, objects


def _mcu_temp_arg(text):
    if text == "off":
        return text
    try:
        c = float(text)
    except ValueError:
        c = None
    if c is None or not -40 <= c <= 150:   # NaN fails both comparisons
        raise argparse.ArgumentTypeError(f"{text!r}: a temperature of -40..150 C, or off")
    return c


def cmd_debug(link, a):
    if a.debug_cmd == "pdos":
        link.call(CMD_DEBUG_PDOS, bytes([a.fake]))
        return {"fake_pdos": a.fake}
    if a.debug_cmd == "pd-msg":
        sop, header, objects = parse_pd_msg(a.hex, a.sop)
        link.call(CMD_DEBUG_PD_MSG, bytes([sop]) + header + objects)
        return {"sop": sop, "header": int.from_bytes(header, "little"), "objects": len(objects) // 4}
    if a.debug_cmd in ("detach", "attach"):
        link.call(CMD_DEBUG_LINK, bytes([1 if a.debug_cmd == "attach" else 0]))
        return {"link": a.debug_cmd}
    if a.debug_cmd == "vbus-glitch":
        link.call(CMD_DEBUG_LINK, bytes([2]))
        return {"vbus_glitch": True}
    if a.debug_cmd == "mcu-temp":
        deci = -32768 if a.celsius == "off" else round(a.celsius * 10)
        link.call(CMD_DEBUG_LINK, bytes([3]) + deci.to_bytes(2, "little", signed=True))
        return {"mcu_temp": a.celsius}
    if a.debug_cmd == "cc-matrix":
        payload = bytes([a.v]) + (a.modes.to_bytes(2, "little") if a.modes is not None else b"")
        link.call(CMD_DEBUG_CC_MATRIX, payload)
        return {"cc_matrix": a.v, "cc_modes": a.modes}
    if a.debug_cmd == "vconn":
        p = link.call(CMD_DEBUG_VCONN, bytes([{"status": 0, "swap": 1, "off": 2, "roundtrip": 3, "data-reset": 4}[a.op]])).payload
        st = ["off", "swap-sent", "settling", "on", "releasing", "failed", "give-sent", "give-wait"]
        why = ["none", "accepted", "rejected", "wait", "not-supported", "timeout", "released-by-partner", "refused", "abort",
               "overcurrent", "overtemp"]
        return {"vconn": {"ok": bool(p[0]), "state": st[p[1]] if p[1] < len(st) else p[1],
                          "why": why[p[2]] if p[2] < len(why) else p[2], "pin_on": bool(p[3]), "swaps_rx": p[4],
                          "active_cc": p[5], "cc1_mv": p[6] | p[7] << 8, "cc2_mv": p[8] | p[9] << 8}}
    if a.debug_cmd == "epr-info":
        op = {"status": 0, "ask": 1, "force": 2}[a.op]
        return {"epr_info": decode_epr_info(link.call(CMD_DEBUG_EPR_INFO, bytes([op])).payload)}
    if a.debug_cmd == "lcd":
        return {"lcd": decode_lcd(link.call(CMD_DEBUG_LCD).payload)}
    if a.debug_cmd == "flash":
        if a.op == "irq":
            bits = {"off": 0, "erase": 1, "program": 2, "both": 3}[a.mode or "off"]
            return {"flash": decode_flash(link.call(CMD_DEBUG_LCD, bytes([3, 1, bits])).payload)}
        op = {"reset": 0, "bench-half": 2, "bench-word": 3}[a.op]
        return {"flash": decode_flash(link.call(CMD_DEBUG_LCD, bytes([3, op, 1 if a.confirm else 0])).payload)}
    if a.debug_cmd == "loop":
        payload = bytes([1, a.page, 1 if a.reset else 0])
        out = decode_loop(link.call(CMD_DEBUG_LCD, payload).payload)
        try:   # which stage stalled (op 2); older firmware answers BadArg
            out.update(decode_stages(link.call(CMD_DEBUG_LCD, bytes([2, 0, 1 if a.reset else 0])).payload))
        except RemoteError as e:
            if e.status != STATUS_BAD_ARG:
                raise
        if "idle_ms" in out and 0 < out["elapsed_ms"] < IDLE_WRAP_MS:
            out["busy_pct"] = round(100.0 * max(0.0, 1 - out["idle_ms"] / out["elapsed_ms"]), 1)
        return {"loop": out}
    if a.debug_cmd == "cc-probe":
        payload = bytes([a.sw0, a.pc]) + a.ms.to_bytes(2, "little") + (a.modes.to_bytes(2, "little") if a.modes is not None else b"")
        saved, link.timeout_s = link.timeout_s, max(link.timeout_s, a.ms / 1000.0 + 2.0)   # the K2 blocks for the hold
        try:
            p = link.call(CMD_DEBUG_CC_PROBE, payload).payload
        finally:
            link.timeout_s = saved
        return {"cc_probe": decode_cc_probe(p), "cc_probe_args": {"sw0": a.sw0, "pc": a.pc, "ms": a.ms, "modes": a.modes}}
    if a.debug_cmd == "eeprom":
        try:
            return {"eeprom": eeprom_dump.run(lambda payload: link.call(CMD_DEBUG_EEPROM, payload).payload, a)}
        except ValueError as e:
            raise EepromFailed(str(e)) from None
    raise ValueError(a.debug_cmd)


def decode_cc_probe(p):
    """DebugCcProbe reply: flags n sw0 sw1 pc modes(u16), then n x [t_us u32, cc1_raw u16, cc2_raw u16, vbus_mv u16,
    st0_cc1, st0_cc2]. raw 0xFFFF / vbus 0xFFFF = no reading. st0: BC_LVL bits 1:0, COMP bit 5, VBUSOK bit 7."""
    _need(p, 7, "cc-probe")
    flags, n, sw0, sw1, pc = p[0], p[1], p[2], p[3], p[4]
    modes = p[5] | p[6] << 8
    _need(p, 7 + 12 * n, "cc-probe samples")
    samples = []
    for k in range(n):
        t_us, cc1, cc2, vbus = struct.unpack_from("<IHHH", p, 7 + 12 * k)
        st1, st2 = p[7 + 12 * k + 10], p[7 + 12 * k + 11]
        samples.append({
            "t_us": t_us,
            "cc1_raw": None if cc1 == 0xFFFF else cc1, "cc2_raw": None if cc2 == 0xFFFF else cc2,
            "cc1_mv": None if cc1 == 0xFFFF else cc1 * 3300 // 4096, "cc2_mv": None if cc2 == 0xFFFF else cc2 * 3300 // 4096,
            "vbus_mv": None if vbus == 0xFFFF else vbus,
            "meas_cc1": {"bc_lvl": st1 & 3, "comp": bool(st1 & 0x20), "vbusok": bool(st1 & 0x80)},
            "meas_cc2": {"bc_lvl": st2 & 3, "comp": bool(st2 & 0x20), "vbusok": bool(st2 & 0x80)},
        })
    return {"aborted": bool(flags & 1), "restored": bool(flags & 2),
            "snapshot": {"sw0": f"0x{sw0:02X}", "sw1": f"0x{sw1:02X}", "pc": pc, "modes": f"0x{modes:03X}"},
            "samples": samples}


def render_cc_probe(r):
    a, p = r["cc_probe_args"], r["cc_probe"]
    head = (f"cc-probe sw0=0x{a['sw0']:02X} pc={a['pc']} ms={a['ms']}: "
            + ("ABORTED, VBUS rose; " if p["aborted"] else "") + ("restored" if p["restored"] else "RESTORE NOT CONFIRMED")
            + f" (was sw0={p['snapshot']['sw0']} sw1={p['snapshot']['sw1']} pc={p['snapshot']['pc']} modes={p['snapshot']['modes']})")

    def mv(v):
        return "-" if v is None else f"{v}"
    rows = []
    for s in p["samples"]:
        m1, m2 = s["meas_cc1"], s["meas_cc2"]
        rows.append(f"  t={s['t_us'] / 1000.0:8.3f} ms  CC1 {mv(s['cc1_raw']):>4} ({mv(s['cc1_mv']):>4} mV)  "
                    f"CC2 {mv(s['cc2_raw']):>4} ({mv(s['cc2_mv']):>4} mV)  VBUS {mv(s['vbus_mv']):>5} mV  "
                    f"meas1 bc={m1['bc_lvl']} comp={int(m1['comp'])}  meas2 bc={m2['bc_lvl']} comp={int(m2['comp'])}")
    return "\n".join([head] + rows)


def hold_ms(text):
    v = int(text)
    if not 10 <= v <= 5000:
        raise argparse.ArgumentTypeError("hold time must be 10..5000 ms")
    return v


# pd::EprInfo in order; the ask's pd::Err differs from PD_ERRS only in how BadChoice reads for this command
EPR_INFO_STATES = ["none", "pending", "got", "refused", "timeout"]
EPR_INFO_ERRS = ["ok", "no source caps", "bad PDO position", "over the voltage cap", "bad voltage", "inline",
                 "busy (already asked, in EPR mode, or not ready)", "not asked: PDO 1 has no EPR bit (op force asks anyway)"]


def decode_epr_info(p):
    """DebugEprInfo reply: [ok, err, state, n] + n raw PDO words (positions 1..n; EPR ones from 8), then (newer firmware)
    held u8: no live list, the words are the EPR list the K2's Offers page still shows (k2/core/held.hpp)."""
    _need(p, 4, "epr-info")
    ok, err, state, n = p[0], p[1], p[2], p[3]
    _need(p, 4 + 4 * n, "epr-info pdos")
    pdos = [int.from_bytes(p[4 + 4 * k:8 + 4 * k], "little") for k in range(n)]
    return {"ok": bool(ok), "err": EPR_INFO_ERRS[err] if err < len(EPR_INFO_ERRS) else err,
            "state": EPR_INFO_STATES[state] if state < len(EPR_INFO_STATES) else state,
            "num_pdos": n, "raw": pdos, "held": len(p) > 4 + 4 * n and bool(p[4 + 4 * n]), "epr_pdos": [f"{k + 1}:0x{w:08X}" for k, w in enumerate(pdos) if k >= 7 and w],
            # every raw word by position; an all-zero word is padding (unused SPR slots up to 7), not a PDO
            "words": [f"{k + 1}:0x{w:08X}" + ("" if w else " (empty)") for k, w in enumerate(pdos)]}


def decode_lcd(p):
    """DebugLcd reply: [flags (bit0 DMA built in, bit1 DMA trusted), transfers u32, stalls u32], then (newer firmware)
    paint totals since boot: [pixels sent to the panel u32, ms inside lcd stream calls u32, ms inside fs flash writes u32],
    then the LCD SPI3 clock divider u8 (4 at every boot since 2026-11-12, 8 on older firmware; 8 or 2 after the lab switch `lcd spi <n>`), then the longest time the
    charger-test page sat blocked from painting in the current or last run, u16 ms (0 = never; the key is absent on an
    older firmware); then (newer firmware) the flash store totals: erases, erase_ms, erase_max_us, prog_hw, prog_ms,
    prog_max_us (u32 each), irq_wait u8, the store register set u8, lost_ms u32 (SysTick missed under masked erases since the
    reset) and prog_words u32 (the half-words of prog_hw that went out as 32-bit word programs)."""
    _need(p, 9, "lcd")
    state = "disabled" if not p[0] & 1 else ("ok" if p[0] & 2 else "stalled")
    r = {"dma": state, "transfers": int.from_bytes(p[1:5], "little"), "stalls": int.from_bytes(p[5:9], "little")}
    if len(p) >= 21:
        r["paint_px"] = int.from_bytes(p[9:13], "little")
        r["paint_ms"] = int.from_bytes(p[13:17], "little")
        r["fs_ms"] = int.from_bytes(p[17:21], "little")
    if len(p) >= 22:
        r["spi_div"] = p[21]
    if len(p) >= 24:
        r["blocked_ms"] = int.from_bytes(p[22:24], "little")
    if len(p) >= 48:   # flash store ops since boot or the last reset, timed on the cycle counter (erases count in full)
        for i, k in enumerate(("erases", "erase_ms", "erase_max_us", "prog_hw", "prog_ms", "prog_max_us")):
            r[k] = int.from_bytes(p[24 + 4 * i:28 + 4 * i], "little")
    if len(p) >= 50:
        r["irq_wait"] = p[48]   # bit0: interrupts on while a bank-2 erase waits, bit1: while a program waits
        r["bank"] = p[49]       # store register set: 2, 1, 0 = not yet known this boot
    if len(p) >= 54:            # ms SysTick missed under masked erases since the reset (the save clock adds them)
        r["lost_ms"] = int.from_bytes(p[50:54], "little")
    if len(p) >= 58:            # half-words of prog_hw programmed as 32-bit words
        r["prog_words"] = int.from_bytes(p[54:58], "little")
    return r


FLASH_BENCH_ERRS = ["ok", "rings not up", "busy", "no blank debug-ring sector", "program failed", "erase failed"]
FLASH_STATUS = ["ok", "refused", "busy", "key fail", "program error", "write protect", "verify failed"]


def decode_flash(p):
    """DebugLcd op 3 reply (21 bytes): op, err (FLASH_BENCH_ERRS), flash status (FLASH_STATUS), the debug-ring sector used
    (255 none), irq_wait, prog_us u32, erase_us u32 (cycle counter), lost_ms u32 (the ms SysTick missed in the erase:
    about erase_us / 1000 with interrupts masked, 0 or 1 when they ran through it), units u16, bad u16
    (words that read back wrong), then (newer firmware) wait_spins u32: the erase's busy-wait iterations. With interrupts on,
    spins far below a masked erase's (per erase_us) mean the core sat stalled in an interrupt entry until the erase ended."""
    _need(p, 21, "flash")
    u32 = lambda i: int.from_bytes(p[i:i + 4], "little")
    return {"op": {0: "reset", 1: "irq", 2: "bench-half", 3: "bench-word"}.get(p[0], p[0]),
            "err": FLASH_BENCH_ERRS[p[1]] if p[1] < len(FLASH_BENCH_ERRS) else p[1],
            "flash": FLASH_STATUS[p[2]] if p[2] < len(FLASH_STATUS) else p[2], "sector": p[3], "irq_wait": p[4],
            "prog_us": u32(5), "erase_us": u32(9), "lost_ms": u32(13),
            "units": int.from_bytes(p[17:19], "little"), "bad": int.from_bytes(p[19:21], "little"),
            **({"wait_spins": u32(21)} if len(p) >= 25 else {})}


IDLE_WRAP_MS = 4_294_967   # the K2 sums the sleep in a u32 of microseconds: a longer window has no busy share
LOOP_BUCKETS = ["<=1", "<=2", "<=5", "<=10", "<=20", "<=50", "<=100", ">100"]   # ms, k2/core/loop_stats.hpp kEdgesMs


def decode_loop(p):
    """DebugLcd op 1 reply (58 bytes): elapsed ms u32; the gap between main-loop passes as max u16 + 8 bucket counts u16;
    the gap between 1 ms PD services (the pass or the LCD idle hook) the same way; the asked page's longest pass (page u8,
    us u32, px u32); the longest pass on any page (page u8, us u32, px u32). Counts saturate at 65535."""
    _need(p, 58, "loop")

    def u16(o):
        return int.from_bytes(p[o:o + 2], "little")

    def u32(o):
        return int.from_bytes(p[o:o + 4], "little")
    loop = [u16(6 + 2 * i) for i in range(8)]
    svc = [u16(24 + 2 * i) for i in range(8)]
    return {"elapsed_ms": u32(0), "loop_max_ms": u16(4), "loop_hist": dict(zip(LOOP_BUCKETS, loop)),
            "svc_max_ms": u16(22), "svc_hist": dict(zip(LOOP_BUCKETS, svc)),
            "page": p[40], "page_ms": u32(41) / 1000.0, "page_px": u32(45),
            "worst_page": p[49], "worst_ms": u32(50) / 1000.0, "worst_px": u32(54),
            "over_20ms": sum(loop[5:])}


def decode_stages(p):
    """DebugLcd op 2 reply: the longest non-idle main-loop stage since the last reset (id u8, us u32), the stalls over 10 ms
    since boot (u32), n u8, then per stage id its passes over 20 ms (u8, saturating at 255), then (firmware since 2026-12-22)
    the main loop's sleep in ms (u32) over op 1's window. k2::stage (stage_meter.hpp)."""
    _need(p, 10, "stages")
    n = p[9]
    _need(p, 10 + n, "stages")

    def name(i):
        return STAGE_NAMES[i] if i < len(STAGE_NAMES) else str(i)
    return {"worst_stage": name(p[0]), "worst_stage_ms": int.from_bytes(p[1:5], "little") / 1000.0,
            "stalls_since_boot": int.from_bytes(p[5:9], "little"),
            "stage_over_20ms": {name(i): p[10 + i] for i in range(n) if p[10 + i]},
            **({"idle_ms": int.from_bytes(p[10 + n:14 + n], "little")} if len(p) >= 14 + n else {})}


def cmd_reboot(link, a):
    link.call(CMD_REBOOT)
    return {"reboot": True}


def dfu_payload(reset="sys"):
    """magic, plus a reset-mode byte for iwdg (sys keeps the original 4-byte form)."""
    return DFU_MAGIC + (b"\x01" if reset == "iwdg" else b"")


def factory_wipe_payload(reset="sys"):
    return FACTORY_WIPE_MAGIC + (b"\x01" if reset == "iwdg" else b"")


class WipeFailed(Exception):
    pass


def decode_factory_wipe(p):
    _need(p, 14, "factory-wipe")
    u16 = lambda o: int.from_bytes(p[o:o + 2], "little")
    err = p[0]
    return {"err": WIPE_ERRS[err] if err < len(WIPE_ERRS) else str(err), "err_code": err,
            "sectors": u16(1), "erased": u16(3), "verified": u16(5), "failed": u16(7),
            "first_fail": int.from_bytes(p[9:13], "little"),
            "status": FLASH_STATUS[p[13]] if p[13] < len(FLASH_STATUS) else str(p[13])}


def cmd_factory_wipe(link, a):
    saved, link.timeout_s = link.timeout_s, max(link.timeout_s, WIPE_TIMEOUT_S)
    try:
        p = link.call(CMD_FACTORY_WIPE, factory_wipe_payload(getattr(a, "reset", "sys"))).payload
    finally:
        link.timeout_s = saved
    r = decode_factory_wipe(p)
    if r["err_code"] == 1:
        raise WipeFailed(f"factory wipe: erase failed at 0x{r['first_fail']:08X} ({r['status']}) after "
                         f"{r['erased']} of {r['sectors']} sectors; the K2 is NOT in DFU and stays in the "
                         "app (its file system is gone until the next boot formats it)")
    if r["err_code"]:
        raise WipeFailed(f"factory wipe: {r['failed']} sectors do not read blank (first 0x{r['first_fail']:08X}); "
                         f"{r['verified']} of {r['sectors']} verified; the K2 is NOT in DFU and stays in the app")
    return r


class DumpFailed(Exception):
    pass


class EepromFailed(Exception):
    """The host or firmware refused the EEPROM lab command (a refusal with its reason, not a crash)."""


def flash_dump_payload(addr, n):
    return addr.to_bytes(4, "little") + bytes([n])


def _flash_dump_pass(link):
    """One read of the whole area, 48 bytes per request; every reply echoes address and length."""
    out = bytearray()
    addr = FLASH_DUMP_BASE
    while addr < FLASH_DUMP_END:
        n = min(FLASH_DUMP_CHUNK, FLASH_DUMP_END - addr)
        p = link.call(CMD_FLASH_DUMP, flash_dump_payload(addr, n)).payload
        _need(p, 5 + n, "flash-dump")
        if int.from_bytes(p[:4], "little") != addr or p[4] != n:
            raise DumpFailed(f"flash-dump: the reply for 0x{addr:08X} (+{n}) answers a different window; "
                             "the firmware does not match this tool")
        out += p[5:5 + n]
        addr += n
    return bytes(out)


def cmd_flash_dump(link, a):
    """Dump 0x080E0000..0x08100000 through the running app, twice, and keep native_nvram.bin."""
    import hashlib
    first = _flash_dump_pass(link)
    second = _flash_dump_pass(link)
    if first != second:
        raise DumpFailed("flash-dump: the two passes differ; nothing was written. Check the cable and run it again")
    outdir = Path(a.outdir)
    outdir.mkdir(parents=True, exist_ok=True)
    (outdir / "native_nvram.bin").write_bytes(first)
    return {"file": str(outdir / "native_nvram.bin"), "size": len(first),
            "range": f"0x{FLASH_DUMP_BASE:08X}-0x{FLASH_DUMP_END:08X}", "two_pass_verified": True,
            "sha256": hashlib.sha256(first).hexdigest(), "blank": first.count(0xFF) == len(first)}


def boot_info_payload(part, off):
    return bytes([part]) + off.to_bytes(2, "little")


KEY_PINS = ((1, "OK"), (2, "PLUS"), (4, "BACK"), (8, "MINUS"))   # k2::bootinfo::kPa* (1 = pin high = released)
KEY_MASK = ((1, "BACK"), (2, "MINUS"), (4, "OK"), (8, "PLUS"))   # k2::bootmode::k*


def parse_bootinfo_text(text):
    """The K2B1 line of k2/core/bootinfo.hpp as a dict; ValueError when it is not one."""
    toks = text.split()
    if not toks or toks[0] != "K2B1":
        raise ValueError(f"not a K2B1 boot-info line: {text[:40]!r}")
    f = dict(t.split("=", 1) for t in toks[1:] if "=" in t)

    def hx(v):
        return int(v, 16)

    pin = [int(x, 16) if i < 3 else x == "1" for i, x in enumerate(f["pin"].split(","))]
    pa, keys = hx(f["pa"]), hx(f["k"])
    out = {"fw": f["fw"], "git": f["g"], "proto": int(f["p"]),
           "t_ms": int(f["t"]), "vbus_mv": int(f["vb"]), "cc1_mv": int(f["c1"]), "cc2_mv": int(f["c2"]),
           "plus_held": f["pl"] == "1", "mode": f["m"], "keys": keys, "pa": pa,
           "keys_pressed": [n for bit, n in KEY_MASK if keys & bit], "pins_low": [n for bit, n in KEY_PINS if not pa & bit],
           "reset_flags": hx(f["rf"]), "warm": f["w"] == "1",
           "pin": {"initial": pin[0], "now": pin[1], "boot": pin[2], "inherited": pin[3]},
           "mark": None if f["mk"] == "-" else hx(f["mk"]), "move": None, "readbacks": [], "notes": [], "notes_not_shown": 0}
    ri = f.get("ri")
    if ri is not None:   # the Rd intent marker as the boot read it (absent before 1.0.0-521)
        out["rd_marker"] = ({"read": False} if ri == "-" else {"read": True, "record": None} if ri == "0" else
                            {"read": True, "record": {"s": "session", "a": "reattach", "r": "rescan"}.get(ri[0], ri[0]),
                             "pin": int(ri[1]), "canary": ri[2] == "y", "host": ri[3] == "y"})
    if "sr" in f:
        out["sram_probe_words"] = int(f["sr"])
    if "bp" in f:
        b, prev = f["bp"].split(":")
        out["session"] = {"boots": int(b), "previous": prev == "1"}
    ck = f.get("ck")
    if ck is not None and ck[0] in "hi":   # the PLL source (absent before this field; "-" = init had not run): h crystal, i HICK fallback, then the failed polls
        out["clock_src"] = "hext" if ck[0] == "h" else "hick"
        out["hext_wait"] = int(ck[1:] or 0)
    if f["mv"] != "-":
        ms, pins, vbus, c1, c2 = f["mv"].split(":")
        frm, to = pins.split(">")
        out["move"] = {"ms": int(ms), "from": int(frm, 16), "to": int(to, 16), "vbus_mv": int(vbus), "cc1_mv": int(c1), "cc2_mv": int(c2)}
    if f["sw"] != "-":
        for item in f["sw"].split(","):
            v, ms = item.split("@")
            out["readbacks"].append({"ms": int(ms), "sw0": hx(v)})
    if f["n"] != "-":
        for item in f["n"].split(","):
            if item.startswith("+"):
                out["notes_not_shown"] = int(item[1:])
                continue
            i = max(item.rfind("s"), item.rfind("c"))
            out["notes"].append({"ms": int(item[:i]), "kind": "sw0" if item[i] == "s" else "cc", "val": hx(item[i + 1:])})
    return out


def cmd_bootinfo(link, a):
    """Read the K2B1 text (48 bytes per request) and the first-seconds power samples (5 per request)."""
    chunks, off, total = [], 0, None
    while total is None or off < total:
        p = link.call(CMD_BOOT_INFO, boot_info_payload(BOOT_INFO_TEXT, off)).payload
        _need(p, 6, "bootinfo")
        n = p[5]
        _need(p, 6 + n, "bootinfo")
        if p[0] != BOOT_INFO_TEXT or int.from_bytes(p[1:3], "little") != off:
            raise DumpFailed(f"bootinfo: the reply for text offset {off} answers a different window; the firmware does not match this tool")
        if total is not None and int.from_bytes(p[3:5], "little") != total:
            raise DumpFailed("bootinfo: the text length changed between chunks; run it again")
        total = int.from_bytes(p[3:5], "little")
        chunks.append(bytes(p[6:6 + n]))
        off += n
        if n == 0:
            break
    text = b"".join(chunks).decode("ascii")
    if len(text) != total:
        raise DumpFailed(f"bootinfo: got {len(text)} of {total} text bytes")
    samples, idx, count = [], 0, None
    while count is None or idx < count:
        p = link.call(CMD_BOOT_INFO, boot_info_payload(BOOT_INFO_SAMPLES, idx)).payload
        _need(p, 6, "bootinfo")
        n = p[5]
        _need(p, 6 + 9 * n, "bootinfo")
        if p[0] != BOOT_INFO_SAMPLES or int.from_bytes(p[1:3], "little") != idx:
            raise DumpFailed(f"bootinfo: the reply for sample {idx} answers a different window; the firmware does not match this tool")
        count = int.from_bytes(p[3:5], "little")
        for k in range(n):
            d = p[6 + 9 * k:6 + 9 * (k + 1)]
            samples.append({"ms": (idx + k) * 50, "vbus_mv": int.from_bytes(d[0:2], "little"), "cc1_mv": int.from_bytes(d[2:4], "little"),
                            "cc2_mv": int.from_bytes(d[4:6], "little"), "aux_mv": int.from_bytes(d[6:8], "little"), "plus": bool(d[8] & 1)})
        idx += n
        if n == 0:
            break
    return {"qr_text": text, "bootinfo": parse_bootinfo_text(text), "samples": samples}


def render_bootinfo(r):
    b = r["bootinfo"]
    pin = lambda v: {0: "none", 1: "CC1", 2: "CC2"}.get(v, f"0x{v:X}")
    lines = [f"boot-info for firmware {b['fw']} build {b['git']} (proto {b['proto']}): mode {b['mode']}, keys at reset {', '.join(b['keys_pressed']) or 'none'} "
             f"(mask 0x{b['keys']:X}; pins low: {', '.join(b['pins_low']) or 'none'}), "
             f"reset flags 0x{b['reset_flags']:08X} ({'warm' if b['warm'] else 'cold'})",
             f"Rd pin: first {pin(b['pin']['initial'])}, now {pin(b['pin']['now'])}, restore {pin(b['pin']['boot'])}"
             + (", inherited from the pin mark" if b["pin"]["inherited"] else "")
             + (f"; pin mark 0x{b['mark']:04X}" if b["mark"] is not None else "")]
    m = b["move"]
    if m:
        vb = "no power-monitor answer" if m["vbus_mv"] < 0 else f"VBUS {m['vbus_mv']} mV"
        lines.append(f"Rd moved CC{m['from']} -> CC{m['to']} at {m['ms']} ms ({vb}, CC1 {m['cc1_mv']} mV, CC2 {m['cc2_mv']} mV)")
    else:
        lines.append("Rd did not move")
    if b["readbacks"]:
        lines.append("SWITCHES0 read back: " + ", ".join(f"0x{x['sw0']:02X} at {x['ms']} ms" for x in b["readbacks"]))
    if b["notes"]:
        lines.append("first writes: " + ", ".join(f"{x['ms']} ms {x['kind']} 0x{x['val']:02X}" for x in b["notes"])
                     + (f" (+{b['notes_not_shown']} not shown)" if b["notes_not_shown"] else ""))
    if b.get("clock_src") in ("hext", "hick"):
        lines.append("clock: " + ("HEXT 8 MHz crystal" if b["clock_src"] == "hext" else "HICK fallback, no crystal") + f" ({b['hext_wait']} failed polls)")
    lines.append(f"now: uptime {b['t_ms']} ms, VBUS {b['vbus_mv']} mV, CC1 {b['cc1_mv']} mV, CC2 {b['cc2_mv']} mV, PLUS {'held' if b['plus_held'] else 'up'}; "
                 f"{len(r['samples'])} power samples of the first seconds (use --json to read them)")
    lines.append(r["qr_text"])
    return "\n".join(lines)


def fault_payload(kind):
    return FAULT_MAGIC + bytes([FAULT_KINDS[kind]])


def cmd_fault(link, a):
    link.call(CMD_DEBUG_FAULT, fault_payload(a.kind))
    return {"fault": a.kind}


def cmd_dfu(link, a):
    link.call(CMD_DFU_ENTER, dfu_payload(getattr(a, "reset", "sys")))
    return {"dfu": True}


def cmd_log(link, a):
    payload = b"" if a.state is None else bytes([1 if a.state == "on" else 0])
    return {"log_on": bool(link.call(CMD_LOG, payload).payload[0])}


def cmd_events(link, a, out=print, clock=time.monotonic):
    """`events`: arms the change events and prints each one as a JSON line until Ctrl-C (or --count events, --seconds);
    keeps them armed every 5 s, turns them off at the end. --status reads the state only."""
    if a.status:
        return decode_events_reply(link.call(CMD_EVENTS, bytes([EV_STATUS])).payload)
    tr, t0, n = ChangeTracker(), clock(), 0
    pending = []
    prev_tap = link.tap

    def tap(raw):                      # events read while a keepalive waits for its answer
        if prev_tap:
            prev_tap(raw)
        if is_event(raw):
            pending.append(decode_event(raw))
    link.tap = tap

    def emit(e):
        nonlocal n
        e = {"t": round(clock() - t0, 3), **e}
        out(json.dumps(e))
        n += 1

    def arm():
        r = decode_events_reply(link.call(CMD_EVENTS, bytes([EV_ARM])).payload)
        if not r["on"]:
            raise FrameError("the K2 did not arm the change events")
        lost = tr.armed(r)
        return lost

    def done():
        return (a.count and n >= a.count) or (a.seconds and clock() - t0 >= a.seconds)
    try:
        arm()
        next_ka = clock() + EVENTS_KEEPALIVE_S
        while not done():
            while pending and not done():
                ev = pending.pop(0)
                if ev["kind"] == 1:
                    emit(tr.event(ev))
            if done():
                break
            if clock() >= next_ka:
                lost = arm()
                if lost:
                    emit(lost)
                next_ka = clock() + EVENTS_KEEPALIVE_S
                continue
            link._read(200)            # the tap queues any event
    finally:
        link.tap = prev_tap
        try:
            link.call(CMD_EVENTS, bytes([EV_OFF]))
        except (RemoteTimeout, RemoteError, FrameError):
            pass
    return None


def fmt_readout(s):
    # Magnitudes only; the direction is a separate word (JSON keeps the signed current_ma).
    return (f"{s['vbus_mv'] / 1000:7.3f} V  {abs(s['current_ma']) / 1000:7.3f} A  "
            f"{abs(s['power_mw']) / 1000:7.3f} W  {s['direction']:7s}  {s['energy_mwh']} mWh  "
            f"page={s['page_name']}")


def cmd_watch(link, a, out=print):
    n = 0
    while a.count <= 0 or n < a.count:
        s = decode_state(link.call(CMD_GET_STATE).payload)
        out(json.dumps(s) if a.json else fmt_readout(s))
        n += 1
        time.sleep(a.interval / 1000)
    return None


def _plug_text(p, label):
    """Lines for one plug of the full read: its SVIDs, and the decoded or raw first mode of each."""
    if not p["svids_ack"]:
        return f"\n  {label}: no SVIDs reply"
    if not p["svids"]:
        return f"\n  {label}: no SVIDs"
    s = ""
    for e in p["svids"]:
        name = e["name"] or f"0x{e['svid']:04X}"
        if not e["mode_answered"]:
            s += f"\n  {label} {name}: no mode reply"
        elif "tbt" in e:
            t = e["tbt"]
            s += (f"\n  {label} {name}: {t['speed']} {'active' if t['active'] else 'passive'}"
                  f"{' optical' if t['optical'] else ''}{' retimer' if t['retimer'] else ''}{' rounded' if t['rounded'] else ''}")
        elif "dp" in e:
            d = e["dp"]
            s += f"\n  {label} {name}: {d['rate'] or 'rate not stated'} {d['cable']} pins {d['pins'] or '-'}"
        else:
            s += f"\n  {label} {name}: mode 0x{e['mode_vdo']:08X}"
    return s


def _emarker_full_text(r):
    f = r.get("full")
    if not f:
        return ""
    s = _plug_text(f["sop1"], "SOP'")
    if "sop2" in f:
        p2 = f["sop2"]
        s += f"\n  SOP'' identity: {'answered, ' + str(len(p2['id_vdos'])) + ' VDOs' if p2['id_ack'] else 'no reply'}"
        if p2["id_ack"] or p2["svids_ack"]:
            s += _plug_text(p2, "SOP''")
    return s


def _emarker_detail_text(r):
    if "sop" not in r:
        return ""
    s = (f"\n  {r['sop']} PD {r['pd_rev']} VDO v{r['vdo_version']}  latency {r['latency']}  "
         f"{r['termination']}{'  EPR cable' if r['epr_cable'] else ''}")
    if r["vdo2_valid"]:
        s += (f"\n  temp {r['max_temp_c']}/{r['shutdown_temp_c']} C  U3 power {r['u3_power']}  "
              f"USB4={'yes' if r['usb4'] else 'no'}  {r['usb_lanes']} lane(s)"
              f"{'  optical' if r['optical'] else ''}")
    if r["thunderbolt"]:
        s += "\n  Thunderbolt SVID 0x8087 advertised"
    if answered_line(r):
        s += "\n  " + answered_line(r)
    if read_line(r):
        s += "\n  " + read_line(r)
    if pull_down_line(r):
        s += "\n  " + pull_down_line(r)
    return s + _emarker_full_text(r)


def _ago(r):
    """Suffix for results that can be previous data: " (LAST, unplugged 1m 23s ago)"."""
    if not r.get("stale"):
        return ""
    s = r.get("age_s", 0)
    t = f"{s}s" if s < 60 else f"{s // 60}m {s % 60:02d}s" if s < 3600 else f"{s // 3600}h {s % 3600 // 60:02d}m"
    return f" (LAST, {t} ago)"


def render(name, r):
    """Human readable text for a command result."""
    text = _render(name, r)
    if name in ("emarker", "identity", "state") and r.get("stale"):   # not pdos: a detach empties that list
        first, _, rest = text.partition("\n")
        text = first + _ago(r) + ("\n" + rest if rest else "")
    return text


def _hunt_line(h):
    """The evidence of a refused 6 A row on one indented line: cause, the Request and what the source answered."""
    ans = h["answer"] + (f" after {h['answer_ms']} ms" if h["answer_ms"] else "")
    if "timeout" in h["flag_names"]:
        ans = "no answer"
    last = f"0x2717020{h['last_step'] & 15:X}" if h["last_step"] else "none"
    return (f"      hunt: {h['cause']} ({h['explanation']}); asked {h['req_mv'] / 1000:g} V {h['req_ma'] / 1000:g} A of pos {h['pos']} "
            f"({h['type']}, offered {h['apdo_ma'] / 1000:g} A, {h['caps']} caps); cable {h['cable_ma'] / 1000:g} A; "
            f"chain [{' '.join(h['flag_names'])}] last {last}; rdo {h['rdo']:#010x}; {ans}")


def _sweep_now(s):
    """The Running view's sweep phase ("Sweep 42%") and the setpoint whose Request is out."""
    return f"Sweep {s['pct']}%, req {s['set_mv'] / 1000:.2f} V"


def _render(name, r):
    if name == "charger-test" and r.pop("_summary", False):
        return charger_summary.summarize(r)
    if name == "charger-test" and "stopped" in r:   # `charger-test cancel`
        return "nothing to stop" if r["stopped"] == "nothing" else f"stopped the {r['stopped']}"
    if name == "charger-test" and "started" in r:   # `charger-test start`
        return f"run {r['run_id']} started (previous run {r['previous_run_id']})"
    if name == "charger-test" and "on_screen" in r:   # `charger-test view`
        pv, w = r["preview"], r["wait"]
        lines = [f"{r['stage']} (cursor {r['cursor']}/{r['rows']}{'' if r['on_screen'] else ', page not on screen'}): "
                 f"{r['message'] or '-'}"]
        if r.get("now") and r["now"]["interlude"] != "row":
            lines.append(f"  now: {r['now']['interlude']} stage, {r['now']['name']}")
        elif (r.get("now") or {}).get("sweep"):
            lines.append(f"  now: {_sweep_now(r['now']['sweep'])}")
        if r["confirming"]:
            lines.append(f"  START confirmation open, {r['confirm_left_ms']} ms left" + (" (announces the re-attach)" if r["confirm_reattach"] else ""))
        if w["total_ms"]:
            lines.append(f"  waiting {w['elapsed_ms'] / 1000:g} of {w['total_ms'] / 1000:g} s" +
                         (", retry" if w["retry"] else "") + (", Rd off" if w["paused"] else ""))
        if r["run_elapsed_s"]:
            lines.append(f"  running {r['run_elapsed_s']} s")
        lines.append(f"  preview: {pv['runnable']} run, {pv['skipped']} skip" +
                     (f"; START refused: {pv['refusal']}" + (f" at {pv['refusal_mv']} mV" if pv["refusal_mv"] else "")
                      if pv["refusal"] != "none" else ""))
        lines.append(f"  guard {r['guard']['topology']}; self-supplied {'yes' if r['self_supplied'] else 'no'}; "
                     f"sweeps pps {r['sweep_points']['pps']} avs {r['sweep_points']['avs']}; "
                     f"FCP/SCP/AFC {'shown' if r['legacy_units'] else 'hidden'}")
        return "\n".join(lines)
    if name == "charger-test":
        head =f"run {r['run_id']} rev {r['revision']}: {r['state']} ({r['reason']}); step {r['current']}/{r['total']}"
        if r.get("now") and r["now"]["interlude"] != "row":
            head += f" ({r['now']['interlude']} stage: {r['now']['name']})"
        elif (r.get("now") or {}).get("sweep"):
            head += f" ({_sweep_now(r['now']['sweep'])})"
        notes = ["  PASS = negotiation / voltage hold, not power or PD revision checks"]
        if r["selection"] is None:
            notes.append("  legacy schema: selection / source evidence unavailable; some entries omitted")
        else:
            sel, e = r["selection"], r["evidence"]
            notes.append(f"  run-selected {len(sel['run'])}; draft-selected {len(sel['configured'])}; setup {r['stage']}")
            rmdo = e["source_rmdo"]
            notes.append(f"  header {e['wire_revision']}; RMDO {rmdo['revision'] + ' self-report' if rmdo else 'not observed'}; "
                         "no independent minor-revision tests")
            cable = e["physical_cable"]
            notes.append(f"  start guards: monitor {e['monitor_mv']} mV; physical cable {cable['max_mv']} mV / "
                         f"{cable['max_ma']} mA ({'observed claims' if cable['observed'] else 'unknown default'}); "
                         f"spoof {'on' if e['spoof_on'] else 'off'}")
            q = e["ps_rdy"] or {"out_of_band": False, "inferred": False, "late": False, "worst_ms": 0}
            names = [n for k, n in (("out_of_band", "out of band"), ("inferred", "inferred"), ("late", "late")) if q[k]]
            if names:
                notes.append(f"  PS_RDY quirks: {', '.join(names)} (worst {q['worst_ms']} ms); no verdict reads them")
        rows = []
        for s in r["steps"]:
            rows.append(f"  {s['index']}: {s['protocol']} {s['target_mv']} mV -> {s['measured_mv']} mV "
                        f"{s['result']} ({s.get('explanation', s['reason'])}; {s['detail_reason']})")
            if "hunt" in s:
                rows.append(_hunt_line(s["hunt"]))
        if r.get("spec"):
            rows += ["  " + line for line in charger_summary._spec_lines(r["spec"])]
        return "\n".join([head] + notes + rows)
    if name == "diagnose" and isinstance(r, dict):
        return diagnose_text(r)
    if name == "mi-sink-key":
        return f"sink_key={r['sink_key']}/{r['key_count']} priv_keys={r['priv_keys']}"
    if name == "transcap" and isinstance(r, list):   # `transcap list`: the stored captures
        if not r:
            return "no stored captures"
        return "\n".join(f"  seq {c['seq']}: run {c['run_id']:#x} step {c['step']}, {c['reason']}" for c in r)
    if name == "blackbox" and isinstance(r, list):   # `blackbox captures`: the frozen captures
        if not r:
            return "no captures"
        lines = [f"  slot {c['slot']}: {c['trigger']}, {c['bytes']} bytes, "
                 + ("previous boot" if c.get("previous_boot") else f"{c['age_ms'] / 1000:g} s ago") for c in r]
        return "\n".join(lines)
    if not isinstance(r, dict):
        return json.dumps(r)
    if name == "match":
        head = f"match {r['verdict']}"
        if r["request_seen"]:
            head += f": PDO{r['want_pos']} {r['want_mv'] / 1000:g} V {r['want_ma'] / 1000:g} A"
        if r["caps_seen"]:
            head += f", charger max {r['src_max_mv'] / 1000:g} V {r['src_max_w']} W"
        rows = " ".join(f"{i + 1}:{s}" for i, s in enumerate(r["rows"]))
        return head + ("\n" + rows if rows else "")
    if name == "sink":
        lines = ["sink tab (Connection):"]
        if r["k2_sink"]:   # the K2 draws the power itself: ID + Sink + the link rows only
            lines.append("  ID: K2")
            lines.append("  Sink: K2 (sink mode OK)" if r["k2_sink_ok"] else "  Sink: K2 (sink mode PLUS)")
        else:
            lines.append("  ID: none (charger only, no sink side)" if r["charger_only"] else
                         f"  ID: {r['id']['sniffed'] or 'unknown'} "
                         f"(sniffed identity not exposed remotely; asked: {r['id']['asked']})")
            lines.append("  Request: " + (r["request"]["text"] if r["request"] else "none seen"))
            st = "  State: not exposed remotely"
            if r["flags"]:
                st += "; match flags: " + ", ".join(r["flags"])
            lines.append(st)
            lines.append("  Pwr: " + (r["pwr"] or "- (no PD contract; the Type-C budget row needs "
                                     "typec_ma, not exposed remotely)"))
            if r["data"]:
                lines.append(f"  Data: {r['data']}")
            caps = " ".join(r["caps"]) + (f" ({r['caps_src']})" if r["caps_src"] else "") if r["caps"] else "not seen"
            lines.append("  Caps: " + caps)
        lines.append("  USB: " + (r["usb"]["text"] or r["usb"]["family"]))
        if r["usb"]["tbt"]:
            lines.append(f"  Alt: {r['usb']['tbt']}")
        elif r["usb"]["dp"]:
            lines.append("  Alt: DP")
        return "\n".join(lines)
    if name == "pd":
        if r.get("twin") == "learn":
            return _render_learn_inline(r)   # pd interrogate --inline
        if r.get("pd_cmd") == "oppo-probe":
            return render_oppo(r)
        if r.get("pd_cmd") == "oppo-power":
            t = r["trigger"]
            return (f"oppo-power pdo={r['pos']} {r['mv'] / 1000:g} V {r['ma'] / 1000:g} A: {r['err']}; "
                    f"trigger {t['state']} result={t['result']} pdo={t['pos']} {t['mv'] / 1000:g} V {t['ma'] / 1000:g} A")
        if r.get("pd_cmd") == "handback":
            return f"handback {r['verdict']}"   # the lab op's verdict: allowed, or why it was refused
        # Inline the K2 is not the sink: the live contract is the one it observed, not its own trigger's snapshot.
        if r.get("pd_cmd") == "detach":
            then = f", VBUS was {r['vbus_mv'] / 1000:.2f} V" if r["result"] == "detached" else ""
            return f"pd detach: {r['result']} at K2 t={r['t_ms']} ms{then}; `pd attach` puts the Rd back"
        pdo = (f"contract pdo={r['obs_pos']} {r['obs_mv'] / 1000:g} V {r['obs_ma'] / 1000:g} A (observed inline)" if r.get("observed")
               else f"pdo={r['pos']} {r['mv'] / 1000:g} V {r['ma'] / 1000:g} A")
        return (f"trigger {r['state']} result={r['result']} held={r['held']}{'(auto)' if r.get('held') and r.get('auto_hold') else ''} epr={r['epr']} "
                f"{pdo} hard_resets={r['hard_resets']} source_hard_resets={r['source_hard_resets']}"
                + (f" Rd pin CC{r['pin']}" if r.get("pin") else "")   # a leftover pinned Rd (pd-reread --pin)
                + (f" Rd trying CC{r['trial_line']}" if r.get("trial_line") else "")   # the direct-plug schedule is live on that line
                + (f" line_moves={r['trial_moves']}" if r.get("trial_moves") else "")
                + (f" VBUS cut, Rd held on CC{r['cut_line']}" if r.get("cut_line") else "")
                + (" detached by command (`pd attach` ends it)" if r.get("detached") else "")
                + _cable_words(r)
                + ("; {} asked, not offered".format(_not_offered(r)[0]) + (f" (up to {r['offered_ma']} mA)" if r["offered_ma"] else "")
                   if r.get("result") == "not-offered" and r.get("asked_mv") else "")
                + _attach_warning(r) + _ra_advice(r))
    if name == "pd-reread":
        extra = " attaching" if r.get("attaching") else (" no contract" if r.get("attach_failed") else "")
        extra += " ra" if r.get("ra") else ""
        return (f"reread {r['state']}{extra} mask=0x{r['mask']:02X} answered={','.join(r['answered']) or '-'} "
                f"skipped={','.join(r['skipped']) or '-'} pdos {r['pdos_before']} -> {r['pdos_last']} "
                f"caps_rx={r['caps_rx']} avs={'yes' if r['avs'] else 'no'}")
    if name == "source-info":
        import source_info
        return (f"read: {r['read']}\n" if "read" in r else "") + source_info.render(r)
    if name == "stop":
        what = "stopped: " + ", ".join(r["active"]) if r["active"] else "nothing was active"
        vbus = f"VBUS {r['vbus_mv'] / 1000:.2f} V" if r["vbus_mv"] >= 0 else "VBUS n/a"
        return f"stop: {what}; {vbus}" + (" (fc release running: VBUS not settled yet)" if r["fc_release_busy"] else "")
    if name == "lease":
        if r["armed"]:
            return f"lease armed: {r['left_s']} s left of {r['length_s']} s"
        return f"lease not armed (next one {r['length_s']} s; the last ended: {r['ended']})"
    if name == "apple-read":
        if not r.get("armed") and not r.get("reads"):
            return "apple-read: not armed (this command arms it; off by default)"
        lines = [f"apple-read {r['why']} reads={r['reads']} ok={r['ok']}"]
        lines += [f"  {k}: {r[k]}" for k in APPLE_FIELDS if r.get(k)]
        return "\n".join(lines)
    if name == "identify-device":
        p, i = r["identify"], r["identity"]
        lines = [f"identify {p['state']} answered={','.join(p['answered']) or '-'} "
                 f"no_answer={','.join(p['no_answer']) or '-'} retries={p['retries']}"]
        if i["valid"]:
            who = f"vid=0x{i['vid']:04X} {i['vendor']} pid=0x{i['pid']:04X}" if _real(i["vid"]) else "vid=none pid=none"
            lines.append(f"  {who} bcd=0x{i['bcd']:04X}"
                         + (f" model={i['model']}" if i["model"] else ""))
        if i["svids"]:
            lines.append("  svids " + " ".join(f"0x{s:04X}" for s in i["svids"]))
        for n, raw in enumerate(p["sink_pdos"], 1):
            lines.append(f"  sink pdo {n}: 0x{raw:08X}")
        if p["revision"]:
            lines.append(f"  revision 0x{p['revision']:08X}")
        if p.get("dual_role"):
            lines.append(f"  dual-role ({', '.join(p['dual_role_why'])})")
        s = p.get("skedb")
        if s:
            lines.append(f"  sink ext: SPR PDP min {s['spr_min_w']}W op {s['spr_op_w']}W max {s['spr_max_w']}W"
                         + (f", EPR PDP min {s['epr_min_w']}W op {s['epr_op_w']}W max {s['epr_max_w']}W" if s["epr_max_w"] else "")
                         + f", modes {' + '.join(s['modes']) or 'none'}")
            lines.append(f"  sink ext raw {p['sink_ext']}")
        return "\n".join(lines)
    if name == "ping":
        return (f"K2 firmware {r['version']}" + (f" HW {r['hw']}" if "hw" in r else "") +
                (f" serial {r['serial']}" if "serial" in r else "") +
                f" git {r['git']} proto {r['proto']} "
                f"uptime {r['uptime_ms'] / 1000:.1f} s")
    if name == "info":
        head = render("ping", r)
        if r.get("clock_src") in ("hext", "hick"):
            head += "\nclock " + ("HEXT 8 MHz crystal" + (f", stable after {r['hext_wait']} polls" if r["hext_wait"] else "")
                                   if r["clock_src"] == "hext" else "HICK fallback: no crystal")
        c = r.get("cal")
        if not c:
            return head
        return (head + f"\ncal {c['status']} voltage_gain {c['voltage_gain']} "
                f"current_zero {c['current_zero']} current_gain {c['current_gain']}")
    if name == "state":
        return "\n".join(f"{k}: {v}" for k, v in r.items())
    if name == "pdos":
        lines = [f"source caps: valid={r['valid']} {r['spec_rev']} count={r['num_pdos']}"]
        for i, p in enumerate(r["pdos"]):
            lines.append(f"  [{i}] {p['type']:8} {p['min_mv'] / 1000:g}-{p['max_mv'] / 1000:g} V "
                         f"{p['max_ma'] / 1000:g} A {p['max_mw'] / 1000:g} W  raw=0x{p['raw']:08X}")
        if r.get("pdp_src") is not None:
            lines.append(f"  PDP {r['pdp_w']} W ({r['pdp_src']})" + (f", EPR PDP {r['epr_pdp_w']} W" if r.get("epr_pdp_w") else "")
                         + f", header 0x{r['raw_header']:04X}")
        e = r.get("epr_list")
        if e:
            lines.append(f"  EPR list: {e['state']}" + (", listed only (SPR mode)" if e["listed"] else "")
                         + (", held (no live list; as the Offers page)" if e.get("held") else ""))
            lines += [f"  EPR PDO {p['pos']}: {p['text']}  raw=0x{p['raw']:08X}" for p in e["pdos"]]
        return "\n".join(lines)
    if r.get("twin"):
        return render_twin(r)
    if r.get("cards"):
        k = r["cards"]
        if k == "list":
            if not r["list"]:
                return "no report cards"
            return "\n".join(f"  {c['no']:4} {report_card.title(c):27} fp={c['fp']} {_ids(c['vid'], c['pid']):9} "
                             f"{c.get('brand', ''):8} {str(c['pdp_w']) + 'W' if c.get('pdp_w') else '':5} runs={c['runs']}"
                             + (f" same x{c['times']}, last boot {c['last_boots']} up {c['last_uptime_s']}s" if c.get("times", 1) > 1 else "")
                             + (f" rebalanced x{c['rebalanced']}" if c.get("rebalanced") else "")   # v8 field (offset 196)
                             + (f" level={c['level']}" if c.get("level") else "")   # the run's level (offset 197; Medium has no key)
                             + (f" list {c['list']['w']}W {c['list']['cls']} {c['list']['n']} PDOs{' EPR listed only' if c['list'].get('listed') else ''} id={format(c['list']['sid'], '08X') if c['list']['sid'] else 'none'}" if c.get("list") else "")   # op 6
                             for c in r["list"])
        if k == "show":
            t = r["card"].get("list")
            return charger_summary.summarize_card(r["card"]) + (
                f"\n- List: {t['w']}W, {t['n']} PDOs{', EPR listed only' if t.get('listed') else ''}, cable {t['cls']}, charger id {format(t['sid'], '08X') if t['sid'] else 'none'}" if t else "") + _prov_lines(r["card"])
        if k == "export":
            return f"wrote {r['count']} cards to {r['file']}"
        if k == "delete":
            return f"deleted card {r['no']}"
        if k == "merge":
            return f"merged card {r['src']} into card {r['no']}: {report_card.title(r['card'])}, runs={r['card']['runs']}"
        if k == "set-id":
            return f"card {r['no']} charger id {_ids(r['card']['vid'], r['card']['pid'])} ({r['card']['name']})"
        if k == "steps":
            steps = r["steps"]
            if steps is None:
                return f"card {r['no']}: no per-step results"
            lines = [f"card {r['no']}: {len(steps)} steps"]
            if r.get("dropped"):
                lines[0] += f"; warning: the plan dropped {r['dropped']} rows past the step table (never run)"
            lines += ["  " + x for x in report_card.deep_lines(r.get("deep_checks"))]
            for i, s in enumerate(steps):
                v = {2: "PASS", 3: "FAIL", 4: "SKIP"}.get(s["verdict"], str(s["verdict"]))
                lines.append(f"  [{i:2}] g={s['group']} a={s['alg']} {s['mv']}mV (meas {s['measured_mv']}mV) {s['ma']}mA {v}")
            return "\n".join(lines)
        if k == "deep":
            d = r["deep"]
            if d is None:
                return f"card {r['no']}: no Deep block"
            return f"card {r['no']}: Deep block with " + (", ".join(sorted(d)) or "nothing") + " (--json for the values)"
        return f"card {r['no']} is now {r['card']['name']}"
    if r.get("emlib"):
        k = r["emlib"]
        if k == "learn":
            return render_learn(r)
        if k == "unmatched":
            return render_unmatched(r)
        if k == "probe":
            return render_ra_probe(r)
        if k == "list":
            if not r["cables"]:
                return "no saved cables"
            return "\n".join(f"  {c['seq']:4} {c['name']}  {_vid_pid(c['vid'], c['pid'])}" for c in r["cables"])
        if k == "save":
            name = f"{r['cable']['name']} (id {r['seq']})"
            text = (f"updated {name} with the full read" if r.get("updated")
                    else f"{'already saved' if r['existed'] else 'saved'} as {name}")
            if r.get("cut"):
                text += f"; {r['cut']} of the cable's answers did not fit and {'was' if r['cut'] == 1 else 'were'} left out"
            return text
        if k == "export":
            return json.dumps(r["document"], indent=2)
        if k == "delete":
            return f"deleted id {r['seq']}"
        if k == "rename":
            return f"id {r['seq']} is now {r['cable']['name']}"
        if not r["active"]:
            who = "off"
        elif r.get("builtin") is not None:
            who = f"ARMED built-in {BUILTIN_LABELS.get(r['builtin'], '?')} (builtin:{r['builtin']})"
        else:
            who = f"ARMED id {r['seq']}" if r["seq"] else "ARMED (identity not named)"
        return f"spoof {who} requests={r['requests']} replies={r['replies']}"
    if name == "emarker":
        vdos = " ".join(f"0x{v:08X}" for v in r["vdos"])
        known = r["vid"] not in (0, 0xFFFF)   # pd::real_vid: a placeholder is no identity, never printed
        ids = f"vid=0x{r['vid']:04X} pid=0x{r['pid']:04X}" if known else "vid=none pid=none"
        return (f"e-marker valid={r['valid']} active={r['active']} vendor={r['vendor'] if known else 'none'!r} {ids} speed={r['speed']!r}\n"
                f"  {r['max_voltage_v']} V {r['max_current_a']} A {r['max_power_w']} W  VDOs: {vdos}"
                + _emarker_detail_text(r))
    if name == "identity":
        login = r.get("login", VENDOR_LOGINS[0])
        login = f"\n  vendor login: {login}" if login != VENDOR_LOGINS[0] else ""
        if not r["valid"]:
            return ("no source identity (no Discover Identity ACK seen)"
                    + (f"\n  charger rating: {r['model']}" if r["model"] else "") + login)
        svids = " ".join(f"0x{s:04X}" for s in r["svids"]) or "none"
        flags = ",".join(k for k in ("epr", "epr_partial", "cuktech", "xiaomi") if r[k]) or "-"
        who = f"vid=0x{r['vid']:04X} ({r['vendor']}) pid=0x{r['pid']:04X}" if _real(r["vid"]) else "vid=none pid=none"
        return (f"source {who} bcd=0x{r['bcd']:04X}"
                f"{' model=' + repr(r['model']) if r['model'] else ''}\n  SVIDs: {svids}  flags: {flags}" + login
                + "".join("\n" + line for line in _usb_lines(r)))
    if name == "cable-r":
        return cable_r.render(r)
    if name == "adc-raw":
        lines = ["raw ADC channels (12 bit):" + ("" if r["ok"] else "  (sweep failed)")]
        lines += [f"  ch{ch:<2} {v:5}  0x{v:03X}" for ch, v in r["channels"].items()]
        lines.append("scan slots: " + "  ".join(f"{k}={v}" for k, v in r["scan"].items()))
        return "\n".join(lines)
    if name == "ripple":
        khz = 1e6 / r["period_ns"] if r["period_ns"] else 0
        text = (f"ripple code {r['code']}: {r['count']} samples, period {r['period_ns']} ns "
                f"({khz:.0f} kS/s), min {r['min']} max {r['max']} mean {r['mean']} "
                f"p-p {r['max'] - r['min']} counts\n{'  '.join(r['text'])}")
        return text + (f"\nwrote {r['png']}" if "png" in r else "")
    if name == "ripple-cal":
        lines = [f"{r['pa1_points']} PA1 and {r['ina_points']} INA readings in {r['seconds']} s, "
                 f"VBUS {r['vbus_mv'][0]}..{r['vbus_mv'][1]} mV"]
        if "ina_swing_mv" in r:
            lines.append(f"swing (5 to 95 %): INA {r['ina_swing_mv']} mV, PA1 {r['pa1_swing_counts']} counts")
        if "counts_per_volt" in r:
            lines.append(f"{r['counts_per_volt']} counts per VBUS volt, spread {r['spread_pct']} % over {r['segments']}")
        if r["calibrated"]:
            lines.append(f"{r['pin_mv_per_volt']} mV at PA1 per VBUS volt, +-{r['error_pct']} %: kGainNum {r['gain_num']}, kGainDen {r['gain_den']}")
        return "\n".join(lines + ["NOT CALIBRATED: " + why for why in r["refused"]])
    if name == "debug" and "header" in r:
        return f"fed sop={r['sop']} header=0x{r['header']:04X} objects={r['objects']}"
    if name == "store" and r.get("action") == "read-log":
        if not r["bytes"]:
            return "no saved log (store save-log writes one)"
        return r["text"].rstrip("\n") + (f"\n({r['bytes']} bytes, also in {r['file']})" if "file" in r else "")
    if name == "store":
        text = (f"store {r['action']} ok: {r['count']} e-marker records in the library"
                f"{', native slot filled' if r['native_slot'] else ''}"
                f"{', foreign data in the library page (kept)' if r['foreign'] else ''}"
                f"{', ' + str(r['native_records']) + ' native library records' if r['native_records'] else ''}; "
                f"saved log {r['log_len']} bytes; flash bank {r['bank']}")
        cut = "; some of the cable's answers did not fit and were left out" if r.get("cut") else ""
        return text + (f"\nsaved e-marker as slot {r['slot']}{cut}" if r["action"] == "save-emarker" else "")
    if name == "flash-dump":
        text = (f"flash dump ok: {r['size']} bytes of {r['range']} read twice, both passes identical, "
                f"saved to {r['file']} (sha256 {r['sha256']})")
        return text + ("\nWARNING: every byte is 0xFF; the native data area is blank" if r["blank"] else "")
    if name == "bootinfo":
        return render_bootinfo(r)
    if name == "memory":
        return render_memory(r)
    if name == "fs":
        return render_fs(r)
    if name == "power":
        return render_power(r)
    if name == "settings":
        return render_settings(r)
    if name == "factory-wipe":
        return (f"factory wipe done: {r['sectors']} sectors erased and verified blank "
                f"({r['verified']} verified; the volume and debug ring 0x080CB000..0x080FF800, the native pages in it "
                "left erased: k2_flasher.py restore-native puts them back), the K2's own backup registers cleared. The K2 now enters DFU "
                "without booting the app again. Flash the next container now: "
                "python3 tools/k2_flasher.py flash FILE.k2 (no --auto-dfu; it is already in DFU).")
    if name == "fault":
        return f"fault ({r['fault']}) requested: watch the USB log for [FAULT]; the K2 then resets."
    if name == "dfu":
        return ("DFU_ENTER accepted: the K2 clears its app marker and resets into the "
                "bootloader. Flash with tools/k2_flasher.py flash FILE (or hold MINUS while "
                "plugging in if it does not show up).")
    if name == "debug" and "mcu_temp" in r:
        if r["mcu_temp"] == "off":
            return "mcu-temp off: the heat warning reads the sensor again"
        return (f"mcu-temp {r['mcu_temp']:g} C fed to the heat warning until off or a reboot; the measured temperature in "
                "state and the log stays the sensor's (watch for [HEAT])")
    if name == "debug" and "vbus_glitch" in r:
        return "vbus glitch armed: the charger test's next VBUS sample reads 0 mV (watch for [TEST] debug vbus glitch)"
    if name == "debug" and "link" in r:
        if r["link"] == "detach":
            return ("link held detached (a rescan releases it); the chip dropped Rd for 1.5 s, so the charger "
                    "sees a real detach (not done inline or with a boot-pinned Rd)")
        return f"link held {r['link']}ed (a rescan releases it)"
    if name == "fc":
        if "vooc" in r:   # vooc-monitor
            return render_vooc(r["vooc"])
        if "svooc" in r:   # svooc-trigger
            return render_svooc(r["svooc"])
        if "svooc_log" in r:
            return render_svooc_log(r["svooc_log"])
        s = r["scan"]
        lines = [f"fc {r['state']} {r['proto']} target {r['target_mv']} mV, VBUS {r['vbus_mv']} mV"
                 + (f" ({r['fail']})" if r["fail"] != "none" else "")]
        if s["running"]:
            lines.append(f"scan running, step {s['step'] + 1}")
        lines += [f"  {x['proto']} {x['outcome']}" + (f" {x['mv']} mV" if x["mv"] and x["outcome"] != "detected" else "")
                  for x in s["results"]]
        return "\n".join(lines)
    if name == "pd-limit":     # PD limiter
        return render_pd_limit(r)
    if name == "pd-stress":    # PD Stress
        return render_pdstress(r)
    if name == "pd-spec":      # PD Spec Check
        return render_pdspec(r)
    if name == "loop-probe":   # Loop probe
        return render_loop_probe(r)
    if name == "battery":      # Battery efficiency recorder
        return render_battery(r)
    if name in ("fuse", "charge-limit", "supply"):   # Power guard
        import k2_guard
        return k2_guard.render(r)
    if name == "ufcs":
        return render_ufcs(r)
    if name == "qrtest":
        if "qrtest_list" in r:
            return r["qrtest_list"].rstrip("\n")
        if "qrtest_show" in r:
            s = r["qrtest_show"]
            return (f"qrtest: showing v{s['version']} at {s['px']} px, quiet {s['quiet']} as one full-screen QR "
                    "(BACK or `qrtest stop` leaves)")
        if "qrtest_stop" in r:
            return "qrtest: test screen popped" if r["qrtest_stop"] else "qrtest: no test screen was showing"
    if name == "debug":
        if "cc_matrix" in r:
            return f"cc-matrix set to {r['cc_matrix']}"
        if "cc_probe" in r:
            return render_cc_probe(r)
        if "eeprom" in r:
            return eeprom_dump.render(r["eeprom"])
        if "vconn" in r:
            return "vconn " + " ".join(f"{k}={v}" for k, v in r["vconn"].items())
        if "epr_info" in r:
            return "epr-info " + " ".join(f"{k}={v}" for k, v in r["epr_info"].items())
        if "lcd" in r:
            return "lcd dma " + " ".join(f"{k}={v}" for k, v in r["lcd"].items())
        if "flash" in r:
            return "flash " + " ".join(f"{k}={v}" for k, v in r["flash"].items())
        if "loop" in r:
            d = dict(r["loop"])
            over = d.pop("stage_over_20ms", None)
            text = "loop " + " ".join(f"{k}={v}" for k, v in d.items())
            if over is not None:
                text += " stage_over_20ms=" + (",".join(f"{k}:{v}" for k, v in over.items()) or "none")
            return text
        n = r["fake_pdos"]
        return f"fake PDOs: {n}" if n else "fake PDOs: off (live source caps)"
    if name == "screenshot":
        return (f"wrote {r['file']} ({r['width']}x{r['height']}), {r['rle_bytes']} bytes "
                f"compressed in {r['ms']} ms")
    if name == "usblink":
        own = ("partner_tbt", "partner_dp", "cable_allows", "detail")
        head = "ok " + " ".join(f"{k}={v}" for k, v in r.items() if k not in own)
        return "\n".join([head, *_usb_lines(r)])
    return "ok " + " ".join(f"{k}={v}" for k, v in r.items())


COMMANDS = {"ping": cmd_ping, "info": cmd_info, "press": cmd_press, "state": cmd_state, "pdos": cmd_pdos,
            "emarker": cmd_emarker, "identity": cmd_identity, "match": cmd_match, "usblink": cmd_usblink, "memory": cmd_memory, "power": cmd_power, "settings": cmd_settings,
            "sink": cmd_sink, "action": cmd_action, "page": cmd_page,
            "reboot": cmd_reboot, "dfu": cmd_dfu, "factory-wipe": cmd_factory_wipe, "flash-dump": cmd_flash_dump, "bootinfo": cmd_bootinfo, "fault": cmd_fault, "log": cmd_log, "watch": cmd_watch, "events": cmd_events,
            "screenshot": cmd_screenshot, "debug": cmd_debug,
            "adc-raw": cmd_adc_raw, "ripple": cmd_ripple, "ripple-cal": cmd_ripple_cal, "fc": cmd_fc,
            "pd": cmd_pd, "identify-device": cmd_identify_device, "pd-reread": cmd_pd_reread, "source-info": cmd_source_info, "apple-read": cmd_apple_read,
            "stop": cmd_stop, "lease": cmd_lease, "store": cmd_store, "blackbox": cmd_blackbox, "transcap": cmd_transcap,
            "diagnose": cmd_diagnose, "cable-r": cmd_cable_r, "ufcs": cmd_ufcs, "pd-stress": cmd_pd_stress, "pd-limit": cmd_pd_limit, "pd-spec": cmd_pd_spec, "loop-probe": cmd_loop_probe, "battery": cmd_battery, "lab": cmd_lab, "charger-legacy-tune": cmd_charger_legacy_tune, "qrtest": cmd_qrtest, "charger-test": cmd_charger_test, "charger-units": cmd_charger_units,
            "charger-cable": cmd_charger_cable, "charger-sweep": cmd_charger_sweep, "charger-avs-sweep": cmd_charger_avs_sweep, "charger-scp-sweep": cmd_charger_scp_sweep, "charger-level": cmd_charger_level, "charger-sweep-depth": cmd_charger_sweep_depth, "charger-svooc-cap": cmd_charger_svooc_cap, "cards": cmd_cards,
            "mi-cable-auth": cmd_mi_cable_auth, "mi-sink-key": cmd_mi_sink_key,
            "twin": cmd_twin, "fs": cmd_fs, "fuse": cmd_fuse, "charge-limit": cmd_charge_limit, "supply": cmd_supply}


def _add_lease_args(parser):
    """--lease / --hold on a command that can leave the output above 5 V under host control (see the lease notes)."""
    parser.add_argument("--lease", type=_lease_secs, default=None, metavar="SECONDS",
                        help=f"dead-man lease length for this command, 0..{LEASE_MAX_S} (0 or omitted = the firmware default, 30 s). "
                             "If the K2 hears nothing from this host for that long, or the USB link drops, it runs `stop` itself. "
                             "On the wire: a separate lease-set request [1, SECONDS u16] sent just before the command")
    parser.add_argument("--hold", action="store_true",
                        help="after the command keep sending a request every few seconds to hold the lease, until Ctrl-C, then send `stop`")


@functools.lru_cache(maxsize=1)   # 0.1 s to build; the relay, the shell and the tests ask for it per command
def build_parser():
    p = argparse.ArgumentParser(description="Open-K2 remote control over USB HID")
    p.add_argument("--json", action="store_true", help="machine readable output")
    p.add_argument("--path", help="hidraw path (default: auto-detect)")
    k2_select.add_argument(p)
    p.add_argument("--timeout", type=float, default=1.0, help="response timeout in seconds")
    sub = p.add_subparsers(dest="command", required=True)
    sub.add_parser("ping", help="firmware version, hardware revision, git hash, uptime")
    sub.add_parser("info", help="firmware and hardware information, settings EEPROM calibration status and trims")
    sp = sub.add_parser("press", help="inject a button press (a logical key: plus = next/down, minus = previous/up, whatever the rotation)")
    sp.add_argument("button", choices=sorted(BUTTONS))
    g = sp.add_mutually_exclusive_group()
    g.add_argument("--long", action="store_true", help=f"hold {LONG_PRESS_MS} ms")
    g.add_argument("--ms", type=int, help="hold time in ms (30..10000); to reset the K2 use `reboot`")
    sp.add_argument("--no-wait", action="store_true", help="plus / minus in the ring: return with the overlay up (default: wait until its page is open)")
    sub.add_parser("state", help="page, power readings, PD summary")
    st = sub.add_parser("charger-test", help="Scan protocols (the charger test): RAM suite results, the screens as data, and the device's own START / stop")
    sts = st.add_subparsers(dest="test_cmd", required=True)
    sts.add_parser("status", help="read run/state metadata only")
    strc = sts.add_parser("results", help="retrieve a consistent bounded result table")
    strc.add_argument("--out", help="write the complete evidence JSON to this host file")
    sts.add_parser("view", help="what the charger-test screens show: stage, cursor, confirmation, wait / run clocks, preview, footer words")
    sms = sts.add_parser("summary", help="compact per-protocol summary of the RAM results")
    sms.add_argument("--out", help="also write the complete evidence JSON to this host file")
    sst = sts.add_parser("start", help="START a run the way the device does (preflight, Ra guard, identity, Rd, wait; nothing is "
                         "bypassed): the K2 negotiates every level the charger offers. Returns once the run started or was refused")
    sst.add_argument("--units", help="comma list of the units to run, in order (" + ", ".join(TEST_UNITS) +
                     "); sent with charger-units first; default: the device's default order")
    sst.add_argument("--cable", help="cable identity (charger-cable): off | builtin | builtin:<id|name> | saved:<id>; "
                     "default: the identity the device holds")
    sst.add_argument("--keep-selection", action="store_true",
                     help="keep the device's draft algorithm selection (default: the 'All tests' preset, as ct_start.py)")
    sts.add_parser("cancel", help="the device's own stop (BACK): stops a run, cancels the wait or the confirmation")
    cu = sub.add_parser("charger-units", help="set the test units (and their order) of the NEXT charger run; reset by every START")
    cu.add_argument("units", help="comma list, e.g. qc2,qc3,pd (names: " + ", ".join(TEST_UNITS) + "); 'default' = the default order")
    cc = sub.add_parser("charger-cable", help="cable identity the charger-test START dialog opens on (no argument: read it back)")
    cc.add_argument("cable", nargs="?", help="off | builtin | builtin:<id 1, 2, 4, 8..11 | epr-50v | xiaomi-6a | oneplus | "
                    "lenovo-135w | lenovo-140w | lenovo-150w | lenovo-170w> | saved:<library id>; Ra mode + spoof for the run unless off")
    cl = sub.add_parser("charger-level", help="level of the NEXT charger run: light = nothing above 5 V (what is advertised), "
                        "medium = the default run, deep = medium + the QC3, UFCS and SCP deep sweeps")
    cl.add_argument("level", choices=TEST_LEVELS)
    csd = sub.add_parser("charger-sweep-depth", help="sweep step (deep-sweep step) of the NEXT charger run, in mV: 100 (default), 200, "
                         "20 (SCP; UFCS 100); QC3 always steps 200 mV; no argument reads it")
    csd.add_argument("depth", nargs="?", choices=SWEEP_DEPTHS_OFFERED)
    lt = sub.add_parser("charger-legacy-tune", help="Legacy timing knobs of the charger test, RAM only (the constants again at boot): no argument "
                        "lists them, a knob reads it, a knob and a value in ms sets it (quiet_ms 0: start the first handshake at once)")
    lt.add_argument("knob", nargs="?", choices=LEGACY_KNOBS)
    lt.add_argument("value", nargs="?", type=int)
    mc = sub.add_parser("mi-cable-auth", help="Xiaomi cable-side auth, answered only while the built-in Xiaomi 6A (id 2) is armed "
                        "(on by default at boot: 'on 7 0 0 1 0'; a set holds until the next set or a reboot, so 'off' silences "
                        "the automatic answer): no argument reads the config; "
                        "'on|off <key 0..9> <trailing hex> <half 0|1> <reply 0|1> <payload 0|1>' sets it (answer to an SOP' "
                        "0x27170104 challenge: payload 0 = HMAC-SHA256(secret[key], challenge || trailing), digest half "
                        "0 = [0..15], 1 = [16..31]; payload 1 = raw seed[key]; reply 0 = cmd 0x27170105, reply 1 = mirrored 0x27170204)")
    mc.add_argument("set", nargs="*", default=None, metavar="ARG",
                    help="on|off KEY TRAILING HEX HALF REPLY PAYLOAD, e.g. 'on 7 0 0 1 0'; omitted = read back")
    msk = sub.add_parser("mi-sink-key", help="Xiaomi phone-side sink key (SVID 0x2717, 0..9; no argument reads back)")
    msk.add_argument("key", nargs="?", type=int, default=None, help="key index 0..9 (persists across detach/resets)")
    for name, what in (("charger-sweep", "PPS"), ("charger-avs-sweep", "AVS")):
        cs = sub.add_parser(name, help=f"retired {what} deep sweep switch: firmware since 2026-12-19 refuses on "
                            f"(PD Spec runs the {what} sweep); older firmware: on or off for the NEXT charger run")
        cs.add_argument("state", choices=["on", "off"])
    cs = sub.add_parser("charger-scp-sweep", help="turn the SCP deep sweep of the NEXT charger run on or off (the adapter's listed "
                        "range from 4.5 V, the sweep depth's step, no load; Deep only: Deep turns it on, on below Deep is refused)")
    cs.add_argument("state", choices=["on", "off"])
    sv = sub.add_parser("charger-svooc-cap", help="SuperVOOC ceiling stage of the NEXT charger run (no argument: read the mode and "
                        "the latest result). on = needs the guards to pass; usb-a is accepted and runs as on (the charger test "
                        "waives nothing; the Review START hint asks for an empty other port). "
                        "The ceiling is read from the 0x86 protocol words, never tested by load")
    sv.add_argument("mode", nargs="?", choices=SVOOC_CAP_MODES)
    sub.add_parser("pdos", help="decoded source capabilities")
    se = sub.add_parser("emarker", help="cable e-marker data; list/save/delete/rename/spoof manage saved cables")
    es = se.add_subparsers(dest="em_cmd")
    es.add_parser("list", help="saved cables")
    es.add_parser("save", help="save the cable now inline")
    ex = es.add_parser("export", help="print a saved cable as its k2-emarker JSON document, with what its full read answered")
    ex.add_argument("id", type=int)
    ed = es.add_parser("delete", help="delete a saved cable")
    ed.add_argument("id", type=int)
    ed.add_argument("--confirm", action="store_true")
    er = es.add_parser("rename", help="rename a saved cable")
    er.add_argument("id", type=int)
    er.add_argument("name")
    ep = es.add_parser("spoof", help="arm a saved cable as e-marker, or off / status")
    ep.add_argument("target", help="saved-cable id, a built-in (builtin:0..4 or 8..11, or generic, epr-50v, xiaomi-6a, oneplus, "
                    "lenovo-135w, lenovo-140w, lenovo-150w, lenovo-170w; "
                    "older names generic-epr = epr-50v, cuktech-6a = cuktech-240w = xiaomi-6a, oneplus-mag = oneplus, id 3 = id 4), off or status")
    el = es.add_parser("learn", help="power the cable in the BOTTOM port (no charger) and record what it answers: Discover "
                       "Identity / SVIDs / Modes plus the seeds; --save stores the clone with those replies")
    el.add_argument("--seed", action=_SeedAction, const="plain", dest="seed", default=[], metavar="SVID:CMD[:VDO...]",
                    help="also send this structured request (SVID and up to 6 VDOs hex, CMD 0..31), e.g. 22D9:31 for the OPPO "
                    "vendor command; repeatable, at most 4 per run")
    el.add_argument("--seed-raw", action=_SeedAction, const="raw", dest="seed", metavar="HEADER[:VDO...]",
                    help="also send this request with the exact 32-bit VDM header word and up to 6 VDOs (hex), e.g. "
                    "22D9A11F:0:0:0E4AD139:2F2DF86F:50111FA6:70F446DC for the OnePlus brick's cable command; mixes with "
                    "--seed in the order typed; one request frame holds 57 option bytes, so a full 6-VDO raw seed goes alone")
    el.add_argument("--sweep", action="store_true", help="also try vendor commands 16..31 on the cable's SVIDs and the seeds' SVIDs")
    el.add_argument("--confirm", action="store_true", help="allow the scan while a sink is attached inline (may interrupt charging)")
    el.add_argument("--save", action="store_true", help="save the learned clone into the cable library")
    es.add_parser("learned", help="the last learn run's summary and transcript (no run)")
    es.add_parser("unmatched", help="the SOP'/SOP'' requests the armed fake cable received and nothing answered")
    epb = es.add_parser("probe", help="silent-cable-chip probe, raw samples only: a cable ALONE in the BOTTOM port (no charger, "
                        "VBUS dark): idle levels and each CC line under the K2's own VCONN at 2 / 10 / 100 ms; the K2 refuses "
                        "(and says why) if anything but a bare cable is there")
    epb.add_argument("--vconn-pc", type=int, choices=range(0, 8), default=None, metavar="0..7",
                     help="PC13/14/15 levels during the VCONN phases (bit1 PC14, bit2 PC15; bit0 is refused); default 0, "
                     "the condition of the reference numbers; 6 closes both analog switches")
    sw = sub.add_parser("twin", help="device twins: what a charger would give a learned device, and a live proof of it")
    sws = sw.add_subparsers(dest="twin_cmd", required=True)
    sws.add_parser("list", help="saved twins")
    sx = sws.add_parser("show", help="one twin: sink PDOs, sniffed Request, USB data")
    sx.add_argument("id", type=int)
    sx = sws.add_parser("predict", help="what this charger would give each twin (no transmission)")
    sx.add_argument("ids", nargs="*", type=int, help="twin ids (default: all)")
    sx = sws.add_parser("run", help="live proof: negotiate with the charger AS each twin (needs `pd attach` first)")
    sx.add_argument("ids", nargs="*", type=int, help="twin ids (default: all)")
    sx.add_argument("--confirm", action="store_true", help="required: the contract changes while the proof runs")
    sx.add_argument("--wait", type=float, default=TW_RUN_WAIT_S, help=f"seconds to wait for the run (default {TW_RUN_WAIT_S})")
    _add_lease_args(sx)
    sws.add_parser("status", help="state of the live proof")
    sx = sws.add_parser("result", help="the live verdict held for one twin")
    sx.add_argument("id", type=int)
    sws.add_parser("cancel", help="stop a running live proof")
    sx = sws.add_parser("learn", help="make a twin from the last Identify (device alone), a sniffed Request (inline), or by "
                                      "interrogating the device inline (`inline --confirm`: two Hard Resets, VBUS drops)")
    sx.add_argument("source", choices=["identify", "sniff", "inline"])
    sx.add_argument("--name", help="1..24 characters")
    sx.add_argument("--dry", action="store_true", help="show what would be learned, save nothing")
    sx.add_argument("--confirm", action="store_true", help="inline: required, the K2 hard-resets the link before and after asking")
    sx.add_argument("--wait", type=float, default=TW_IQ_WAIT_S, help=f"inline: seconds to follow the run (default {TW_IQ_WAIT_S})")
    sx.add_argument("--spoof", metavar="TARGET", help="inline: show the charger this cable identity during the run only "
                    "(saved-cable id or builtin:<id|name>, as `emarker spoof` takes it); disarmed when the run ends")
    sx = sws.add_parser("import", help="save a made-up twin: a record hex, a hex file, or a JSON file (`twin export`, "
                                       "tools/twin_make.py -o); the K2 checks it like a learned one")
    sx.add_argument("source", help="record hex, or a file")
    sx.add_argument("--name", help="1..24 characters: the name to save it under (default: the record's)")
    sx.add_argument("--slot", type=int, choices=range(1, 13), metavar="N", help="replace twin N instead of taking a new number (needs --confirm)")
    sx.add_argument("--from", dest="pick", type=int, metavar="SEQ", help="a JSON file with several twins: the one with this number")
    sx.add_argument("--confirm", action="store_true", help="with --slot: the replace is wanted")
    sx = sws.add_parser("rename", help="rename a twin")
    sx.add_argument("id", type=int)
    sx.add_argument("name")
    sx = sws.add_parser("delete", help="delete a twin")
    sx.add_argument("id", type=int)
    sx.add_argument("--confirm", action="store_true")
    sx = sws.add_parser("usb", help="a twin's USB data lines (declared / observed)")
    sx.add_argument("id", type=int)
    sx.add_argument("which", nargs="?", choices=list(twin_proto.USB_WHICH))
    sx = sws.add_parser("export", help="all twins as a JSON array (raw record hex plus USB text)")
    sx.add_argument("--out", required=True)
    sc = sub.add_parser("cards", help="charger report cards: list / show / export / rename / delete")
    scs = sc.add_subparsers(dest="cards_cmd", required=True)
    scs.add_parser("list", help="saved cards, newest first")
    sh = scs.add_parser("show", help="one card in the run-summary format")
    sh.add_argument("id", type=int)
    sx = scs.add_parser("export", help="all cards as a JSON array")
    sx.add_argument("--out", required=True)
    sn = scs.add_parser("rename", help="name a card (the only way to name one)")
    sn.add_argument("id", type=int)
    sn.add_argument("name")
    sd = scs.add_parser("delete", help="delete one card (one PDO list of a charger; the charger goes with its last list)")
    sd.add_argument("id", type=int)
    sd.add_argument("--confirm", action="store_true")
    sm = scs.add_parser("merge", help="merge card src into card dst (one charger saved twice); src goes once dst holds its data")
    sm.add_argument("src", type=int)
    sm.add_argument("dst", type=int)
    sm.add_argument("--confirm", action="store_true")
    si = scs.add_parser("set-id", help="fill the charger VID/PID of a card saved without one")
    si.add_argument("id", type=int)
    si.add_argument("--vid", required=True)
    si.add_argument("--pid", required=True)
    sst = scs.add_parser("steps", help="per-step results of a card")
    sst.add_argument("id", type=int)
    sdp = scs.add_parser("deep", help="a card's Deep block: sweep error graphs, PD spec cells, Xiaomi section (op 7)")
    sdp.add_argument("id", type=int)
    sub.add_parser("identity", help="source identity: VID/PID, SVIDs, Apple model")
    sub.add_parser("usblink", help="USB / Thunderbolt link seen in sniffed PD traffic (passive, see k2/pd/usb_link.hpp)")
    sub.add_parser("memory", help="stack headroom (now / low-water), interrupt stack, static RAM, files and flash image use; read-only, cached 1 Hz figures (--json for tools)")
    sp = sub.add_parser("power", help="idle power: with no option read the state (never wakes the screen); options set the levers, the reply is the state after")
    sp.add_argument("--brightness", type=int, choices=range(0, 101), metavar="PCT", help="active backlight level, 0..100 %% (saved as 10..100; below 10 lasts until reboot)")
    sp.add_argument("--dim-brightness", type=int, choices=range(0, 101), metavar="PCT", help="dim backlight level, 0..100 %% (saved as 10..100; below 10 lasts until reboot)")
    sp.add_argument("--dim-after", type=int, choices=range(0, 65536), metavar="S", help="seconds idle before Dim, 0 = never (saved)")
    sp.add_argument("--off-after", type=int, choices=range(0, 65536), metavar="S", help="seconds idle before Off, 0 = never (saved)")
    sp.add_argument("--force", choices=POWER_FORCES, help="hold a state for measuring (RAM only); auto = the timers decide")
    sp.add_argument("--hclk", choices=("auto", "1", "2", "4", "8"), help="hold the AHB divider (240 MHz / n, RAM only); a fast-charge run still gets 240 MHz. WARNING: at 4 (60 MHz) and 8 the K2 misses the first Request of an attach and the source sends a Hard Reset; lab use only")
    sp.add_argument("--wake-on-remote", choices=("on", "off"), help="whether a state-changing remote command counts as activity (RAM only)")
    sst = sub.add_parser("settings", help="the K2 Settings rows: read all (no subcommand), get KEY, or set KEY VALUE (saved as the K2 page saves it)")
    sst_sub = sst.add_subparsers(dest="settings_cmd")
    sg = sst_sub.add_parser("get", help="one row")
    sg.add_argument("key", choices=[s["key"] for s in SETTINGS])
    ss = sst_sub.add_parser("set", help="write one row; the value is a number or the row's word (on, Deep, 20mV, HID+WebUSB, ...)")
    ss.add_argument("key", choices=[s["key"] for s in SETTINGS])
    ss.add_argument("value")
    ss.add_argument("--confirm", action="store_true", help="needed for a USB Link mode without the function this session uses (HID or WebUSB)")
    sub.add_parser("match", help="wants vs offers: the request against the charger caps (passive)")
    sub.add_parser("sink", help="Connection page Sink tab, field for field (read-only; Identify status only, never starts a run)")
    sa = sub.add_parser("action", help="run a page action (fc-scan raises VBUS above 5 V and needs --confirm)")
    sa.add_argument("name", choices=sorted(ACTIONS))
    sa.add_argument("--confirm", action="store_true",
                    help="required for " + ", ".join(ACTIONS_NEED_CONFIRM) + " (the QC scan raises the output above 5 V and drives D+/D-); "
                         "refused with need-confirm without it. twin-save takes it to reset the link and ask the device "
                         "when no record of it is held")
    _add_lease_args(sa)   # only fc-scan arms the lease
    spd = sub.add_parser("pd", help="active PD: request a contract, reset, release, status")
    spds = spd.add_subparsers(dest="pd_cmd", required=True)
    sq = spds.add_parser("request", help="request PDO n (above 5 V needs --confirm; refused inline unless --over-load)")
    sq.add_argument("pos", type=int, choices=range(0, 12), metavar="N", help="1-based PDO position (0 = read the EPR list)")
    sq.add_argument("--mv", type=int, default=0, help="PPS / AVS voltage in mV")
    sq.add_argument("--ma", type=int, default=0, help="current in mA")
    sq.add_argument("--confirm", action="store_true", help="allow a voltage above 5 V")
    sq.add_argument("--over-load", action="store_true",
                    help="lab only: let the K2 request while a far sink is attached, but only when that sink sent no PD "
                         "message this attach (a passive load: Rd only, no Request, no Get_Source_Cap); refused otherwise. "
                         "Above 5 V it needs --confirm too (both flags). "
                         "Never reachable from the UI or the charger test")
    _add_lease_args(sq)
    sr = spds.add_parser("reset", help="PD hard reset (the supply returns at 5 V; refused while a live sink is attached)")
    sr.add_argument("--confirm", action="store_true", help="with --inline: confirm the lab-only Hard Reset while inline")
    sr.add_argument("--inline", action="store_true",
                    help="lab only: send one Hard Reset even while a live sink is attached inline (needs --confirm); "
                         "refused while a protocol scan runs and logged as a lab op on the K2. Never reachable from the "
                         "UI, the shell or the charger test")
    sh = spds.add_parser("handback", help="lab: arm the automatic hand-back early - wait for /rd.rec to be gone, "
                                          "drop the Rd, send ONE Hard Reset; only when the K2 owns a contract while "
                                          "inline and the far sink sent no Request this attach; refused during a "
                                          "charger test. Never reachable from the UI, the shell or the charger test")
    sh.add_argument("--confirm", action="store_true", help="confirm the lab op (required)")
    si = spds.add_parser("interrogate", help="ask the device inline as its source: Hard Reset (unless a fresh contract was "
                                             "sniffed), Discover Identity, Get_Sink_Cap, Get_Sink_Cap_Extended, Get_Revision, "
                                             "SVIDs, Modes, Hard Reset back; prints what it asked and what came back. Saves "
                                             "nothing unless --save (then it is `twin learn inline`)")
    si.add_argument("--inline", action="store_true", help="required: the device sits inline behind the K2 on its own charger")
    si.add_argument("--confirm", action="store_true", help="required: two Hard Resets, VBUS drops to 0 V and comes back")
    si.add_argument("--save", action="store_true", help="learn a twin from the answers and save it")
    si.add_argument("--name", help="twin name with --save, 1..24 characters")
    si.add_argument("--wait", type=float, default=TW_IQ_WAIT_S, help=f"seconds to follow the run (default {TW_IQ_WAIT_S})")
    si.add_argument("--spoof", metavar="TARGET", help="show the charger this cable identity during the run only "
                    "(saved-cable id or builtin:<id|name>, as `emarker spoof` takes it)")
    spds.add_parser("release", help="back to 5 V (Request PDO 1)")
    sa = spds.add_parser("attach", help="attach as PD sink and request the target voltage (default 5000 mV; above 5 V needs "
                                         "--confirm; a level no offer has is refused, 5 V held, exit 5; refused inline and during a protocol scan, with no Rd and nothing sent)")
    sa.add_argument("mv", type=int, nargs="?", default=5000, help="target voltage in mV (default 5000)")
    sa.add_argument("ma", type=int, nargs="?", default=0, help="target current in mA (default 0 = PDO max)")
    sa.add_argument("--confirm", action="store_true", help="allow a voltage above 5 V (the same flag as `pd request`)")
    sa.add_argument("--cable", metavar="NAME", help="the cable the port shows the charger: none, epr-50v, xiaomi-6a, oneplus, "
                                                    "lenovo-135w, lenovo-140w, lenovo-150w, lenovo-170w, generic (or the built-in id), or saved:N (a saved cable); "
                                                    "kept over `pd detach` / `pd attach`, cleared by "
                                                    "`none`, `stop`, a reboot and a port left without a charger for 30 s; the charger "
                                                    "has to be straight in the top plug")
    _add_lease_args(sa)
    so = spds.add_parser("oppo-probe", help="lab only: the OnePlus brick handshake (SVID 0x22D9) as a phone runs it - DR_Swap to "
                                            "host, AUTH with 4 random words (the reply is recorded, never checked), POWER, EXAPDO, "
                                            "DR_Swap back, Get_Source_Cap - and the caps before / after. Needs a contract at 5 V "
                                            "(attached at 5 V first when there is none, unless --no-attach); refused inline, during "
                                            "a charger test, PD Stress, PD Spec or a twin run")
    so.add_argument("--skip-swap", action="store_true", help="stay UFP: no DR_Swap either way (the VDMs go out as device)")
    so.add_argument("--steps", type=_oppo_steps, default=None,
                    help="what to send: a mask (1 auth, 2 power, 4 exapdo, 8 caps; default 15) or names, e.g. power,exapdo")
    so.add_argument("--auth-words", nargs=4, type=_oppo_hex_word, metavar="HEX", help="the 4 AUTH challenge words (default random)")
    so.add_argument("--repeat", type=int, default=1, help="runs in a row, each with fresh challenge words (default 1)")
    so.add_argument("--no-attach", action="store_true", help="refuse instead of attaching at 5 V when there is no contract")
    so.add_argument("--wait", type=float, default=OPPO_POLL_S, help=f"seconds to follow each run (default {OPPO_POLL_S:g})")
    sp = spds.add_parser("oppo-power", help="lab only: request a point the source advertises NOW (fixed PDO at its voltage, "
                                            "PPS / AVS inside its range, current up to what the slot offers); nothing else is "
                                            "asked. Above 5 V needs --confirm. Same refusals as oppo-probe. No load on the output")
    sp.add_argument("mv", type=int, help="voltage in mV")
    sp.add_argument("ma", type=int, nargs="?", default=0, help="current in mA (default 0 = what the slot offers)")
    sp.add_argument("--confirm", action="store_true", help="allow a voltage above 5 V")
    _add_lease_args(sp)
    spds.add_parser("detach", help="take the Rd and Ra off the charger, as a pulled cable looks, and stay off until `pd attach` (or "
                                   "a run on the K2, or a reboot). From any contract, nothing is sent. Refused inline, during a run or "
                                   "scan (the K2's own read after an attach is aborted instead), on a K2 powered from that port or with a "
                                   "pinned Rd (--json: result, reason); exit 5 then, and "
                                   "on a firmware without it (result not-supported)")
    spds.add_parser("status", help="trigger engine state")
    si = sub.add_parser("identify-device", help="ask the attached device for its identity (idle CC only)")
    si.add_argument("--confirm", action="store_true",
                    help="no effect (kept so old scripts still parse): inline, with a live sink attached, the K2 refuses "
                         "Identify outright and the Sink tab shows the sniffed identity")
    si.add_argument("--wait", type=float, default=ID_POLL_S, help="seconds to wait for the sequence")
    sub.add_parser("stop", help="undo everything a host left holding the output, in one call and with no confirm: cancel a charger "
                                "test, stop a fast-charge trigger (measured 5 V release), release the PD contract to 5 V, disarm a "
                                "spoof. Prints what was active and VBUS (the same path as the shell `stop` line)")
    sl = sub.add_parser("lease", help="host dead-man lease: read it (no argument) or set its length in seconds (0 = default 30 s, max "
                                       f"{LEASE_MAX_S}). Armed by pd request / attach above 5 V, fc trigger above 5 V and fc scan; "
                                       "any request refreshes it; on expiry or a USB unplug the K2 runs `stop` itself. --json: "
                                       "{armed, left_s, length_s, ended}")
    sl.add_argument("seconds", type=_lease_secs, nargs="?", default=None, help="set the length (0 = default); omit to read")
    sa = sub.add_parser("apple-read", help="lab-only: read an Apple charger's register file (SVID 0x05AC). Arms the readout "
                                           "(our SVIDs ACK adds 0x05AC), re-requests the CURRENT contract and reads the result. "
                                           "Refused inline, without a contract, to a source that is not our partner, or while a run owns the link")
    sa.add_argument("--wait", type=float, default=APPLE_POLL_S, help="seconds to wait for the readout run")
    si = sub.add_parser("source-info", help="what a PD 3 charger answered on this attach: Source_Info (power, DPS), Status, battery, country codes, "
                                            "Alerts; answered, refused, silent and not asked are told apart")
    si.add_argument("--read", action="store_true", help="ask every question anew first, behind a pd-reread run (makes a 5 V contract when there is none)")
    si.add_argument("--wait", type=float, default=REREAD_POLL_S, help="seconds to wait for that run")
    sr = sub.add_parser("pd-reread", help="source-cap re-read in PD mode: Get_Source_Cap_Extended, Discover Identity, SVIDs, Get_Source_Cap (see k2/pd/pd_reread.hpp)")
    sr.add_argument("--mask", type=_reread_mask, default=None, help="steps: 1 caps-ext, 2 identity, 4 svids, 8 get-cap, 16 second get-cap (default 15)")
    sr.add_argument("--wait", type=float, default=REREAD_POLL_S, help="seconds to wait for the run, attach phase included")
    sr.add_argument("--abort", action="store_true", help="stop a run and release the lab attach, whoever made it: the re-read's own, `pd attach` / "
                    "`pd request` (back to 5 V first), a finished re-read's Rd. Refused (busy, nothing changed) while a "
                    "protocol scan, PD Stress or twin run owns the link or a far sink is inline")
    sr.add_argument("--line", type=int, choices=(0, 1, 2), default=None,
                    help="debug: the attach scan may take only this CC line (Rd then goes on that line alone); with another "
                         "line already taken and no contract the run forgets it first. Stays set for later attaches (a charger "
                         "test START too) until --line 0 (then the run goes on normally), --abort or a reboot")
    sr.add_argument("--ra", choices=("on", "off"), default=None,
                    help="Ra mode: PC13 high puts an Ra on CC1 before Rd goes on CC2 alone, so a source sees a sink plus a "
                         "powered cable and may probe the cable (SOP' Discover Identity, answered by an armed e-marker spoof). "
                         "Held until detach, --abort, --ra off or a reboot; refused inline with a sink, with a contract or "
                         "while another run is active. Stays on for a charger test START too")
    sr.add_argument("--no-run", action="store_true", help="with --ra on, --pin or --line: only set the mode, start no run")
    sr.add_argument("--status", action="store_true", help="read only: the last run's outcome and whether the Ra mode is on (ra)")
    sr.add_argument("--pin", type=int, choices=(0, 1, 2), default=None,
                    help="lab: pin the Rd on CC1 or CC2 (0 = release) the way a key-mode boot does, mark included, so a HID-powered "
                         "K2 acts like a charger-powered one and a warm reset (reboot) inherits the pin; refused inline. Use with --no-run")
    sr.add_argument("--rd-glitch", type=int, metavar="MS", default=None,
                    help="lab: drop the Rd for MS ms (10 ms steps, Ra kept) so the source sees a detach and a fresh attach; "
                         "VBUS min and the time below 4 V go to the K2 log ([RMT] rd glitch)")
    sr.add_argument("--relook", action="store_true",
                    help="lab: send the unit boundary's Soft_Reset (the source re-announces its caps, the Rd stays); nothing else runs")
    sr.add_argument("--sink-cap-ext", choices=SINK_CAP_EXT_MODES, default=None,
                    help="before the run, set how the sink answers Get_Sink_Cap_Extended: skedb (the firmware default, "
                         "Sink_Capabilities_Extended: AVS + PPS capable), not-supported or silent; RAM only, reboot = skedb")
    sg = sub.add_parser("page", help="switch page: home detail chargertest lines tools settings (or 0..5), connection [source cable sink], diag, "
                     "cables (the Cable library); old names pd/emarker/identify open Connection's tab; closes any open submenu")
    sg.add_argument("page", type=_page_arg, metavar="PAGE")
    sf = sub.add_parser("fc", help="active fast-charge trigger (puts up to 20 V on the output)")
    sfs = sf.add_subparsers(dest="fc_cmd", required=True)
    sfs.add_parser("status", help="trigger state, VBUS and the last scan results")
    sfs.add_parser("reset", help="back to 5 V, then passive idle")
    sfc = sfs.add_parser("scan", help="auto-detect the charger (steps up to 9 V)")
    sfc.add_argument("--confirm", action="store_true", help="required: the scan raises VBUS")
    sfc.add_argument("--allow-inline", action="store_true", help="override the PD-contract / load guard (with --confirm)")
    _add_lease_args(sfc)
    sft =sfs.add_parser("trigger", help="request one protocol at one voltage")
    sft.add_argument("proto", choices=FC_PROTOS)
    sft.add_argument("--volts", type=float, required=True)
    sft.add_argument("--confirm", action="store_true", help="required above 5 V, and with --allow-inline at any voltage")
    sft.add_argument("--allow-inline", action="store_true",
                     help="override the PD-contract / load guard (needs --confirm at any voltage)")
    _add_lease_args(sft)
    sfv = sfs.add_parser("vooc", help="inline VOOC monitor readout (passive, never drives; raw words)")   # vooc-monitor
    sfvs = sfv.add_mutually_exclusive_group()
    sfvs.add_argument("--on", action="store_true", help="enable the monitor (RAM only, on by default)")
    sfvs.add_argument("--off", action="store_true", help="disable it; the lines go back to the passive idle")
    # svooc-trigger
    sfsv = sfs.add_parser("svooc-trigger", help="guarded NO-LOAD SuperVOOC trigger: answers a SUPERVOOC adapter on D- "
                          "with the captured phone words, aborts above 12 V or 50 mA; refuses any PD contract but the K2's own "
                          "5 V one and aborts if it changes or is lost; polls until it ends, Ctrl-C stops")
    sfsv.add_argument("--confirm", action="store_true", help="required: the adapter may raise VBUS (up to the 12 V guard)")
    sfsv.add_argument("--cap", type=_svooc_cap, default=0, metavar="SECONDS",
                      help=f"run-time cap 1..{SVOOC_CAP_MAX_S} s (0 or omitted = {SVOOC_CAP_MAX_S} s)")
    sfsv.add_argument("--usb-a", dest="usb_a", action="store_true",
                      help="operator waiver for a legacy A port: skips ONLY the far-sink refusal (start and in-run abort), "
                      "for an A-to-C cable into the K2's bottom port; refused if any PD contract exists. Every other guard "
                      "stays (|I| 50 mA, VBUS 4.5-5.5 V at start, 12 V ceiling, off-script, host loss, cap). The report says "
                      "'far-sink check waived (USB-A)'")
    sfprof = sfsv.add_mutually_exclusive_group()
    sfprof.add_argument("--phone", action="store_true",
                        help="answer like a OnePlus 15 phone (the captured ramp, the escape 0x07F at the phone's poll counts, a "
                        "moving 0x82 word); the 0x86 asks and the ceiling are reported. Nothing is drawn")
    sfprof.add_argument("--probe", action="store_true",
                        help="ceiling probe: after each escape ask a higher 0x86 (0x00F, 0x028, 0x03F, 0x06D = 1.5, 4.0, 6.3, "
                        "10.9 A) and report the highest one the charger kept the session going under. Nothing is drawn")
    sfsv.add_argument("--i86-first", dest="i86_first", type=_svooc_ranged(SVOOC_I86_MIN, SVOOC_I86_MAX, "0x86 answer"),
                      default=None, metavar="N", help="the answer to the 0x86 poll after the handshake (a count of about "
                      f"100 mA), {SVOOC_I86_MIN}..0x{SVOOC_I86_MAX:X}; default 0x{SVOOC_I86_DEFAULT:03X}")
    sfsv.add_argument("--i86", dest="i86", type=_svooc_ranged(SVOOC_I86_MIN, SVOOC_I86_MAX, "0x86 answer"), default=None,
                      metavar="N", help="the answer to the 0x86 the charger sends after the escape (needs --i86-at); "
                      f"{SVOOC_I86_MIN}..0x{SVOOC_I86_MAX:X}; default 0x{SVOOC_I86_DEFAULT:03X}")
    sfsv.add_argument("--r82", dest="r82", type=_svooc_ranged(0, SVOOC_R82_MAX, "0x82 answer"), default=None, metavar="N",
                      help=f"constant answer to every 0x82 poll, 0..0x{SVOOC_R82_MAX:X} (default 0x{SVOOC_R82_DEFAULT:03X}); "
                      "VBUS settles near 20.35 mV * N + 6.9 V at 3.6 A")
    sfsv.add_argument("--vtarget", dest="vtarget", type=_svooc_ranged(0, SVOOC_VTARGET_MAX_MV, "VBUS target"), default=None,
                      metavar="MV", help="closed loop: compute each 0x82 answer from the measured VBUS so it settles at "
                      f"MV (at most {SVOOC_VTARGET_MAX_MV}); replaces --r82")
    sfsv.add_argument("--i86-at", dest="i86_at", type=_svooc_ranged(1, SVOOC_CAP_MAX_S, "escape time"), default=None,
                      metavar="S", help="after S seconds answer one 0x82 poll with 0x07F so the charger sends a fresh "
                      "0x86, answer it with --i86 and report whether it did")
    sfs.add_parser("svooc-status", help="the SuperVOOC trigger's last report and the first logged command/reply pairs")
    sfl = sfs.add_parser("svooc-log", help="the run's full command>reply list (up to 512 pairs of the latest wake), paged "
                         "from the device: index, ms since the wake, VBUS, command and reply words (--json for tools)")
    sfl.add_argument("--start", type=int, default=0, metavar="N", help="first pair index (default 0)")
    sfl.add_argument("--count", type=int, default=None, metavar="N", help="at most N pairs (default: all)")
    sfs.add_parser("svooc-stop", help="stop the SuperVOOC trigger: stop answering, lines to passive idle")
    sst = sub.add_parser("store", help="flash store (writes only when asked)")
    sss = sst.add_subparsers(dest="store_cmd", required=True)
    sss.add_parser("list", help="records in the store")
    sss.add_parser("save-emarker", help="save the inline cable into the saved-cable library (same as emarker save)")
    sss.add_parser("save-log", help="save the recent log text to flash")
    srl = sss.add_parser("read-log", help="read the saved log back (decode msg#<id> lines with tools/logdb.py decode)")
    srl.add_argument("--out", metavar="FILE", help="also write the raw bytes to FILE")
    sub.add_parser("reboot", help="reset the K2")
    sfs = sub.add_parser("fs", help="file system maintenance")
    sfsc = sfs.add_subparsers(dest="fs_cmd", required=True)
    sfsc.add_parser("check", help="read-only: blocks used, the journal floor, records / files / bad records per store")
    sfsc.add_parser("scrub", help="repack the card and saved-cable stores and erase dirty free blocks (refused during a test)")
    sfp = sfsc.add_parser("put", help="write one local file into the volume (restorable store paths only, refused during a test)")
    sfp.add_argument("local")
    sfp.add_argument("path", help="volume path, e.g. /prefs.cfg or /emk/0001.emk")
    sdf = sub.add_parser("dfu", help="reset into the bootloader (clears the app marker)")
    sdf.add_argument("--confirm", action="store_true", required=True,
                     help="required: the K2 stays in DFU until it is flashed again")
    sdf.add_argument("--reset", choices=["sys", "iwdg"], default="sys",
                     help="reset type: sys = SYSRESETREQ (default), iwdg = watchdog reset")
    sfd = sub.add_parser("flash-dump", help="read-only dump of 0x080E0000..0x08100000 through the app, twice, to "
                         "DIR/native_nvram.bin (builds before the 0x080CB000 layout; on it that area is our volume)")
    sfd.add_argument("outdir", metavar="DIR", help="output directory (keep it outside the repo)")
    sub.add_parser("bootinfo", help="how THIS boot decided its mode (PLUS/OK key, Rd pin, move, SWITCHES0 readbacks, first-seconds "
                   "samples); read-only RAM; --json carries qr_text, the text the LCD shows as a QR code in a key-mode boot")
    sfw = sub.add_parser("factory-wipe", help="prepare for the factory firmware: erase the file system and the "
                         "debug ring (0x080CB000..0x080FF800), clear our backup registers, then enter DFU "
                         "(no reboot into the app; k2_flasher.py restore-native puts the native pages back)")
    sfw.add_argument("--confirm", action="store_true", required=True,
                     help="required: our saved data on the K2 is erased and the K2 stays in DFU")
    sfw.add_argument("--reset", choices=["sys", "iwdg"], default="sys",
                     help="reset type for the DFU entry: sys = SYSRESETREQ (default), iwdg = watchdog reset")
    sfa = sub.add_parser("fault", help="debug: provoke a CPU fault; the K2 logs [FAULT] and resets")
    sfa.add_argument("--confirm", action="store_true", required=True, help="required: the K2 resets")
    sfa.add_argument("kind", choices=sorted(FAULT_KINDS))
    sev = sub.add_parser("events", help="change events: print what changed on the K2 (cards, run, pdspec, contract, settings, "
                                        "cables, twins, resync) as JSON lines until Ctrl-C. Holds the device lock "
                                        "(/tmp/k2-device.lock) for the whole run: other K2 tools wait or fail until it ends")
    sev.add_argument("--status", action="store_true", help="read whether the events are armed, and the last seq, only")
    sev.add_argument("--count", type=int, default=0, help="stop after this many events")
    sev.add_argument("--seconds", type=float, default=0, help="stop after this many seconds")
    sl = sub.add_parser("log", help="USB text log on/off (no argument: query)")
    sl.add_argument("state", nargs="?", choices=["on", "off"])
    ss = sub.add_parser("screenshot", help="save the LCD content as a PNG")
    ss.add_argument("out", help="output .png path")
    ss.add_argument("--scale", type=int, default=1, choices=range(1, 9), help="integer upscale")
    ss.add_argument("--debug", action="store_true", help="print pixel and colour counts per strip")
    ss.add_argument("--no-cdc", action="store_true", help="stream over HID reports only (default: CDC bulk when the port opens)")
    ss.add_argument("--dump-raw", metavar="FILE", help="save every received frame (64 B each) to FILE")
    sd = sub.add_parser("debug", help="debug helpers (firmware built with them)")
    sds = sd.add_subparsers(dest="debug_cmd", required=True)
    sdp = sds.add_parser("pdos", help="fake source capabilities, no charger needed")
    sdp.add_argument("--fake", type=int, required=True, choices=range(12), metavar="N",
                     help="load N synthetic PDOs (FIX/PPS/AVS mix), 0 = back to live caps")
    sds.add_parser("detach", help="pretend the charger was unplugged (stale data), until the next rescan")
    sds.add_parser("attach", help="pretend a charger is attached (live data), until the next rescan")
    sds.add_parser("vbus-glitch", help="the running protocol scan reads its next VBUS sample as 0 mV, once (busy if none runs)")
    sht = sds.add_parser("mcu-temp", help="feed a temperature to the 'K2 is hot' warning's input only, RAM only (lab test, no load)")
    sht.add_argument("celsius", type=_mcu_temp_arg, help="-40..150, or off (back to the sensor)")
    sdm = sds.add_parser("pd-msg", help="feed a raw PD message (header + data objects, hex) to the parser")
    sdm.add_argument("hex", help="little-endian wire bytes, e.g. 4f10 01a000ff")
    sdm.add_argument("--sop", choices=sorted(SOPS), default="sop", help="sop = source, sop1 = SOP', sop2 = SOP''")
    scm = sds.add_parser("cc-matrix", help="debug: set the CC switch matrix (bit0 PC13, bit1 PC14, bit2 PC15)")
    scm.add_argument("v", type=int, choices=range(8), metavar="0-7")
    scm.add_argument("--modes", type=lambda x: int(x, 16), default=None, metavar="HEX",
                     help="CRH mode nibbles for PC13/14/15 (bits 0-3/4-7/8-11), e.g. 888 = all InPull")
    scp = sds.add_parser("cc-probe", help="debug (K2_DIAG_CMDS=1 builds): hold a raw FUSB302 SWITCHES0 value on a charger that waits for a sink "
                                          "(no Rd, VBUS 0) and sample both CC lines, then restore (refused unless passive)")
    scp.add_argument("--sw0", type=lambda x: int(x, 16), required=True, metavar="HEX",
                     help="SWITCHES0: bit0 PDWN1, bit1 PDWN2, bit2 MEAS_CC1, bit3 MEAS_CC2, bit4 VCONN_CC1, bit5 VCONN_CC2; "
                          "pull-up bits 6/7 are refused, VCONN bits need --pc with bit0 clear (PC13 low)")
    scp.add_argument("--pc", type=int, required=True, choices=range(8), metavar="0-7",
                     help="PC13/14/15 levels (bit0 PC13 = VCONN rail control, bit1 PC14, bit2 PC15), as cc-matrix")
    scp.add_argument("--ms", type=hold_ms, required=True, metavar="10-5000", help="hold time in ms")
    scp.add_argument("--modes", type=lambda x: int(x, 16), default=None, metavar="HEX",
                     help="CRH mode nibbles for PC13/14/15 (bits 0-3/4-7/8-11); default: leave them")
    see = sds.add_parser("eeprom", help="lab: read-only dump of the external 24Cxx I2C EEPROM at 0x50..0x57 "
                                        "(firmware built with K2_EEPROM_READ=1); the only write is cal-clear "
                                        "(K2_EEPROM_CAL_CLEAR=1 firmware)")
    seesub = see.add_subparsers(dest="eeprom_cmd", required=True)
    for nm, hp in (("probe", "address-only probe of 0x50..0x57 on both I2C buses and a guess at the word-address width"),
                   ("dump", "read the whole array to a raw .bin and print 0x000..0x0FF and 0x400..0x40F")):
        sp = seesub.add_parser(nm, help=hp)
        sp.add_argument("--bus", choices=sorted(eeprom_dump.BUSES), default=None,
                        help="fusb = the FUSB302 bus (PB10/PB11), ina = the power-monitor bus (PB8/PB9); default: both")
        if nm == "dump":
            sp.add_argument("--out", required=True, metavar="FILE", help="raw binary dump")
            sp.add_argument("--size", type=lambda x: int(x, 0), default=0, metavar="N",
                            help="bytes to read (default: one 256-byte block per answering address, or 0x1000 for a two-byte chip)")
            sp.add_argument("--addr-bytes", type=int, choices=(1, 2), default=None,
                            help="word-address width; default: detected by the probe")
            sp.add_argument("--sel", type=int, choices=range(8), default=None, metavar="0-7",
                            help="A2..A0 pin levels, i.e. the device address 0x50+SEL; default: the lowest address that answered")
    scc = seesub.add_parser("cal-clear", help="zero the 12 calibration trim bytes 0x04..0x0F of the 24C16 on the INA bus, "
                                              "only if they still read as --expect (firmware built with K2_EEPROM_CAL_CLEAR=1)")
    scc.add_argument("--expect", required=True, metavar="HEX24",
                     type=eeprom_dump.expect_bytes,
                     help="the 12 bytes 0x04..0x0F must hold now, 24 hex digits, e.g. 0060F0FFCFFEFFFFA24EFBFF")
    scc.add_argument("--yes", action="store_true", help="required: confirms that this writes the EEPROM")
    srs = seesub.add_parser("restore", help="write a saved 2 KB dump of the 24C16 on the INA bus back: only the 16-byte pages that "
                                            "differ, each a compare-and-swap, then a full readback compare (K2_EEPROM_WRITE=1 firmware)")
    srs.add_argument("--in", dest="input", required=True, metavar="FILE", help="the 2048-byte image (from debug eeprom dump)")
    srs.add_argument("--backup", metavar="FILE", default=None, help="save the chip's content before the restore here")
    srs.add_argument("--allow-bad-cal", action="store_true",
                     help="write an image whose calibration trims are out of the healthy range (refused by default)")
    srs.add_argument("--yes", action="store_true", help="write; without it only the differing pages are listed")
    svc = sds.add_parser("vconn", help="debug: VCONN_Swap experiment (swap = ask the source for the VCONN role, off = drop it)")
    svc.add_argument("op", choices=["status", "swap", "off", "roundtrip", "data-reset"])
    sde = sds.add_parser("epr-info", help="debug: informational EPR_Get_Source_Cap (ask = only when PDO 1 has the EPR bit, "
                                          "force = ask any source; needs an active sink, never starts an EPR contract)")
    sde.add_argument("op", choices=["status", "ask", "force"])
    sds.add_parser("lcd", help="debug: LCD DMA state (ok / stalled / disabled) and transfer count, paint totals, flash store totals")
    sdf = sds.add_parser("flash", help="debug (K2_DIAG_CMDS=1 builds): flash store totals reset, or the flash bench on one blank debug-ring sector "
                                       "(program 256 half-words or 128 32-bit words, then erase it back; timed on the cycle "
                                       "counter and the erase also on the ms clock). Refused during a test")
    sdf.add_argument("op", choices=["reset", "irq", "bench-half", "bench-word"])
    sdf.add_argument("mode", nargs="?", choices=["off", "erase", "program", "both"],
                     help="irq: interrupts on while a bank-2 erase / program waits (RAM only, off at every boot)")
    sdf.add_argument("--confirm", action="store_true", help="required by the benches: they program and erase flash")
    sdl = sds.add_parser("loop", help="debug: main-loop stall counters (pass gap and PD service gap histograms, the longest "
                                      "pass per page, the longest stage and each stage's passes over 20 ms); read-only "
                                      "apart from --reset, which zeroes them after the read")
    sdl.add_argument("--page", type=int, default=0, choices=range(256), metavar="N",
                     help="page index whose longest pass to report (Ui::page_index: 0 Home .. 5 Settings, 6+ menus)")
    sdl.add_argument("--reset", action="store_true", help="zero the counters after this read")
    sub.add_parser("adc-raw", help="raw ADC counts of every channel")
    sr = sub.add_parser("ripple", help="sample PA1 at high rate and plot the ripple")
    sr.add_argument("--code", type=int, choices=range(8), metavar="N",
                    help="ADC sample time code 0..7 (default: firmware default)")
    sr.add_argument("--png", metavar="FILE", help="draw the capture to FILE as the K2's scope page draws it")
    src = sub.add_parser("ripple-cal", help="measure PA1 counts per VBUS volt on a source with slow ripple (docs/dev/HW_TEST_PROCEDURES.md)")
    src.add_argument("--seconds", type=float, default=60, metavar="S", help="how long to read (default 60)")
    src.add_argument("--ina-us", type=int, default=4500, metavar="US",
                     help="averaging time of the K2's meter chip: 4500 for the INA226 (36 V K2, default), 4800 for the INA237 (48 V K2)")
    sbb = sub.add_parser("blackbox", help="PD black box ring control (read it with tools/pd_trace.py)")
    sbbs = sbb.add_subparsers(dest="bb_cmd", required=True)
    sbbs.add_parser("status", help="ring fill and frozen state")
    sbbs.add_parser("clear", help="drop the recorded events")
    sbbs.add_parser("freeze", help="stop recording (keeps the ring for a later dump)")
    sbbs.add_parser("resume", help="record again")
    sbbs.add_parser("captures", help="list the trigger-frozen captures (read one with pd_trace.py capture N)")
    sbbs.add_parser("clear-captures", help="drop the trigger-frozen captures")
    sbsv = sbbs.add_parser("save", help="save a capture slot (0-2) or the live ring as a k2-blackbox JSON file (the web's Download)")
    sbsv.add_argument("what", choices=["0", "1", "2", "live"])
    sbsv.add_argument("--out", required=True, metavar="FILE")
    sbdc = sbbs.add_parser("decode", help="decode a k2-blackbox file (web Download or blackbox save) or a raw dump; no K2 needed")
    sbdc.add_argument("file")
    sbbs.add_parser("noinit", help="what this boot kept of the previous boot: kept N captures + ring tail, or cleared (por, unsealed, bad header, bad crc)")
    sub.add_parser("diagnose", help="the Black Box diagnosis the K2 shows (verdict, findings, healthy lines; "
                                    "read-only; offline: tools/pd_trace.py diagnose)")
    stc = sub.add_parser("transcap", help="transition capture: arm / trigger / status (dump and plot: tools/pd_trace.py transition)")
    stcs = stc.add_subparsers(dest="tc_cmd", required=True)
    for nm, hp in (("status", "state, sample count, spacing"), ("arm", "start recording VBUS and CC (fast monitor mode)"),
                   ("trigger", "freeze after the 400 ms post window"), ("disarm", "stop and drop the capture"),
                   ("save", "write the frozen capture to the volume"), ("list", "the stored captures"),
                   ("clear", "delete the stored captures")):
        stcs.add_parser(nm, help=hp)
    sl = sub.add_parser("lab", help="lab probes (PA8 test load); needs a charger on the bottom port at 5 V")
    sls = sl.add_subparsers(dest="lab_cmd", required=True)
    sll = sls.add_parser("load", help="pulse PA8 at DUTY percent (<= 95) for MS milliseconds (<= 200)")
    sll.add_argument("duty", type=int)
    sll.add_argument("ms", type=int)
    sll.add_argument("--confirm", action="store_true", help="required: acknowledges the PA8 pulse")
    sll.add_argument("--live", action="store_true", help="start the pulse and return, the main loop runs on: a fuse or the supply sees the load")
    slla = sls.add_parser("listen-attach", help="detach first (Rd off until VBUS < 0.8 V or 1.5 s), then Rd on, Auto-CRC off, passive receive of SOP/SOP'/SOP'' for --secs; transmits nothing; frames go to the Black Box")
    slla.add_argument("--secs", type=int, default=10, help="window length, 1..30 (default 10)")
    slla.add_argument("--port", choices=sorted(LISTEN_PORTS), default="auto", help="label only: both ports share the CC nets")
    slla.add_argument("--no-detach", action="store_true", help="skip the forced detach: Rd on at once (a source that is already mid-negotiation)")
    sln = sls.add_parser("sniff", help="passive D+/D- edge capture into the Black Box (never drives; see tools/vooc_edges.py)")
    slns = sln.add_subparsers(dest="sniff_cmd", required=True)
    for nm, hp in (("arm", "start listening; the capture ends 150 ms after the last edge"), ("status", "state and edge count"),
                   ("cancel", "end the session and store what was recorded")):
        slns.add_parser(nm, help=hp)
    slst = slns.add_parser("selftest", help="no phone attached: toggles D+ to prove the EXTI path while armed")
    slst.add_argument("--confirm", action="store_true", help="required: nothing is attached to the ports")
    su = sub.add_parser("ufcs", help="UFCS frame/timing tuner (RAM only) and the 5 V handshake + opener probe; never raises VBUS")
    sus = su.add_subparsers(dest="ufcs_cmd", required=True)
    sus.add_parser("status", help="probe state, last verdict, last start refusal")
    sus.add_parser("show", help="every tuner field: value, range, default")
    sug = sus.add_parser("get", help="one tuner field")
    sug.add_argument("field", choices=[f[0] for f in UFCS_FIELDS])
    suset = sus.add_parser("set", help="set one tuner field (range checked on the K2)")
    suset.add_argument("field", choices=[f[0] for f in UFCS_FIELDS])
    suset.add_argument("value", type=lambda s: int(s, 0))
    sus.add_parser("reset", help="all fields back to the defaults")
    sus.add_parser("probe", help="start the probe (5 V only, refused inline or off 5 V); read it with `ufcs result`")
    sus.add_parser("stop", help="abort a running probe and release the lines")
    sus.add_parser("result", help="the last probe: handshake timings, UART errors, every TX frame and RX byte")
    sui = sus.add_parser("info", help="what the last UFCS session's questions brought (source, device, cable, error)")
    sui.add_argument("--ask", action="store_true", help="the live session (`fc trigger ufcs`) asks the four now, each once a session; "
                     "by itself it asks none")
    sui.add_argument("--more", action="store_true", help="--ask, then Config_Watchdog (its default, 1000 ms) "
                     "and Verify_Request (a random value, not checked)")
    spl = sub.add_parser("pd-limit", help="PD limiter, inline only: remove/clamp higher Fixed/PPS/SPR-AVS offers "
                         "to <watts> (5..100) or per-tech --fixed/--pps/--avs limits; 'off' ends it (an inline Hard Reset when the sink "
                         "still holds the forged list: the sink renegotiates, a K2 powered from that VBUS reboots); 'status' reads")
    spl.add_argument("what", nargs="?", default=None, help="watts (5..100), 'off', 'status', or 'set' with per-tech flags")
    spl.add_argument("--fixed", default=None, help="Fixed limit: off | <V>V | <A>A | <V>V/<A>A (0.1 A steps)")
    spl.add_argument("--pps", default=None, help="PPS limit: off | <V>V | <A>A | <V>V/<A>A (e.g. 11V/3A)")
    spl.add_argument("--avs", default=None, help="SPR AVS limit: off | 15V | 20V | <A>A | 15V/<A>A")
    spl.add_argument("--keep-cut-low", action="store_true",
                     help="keep fixed objects over the limit at 0.25 A when an APDO follows (else the list ends there)")
    spl.add_argument("--watts", type=float, default=None, help="optional overall watt cap 5..100")
    # ---- PD Stress (docs/features/PD_SPEC_CHECK.md): parser ----
    sps = sub.add_parser("pd-stress", help="PD Stress: renegotiation stress run on the attached charger (inside the PD rules, "
                         "no load); score 0 = ideal. Start, watch, read the raw result, stop; tools/pd_stress.py records and rescored runs")
    spss = sps.add_subparsers(dest="pdstress_cmd", required=True)
    spst = spss.add_parser("start", help="start a run (needs --confirm)")
    spst.add_argument("--confirm", action="store_true", help="required: the charger is renegotiated hard, nothing is on the output")
    spst.add_argument("--mask", type=lambda s: int(s, 0), default=0, help="sequence bit mask (0 = the default set)")
    spst.add_argument("--cycles", type=int, default=0, help="percent of every sequence's cycles (0 = 100)")
    spst.add_argument("--pace", type=int, default=0, choices=(0, 1, 2), help="0 per sequence, 1 all Settled, 2 all Ready")
    spst.add_argument("--max-s", type=int, default=0, help="run time cap in seconds (0 = default)")
    spst.add_argument("--max-trans", type=int, default=0, help="transition cap (0 = default)")
    spss.add_parser("status", help="state, sequence, transitions, score so far")
    spss.add_parser("result", help="the raw result: per-sequence counters and distributions, per-event points, the score")
    spss.add_parser("stop", help="stop the run (never refused)")
    # ---- end PD Stress parser ----
    # ---- PD Spec Check (docs/features/PD_SPEC_CHECK.md): parser ----
    spc = sub.add_parser("pd-spec", help="Validate PD Spec (PD Spec Check): no-load spec-limit run on the attached charger (level steps up and down, "
                         "PPS/AVS sweeps and slams, keep-alive timeouts, Hard Reset and detach recovery); pass/fail/skip per check, score "
                         "0 = ideal. tools/pd_spec.py records a run with its report")
    spcs = spc.add_subparsers(dest="pdspec_cmd", required=True)
    spcst = spcs.add_parser("start", help="start a run (needs --confirm)")
    spcst.add_argument("--confirm", action="store_true", help="required: the charger is stepped, Hard Reset and detached; "
                       "nothing is on the output")
    spcst.add_argument("--families", default="all", help="all (default), a mask (0x9fff) or a comma list: fixed, pps, avs, epr-avs, "
                       "pps-timeout, epr-timeout, reset, detach, r20 r30 r31 r32 r33 (caps rules per PD revision); groups: caps, "
                       "timeouts, hard-reset, sweeps")
    spcst.add_argument("--cable", default="epr", help="the cable presented to the source: off, 3a, 5a, epr (default), vendor:N, "
                       "saved:N (the Cable list's spoofs); a cable under 5 A makes an offer above its limit a fail")
    spcst.add_argument("--pps-full", action="store_true", help="PPS 20 mV steps over the whole APDO window (default: the fine "
                       "zones; the full sweep takes far longer)")
    spcst.add_argument("--phone", action="store_true", help="PPS 20 mV steps over the fine zones plus 6.6-11 V and 13.6-21 V, where phones sit")
    spcst.add_argument("--unlocks", action="store_true", help="judge every unlock in turn: the plain cable, the EPR spoof, the Xiaomi 6 A cable (a re-attach each; --cable is ignored)")
    spcs.add_parser("status", help="state, family and item, pass/fail/skip so far, score")
    spcr = spcs.add_parser("result", help="the result: every check with its worst value and limit, the timers, transitions, PPS/AVS "
                           "passes; the run in RAM, else the newest run saved on a card")
    spcr.add_argument("--card", type=int, default=None, help="the run saved with card N instead (the 4 newest cards with a PD Spec "
                      "run keep it)")
    spcs.add_parser("saved", help="the PD Spec runs saved on cards, one line each (card, presentation, list signature, score, fails); "
                    "result --card N reads one in full")
    spcs.add_parser("stop", help="stop the run; the charger goes back to 5 V (never refused)")
    # ---- end PD Spec Check parser ----
    slp = sub.add_parser("loop-probe", help="the last HID-cable loop probe result stored on the K2 (read only; the probe "
                         "starts on the K2, Tools > Loop probe); raw values with --json")
    slp.add_argument("--host", action="store_true", help="the Host report instead (/lp/host.rec, K2_HOST_REPORT=1 builds)")
    sbat = sub.add_parser("battery", help="battery efficiency recorder (Bench > Battery): status, start, end, next, finish, "
                          "config, list, read, continue; raw values with --json (docs/features/BATTERY_RECORDER.md)")
    sbats = sbat.add_subparsers(dest="battery_cmd", required=True)
    sbats.add_parser("status", help="state, phase, Wh and mAh in/out, time, efficiency, end rule")
    sbst = sbats.add_parser("start", help="start a run: charge, discharge or round-trip (refused while one runs)")
    sbst.add_argument("mode", choices=("charge", "discharge", "round-trip"))
    sbst.add_argument("--wiring", choices=("same-port", "moved"), default=None,
                      help="same-port: the bank stays on the output port (discharge = reverse flow); moved: the bank "
                           "moves to the input port to discharge (default: the K2's setting)")
    sbats.add_parser("end", help="end the measuring phase by hand (a round trip then waits for its discharge)")
    sbats.add_parser("next", help="round trip: start the discharge now")
    sbats.add_parser("finish", help="end the run wherever it is")
    sbcf = sbats.add_parser("config", help="end rule and the next run's wiring (omitted values stay)")
    sbcf.add_argument("--end-ma", type=int, default=None, help="a phase ends under this current, 20..2000 mA (default 50)")
    sbcf.add_argument("--end-s", type=int, default=None, help="... held this long, 10..3600 s (default 60)")
    sbcf.add_argument("--wiring", choices=("same-port", "moved"), default=None)
    sbats.add_parser("list", help="ids of the stored runs, newest first")
    sbrd = sbats.add_parser("read", help="one run record with its curve (id 0 or omitted: the run in RAM)")
    sbrd.add_argument("id", type=int, nargs="?", default=0)
    sbrd.add_argument("--all", action="store_true", help="every stored run")
    sbct = sbats.add_parser("continue", help="reopen the newest run's last phase (ended too early or cut); refused while one runs")
    sbct.add_argument("id", type=int, nargs="?", default=0, help="the newest run's id (0 or omitted: the newest)")
    import k2_guard
    k2_guard.add_parsers(sub, _add_lease_args)
    sc = sub.add_parser("cable-r", help="resistance of a cable in the WITRN CT003 four-wire load: cable in first, button last")
    sc.add_argument("--wait", type=float, default=15, metavar="S", help="how long to wait for the button (default 15 s)")
    sq = sub.add_parser("qrtest", help="QR scan-test rig (draws a full-screen test QR only): list the fit table, "
                    "stop the test screen, or show one: qrtest VERSION PX [QUIET]")
    sq.add_argument("args", nargs="+", metavar="ARG",
                    help="list | stop | VERSION PX [QUIET] (version 1..40, px 2..3, quiet 1..4, default 4)")
    sw = sub.add_parser("watch", help="poll the state and print one V/A/W line")
    sw.add_argument("--interval", type=int, default=500, help="poll period in ms")
    sw.add_argument("--count", type=int, default=0, help="stop after N lines (0 = forever)")
    return p


ENUMERATE = k2_flasher.enumerate_all     # USB strings only, no traffic (a test seam)
PING_RETRY_S = 2.0                       # the ping after a command timed out: is the app there at all?
# Commands that reset the K2: what it must enumerate as afterwards, and how long that may take.
RESETS = {"factory-wipe": ("bootloader", 15.0), "dfu": ("bootloader", 10.0), "reboot": ("app", 15.0)}


def bootloader_message(command):
    return (f"K2 is in the bootloader (DFU): `{command}` not run. Flash with tools/k2_flasher.py, "
            "or replug it without a button held to start the app")


def timeout_message(alive, command="the command"):
    if alive:
        return (f"`{command}`: the K2 answered ping but not this command in time, so it is NOT confirmed; "
                "it may still be busy, check `state` or a screenshot")
    return f"`{command}`: no response, so it is NOT confirmed (firmware without remote support, or hung?)"


class NotConfirmed(Exception):
    """The K2 acknowledged a reset command but did not come back as it should."""


def confirm_reset(command, enumerate_fn=None, sleep=time.sleep, clock=time.monotonic):
    """After the K2 acknowledged `command` (RESETS): waits until it leaves and enumerates as it should (USB strings only).
    Returns the seconds it took; NotConfirmed when it never left or came back as something else."""
    want, limit = RESETS[command]
    enumerate_fn = enumerate_fn or ENUMERATE
    t0, left, last = clock(), False, None
    while clock() - t0 < limit:
        last = k2_flasher.classify_enumeration(enumerate_fn())
        left = left or last != "app"
        if left and last == want:
            return round(clock() - t0, 1)
        sleep(0.05)
    if not left:
        raise NotConfirmed(f"`{command}`: the K2 acknowledged it but never left the app within {limit:g} s")
    raise NotConfirmed(f"`{command}`: the K2 acknowledged it but does not enumerate as the {want} after {limit:g} s "
                       f"(now: {last})")


def main(argv=None):
    a = build_parser().parse_args(argv)
    if a.command == "blackbox" and a.bb_cmd == "decode":   # offline: a file, no K2
        return blackbox_decode_main(a)
    if a.k2 or not a.path:       # an explicit --path already names its K2
        try:
            k2_select.apply(a.k2)
        except k2_select.K2SelectError as e:   # not "cannot open K2": a caller that retries those must not retry this
            print(f"K2 selection: {e}", file=sys.stderr)
            return 2
    try:
        with k2_lock.hold():     # one command = one hold; the transport open re-enters it
            return _main(a)
    except k2_select.K2SelectError as e:
        print(f"K2 selection: {e}", file=sys.stderr)
        return 2
    except k2_lock.DeviceLockTimeout as e:
        print(f"K2 busy: {e}", file=sys.stderr)
        return 2


def _main(a):
    try:
        transport = open_transport(a.path)
    except BootloaderDetected:
        print(bootloader_message(a.command), file=sys.stderr)
        return 3
    except k2_select.K2SelectError as e:
        print(f"K2 selection: {e}", file=sys.stderr)
        return 2
    except Exception as e:
        print(f"cannot open K2: {e}", file=sys.stderr)
        return 2
    link = RemoteLink(transport, a.timeout)
    try:
        def show(result):
            print(json.dumps(result) if a.json else render(a.command, result))

        # human lines (lease armed, holding) go to stderr with --json so stdout stays one JSON document
        out = (lambda text: print(text, file=sys.stderr)) if a.json else print
        result = run_command(link, a, out=out, show=show)
        if a.command in RESETS and result is not None:
            transport.close()
            secs = confirm_reset(a.command)
            print(f"confirmed: the K2 is the {RESETS[a.command][0]} after {secs:g} s", file=sys.stderr)
        return 2 if a.command == "ripple-cal" and result["refused"] else 0
    except KeyboardInterrupt:
        return 0
    except BootloaderDetected:
        print(bootloader_message(a.command), file=sys.stderr)
        return 3
    except RemoteTimeout:
        try:
            link.timeout_s = PING_RETRY_S
            link.call(CMD_PING)
            alive = True
        except BootloaderDetected:
            print(bootloader_message(a.command), file=sys.stderr)
            return 3
        except (RemoteTimeout, RemoteError, FrameError):
            alive = False
        if not alive and k2_flasher.classify_enumeration(ENUMERATE()) == "bootloader":   # a bootloader stays silent
            print(bootloader_message(a.command), file=sys.stderr)
            return 3
        print(timeout_message(alive, a.command), file=sys.stderr)
        return 4
    except NotConfirmed as e:
        print(f"error: {e}", file=sys.stderr)
        return 7
    except FcRefused as e:
        if a.json and getattr(e, "result", None):   # `pd detach`: the reason as data, for the host that falls back
            print(json.dumps(e.result))
        print(f"refused: {e}", file=sys.stderr)
        return 5
    except (StoreFailed, CardsFailed, TwinFailed, WipeFailed, DumpFailed, EmLibFailed, EepromFailed) as e:   # a refusal of the K2, not a crash
        print(f"error: {e}", file=sys.stderr)
        return 6
    except (RemoteError, FrameError) as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    finally:
        transport.close()


if __name__ == "__main__":
    sys.exit(main())
