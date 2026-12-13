# Black Box review (2026-12-12)

> **Status:** applied in 1.4.3 (flash persistence removed, captures RAM only); the Black Box page went 2026-12-12
> (web download only).

Investigation only, no code change. Base: main 713d3141 (same code as the 1.4.2-611-bd24e3a6 image). Host only, no K2.

## Answer

Keep the live trace ring. Remove flash persistence (`bbpersist` / `bbstore`). Keep the three RAM capture slots and the
page, and make the slots and the ring survive a warm reset in `.noinit`. The "Black Box" is three layers, and they
are not equally removable:

| Layer | What | Who needs it | Removable? |
|---|---|---|---|
| 1 Live ring | `pdtrace` 4 KB ring + hooks (`g_ring` 4120 B) | k2_stream trace kind, HID trace 0x73, pd_trace.py, Diagnosis (`diag_live`), transcap's event sink (PD Spec `analyze_step`, CT `progcheck`), `since_activity_ms()` (idle clock, Rd comeback, charger journal, flash erase gate) | No |
| 2 RAM captures | 3 slots x 2 KB (`g_caps` 6232 B), Tools > Black Box page, remote 0x70 ops 4-6, web capture list | The only record of an event when no host is recording | Optional (flag), not by default |
| 3 Flash persist | `bbpersist`, `bbstore`, LZ decompress, its share of the 32 KB debug ring | No finding on record | Yes |

## 1. Costs (measured: stub builds of this tree, docker, K2_WERROR=1)

| Build | text | .bss (_ebss) | PSP stack |
|---|---|---|---|
| main 713d3141 (the main checkout's 1.4.2-611-bd24e3a6 gate build; same code, shorter version string, so deltas hold to a few tens of bytes) | 803304 | 0x20015774 | 8544 |
| A: persistence stubbed | 800872 (-2432) | -156 B | +128 |
| B: A + captures + page stubbed (live ring kept) | 791036 (-12268) | -6316 B | +6272 |

- Of B's -9836 B over A, the page and its decoders (`BlackBoxPage`, `pdtrace::view` row/identity code) are ~7.5 KB.
  The capture code is ~2 KB. So the page, not persistence, is the big text item. "Page off, captures still readable
  by remote and web" is the next text lever (about -7.5 KB, RAM unchanged).
- Zero-wait block: `bbpersist::poll` (948 B) is pinned there (link.ld:132), along with the `Captures` templates
  (link.ld:99).
- Stack: the deepest main-loop path through `bbpersist` is 1880 B (tools/stack_depth.py `--via bbpersist`). The
  worst main-loop path is 7312 B, so persistence does not drive the stack. The page path is 6776 B.
- Main-loop time:
  - Persistence: a save compresses about 2 KB (LZ, about 0.5 ms) and then programs about 600 half-words with
    interrupts off. Measured worst `bbpersist` stage: 70 ms (2026-12-10 soak) and 80 ms (2026-12-12 OnePlus PD Spec,
    open bug in ROADMAP "Black Box save stalls the loop 80 ms").
  - `make_room()` at charger-test START runs up to 4 ring erases of about 35 ms each before Rd goes on.
  - Persistence also gates the other flash writers: the `bb_wrote` pass rule in main_loop.cpp:264.
  - Live ring: about 2 us per record (`pdtrace_ring` selftest 82k cycles for ~175 records). A trigger copies up to
    1.5 KB once, an estimated ~40 us.
- ISR: none. Every writer runs in the main loop (pdtrace.cpp header). The only interrupt cost is the flash programming
  with interrupts masked, which is persistence again.
- Flash: the 16-sector (32 KB) debug ring is shared with the transition-capture store. Dropping persistence frees no
  address space, because `ringlog` stays for transcap. It hands transcap the whole ring.
- Flash wear: no driver. A capture is about 0.9 KB, so one erase per ~2 captures, and wear rotates over 16 sectors.
- Lost work: the ring counts the newest 16 stored captures, but a boot reloads only 3 into the RAM slots, and no remote
  op reads the ring. The other 13 are written and never read.

## 2. Who uses what

- K2 UI:
  - Tools > Black Box: lists captures, a timeline, and a Link view (live via `pdtrace::live_link`).
  - Diagnosis page: counts captures (ui_diagnosis.cpp:159).
  - Home "Diag" word: comes from `diag_live` over the live ring.
- k2_remote:
  - `blackbox` (0x70): ring ops 0-3 and capture ops 4-6.
  - `diagnose` (0x72): live ring.
  - `trace_hid` (0x73): live ring.
  - `lab sniff`: its edges go to a capture slot (`edges_store`), and the whole edge buffer is also readable as
    virtual slot 3 (remote.cpp:1795).
- Web: the `c-bb` capture list, timeline and JSON use ops 4-5. "Recent PD messages" uses op 0 (live ring).
- k2_stream: the `trace` kind streams every ring record (dbg_stream_hw.cpp:96,111). A capture is a copy of ring
  records (1.5 KB before the trigger plus 500 ms after), so a recorded run already holds every capture's content. The
  exception is Edges, which only reach the slot or virtual slot 3. That holds only while the stream keeps up with the
  4 KB ring; captures exist to survive a wrap. On record, every stream heartbeat in runs/ (294,101 lines) reads
  `lost: trace=0`. The standing rule (record before HW runs) makes the stream the primary record. Captures matter when
  no host records.
- PD Spec, charger test, PD Stress: no verdict reads a pdtrace capture. Their timing comes from INT_N stamps and
  transcap (`Recorder<1920,64>`). They use `pdtrace::mark` and `since_activity_ms` only.
- Forensics:
  - Every Black Box finding in CHARGER_QUIRKS and ROADMAP (hard-reset-on-late-request, epr-entry, avs-after-skedb,
    budget-reannounce-mid-run, the PD Stress soft-reset unplug, and others) came from a live-ring dump or a RAM capture
    read while the K2 was up (runs/*/bb*.txt, runs/ct-dialog/captures*.txt, runs/kowsi/capture_*.txt).
  - No identifiable finding used a flash-reloaded capture. A reloaded slot has `at_ms = 0`, so reloaded slots in one
    listing share one `age_ms`. Of the 11 capture listings in runs/, only fh22-final/s1/bb_captures.json shows it (two
    `vbus_dip` at 36960 ms). The FH22 record in CHARGER_QUIRKS cites the ring dump from that folder, not those
    captures. The one boot line with stored entries (`[BBSTORE] ring=1 entries=15`, runs/2026-12-10-recorder-hw) is a
    feature check.
  - The self-powered VBUS-loss study (runs/2026-11-09-vbus-loss/analysis.md) found that persistence cannot cover the
    case it would matter for. A save needs the 500 ms post window, then 300 ms of quiet, and a held run defers
    `VbusDip` to the run's end. A self-powered K2 dies first.
  - Remote tools cannot even tell a reloaded capture apart: the cap list has no stored flag, and its age reads as
    uptime (`at_ms = 0` on restore).

## 3. Options

| Option | Saves | Loses |
|---|---|---|
| (a) `K2_BLACKBOX=0` default-off flag (captures + page + persist) | -12.3 KB text, -6.3 KB RAM | Standalone capture viewing on the K2 and web; lab sniff needs its edges rerouted to virtual slot 3 only; one more gate variant |
| (b) RAM-only captures, persist removed, ring + slots in `.noinit`, a Reboot capture after a warm reset | ~-2.1 KB text net (-2.4 KB measured, plus ~0.3 KB for the noinit restore), -156 B RAM, -948 B zero-wait, the 70-80 ms stalls and the START erases | Captures across a power-off (no finding ever used one). Gains: the last PD exchange before a fault, reboot chord or remote reset, which today is lost unless a save finished 800 ms earlier |
| (c) Persist only on a trigger | Little: today already writes only triggered captures | Keeps the stall (still needs a stepped write) and all the code |
| (d) Smaller slots / sampling | 2 slots: -2072 B RAM; 1.5 KB slots: -1.5 KB RAM but a shorter pre-window | Evictions: Contract captures already crowd out rare ones (ct-dialog: 2 of 3 slots `contract`). Collapse and the VBUS gate already sample |
| (e) Remove all | Not possible for layer 1 | Stream, Diagnosis, transcap PD markers, the idle gate |

## Recommendation: (b)

`.noinit` does not survive a dark: 0 of 32 probe words after a 0.5 s power cut (2026-12-12, `.noinit` above the bootloader's zeroed RAM below 0x20000660; the 2026-11-11 figure came from a probe inside that range). The
reset paths that keep it are the fault handler (fault.cpp:59) and the reboot chord (main.cpp:126), both plain
SYSRESETREQ. Assumption, not yet measured: the 32-word probe is the only proof that SRAM survives a warm reset, and a
bootloader runs before the app (it starts at 0x08003800). Nothing shows the bootloader leaves a 10 KB region alone, so
the first hardware step checks that. So (b) covers exactly the crash and reboot
case. DFU entry wipes SRAM (dfu.cpp:66), so a flash starts clean. Flash persistence never covered a power loss
before the save either.

### Design points settled

1. The live ring stays in every build. No flag.
2. Flash persistence goes completely. No trigger-only variant, so the open 80 ms stall bug closes with it rather than
   needing a stepped write.
3. `g_ring` and `g_caps` move to `.noinit` behind a header (magic, layout version, CRC over the ring indices, the slot
   metadata and the slot bytes; a record walk alone accepts corrupted payload), so RAM is unchanged.
   - Boot after a warm reset (`sysreset::warm()`, main.cpp:165, and a valid header): keep the slots that pass
     a record walk (the same checks as `remote` cap read) and flag them "previous boot". Then freeze the old ring's
     last 1.5 KB into a slot with a new `Trigger::Reboot = 7` (appended), and only then clear the ring.
   - Otherwise: clear, as today.
4. Keep 3 slots x 2 KB. Nothing measured asks for fewer. (d) stays a RAM lever: 2 slots = -2072 B.
5. Remote 0x70 op 4 (cap list): append one flag byte per slot after the current 25 bytes (bit0 previous boot; age then
   0). k2_remote and the web read a fixed prefix and ignore trailing bytes. Ops and ids are unchanged, and Reboot is
   trigger 7. pd_trace.py, k2_remote and the web learn the "reboot" name and the flag.
6. `stage::Id::Bbpersist` keeps its slot and is never marked (the Msc precedent in stage_meter.hpp).
7. The debug ring stays 32 KB, all of it transcap's. Returning sectors to littlefs is a separate flash-space decision
   for the user.
8. No `K2_BLACKBOX` flag now. If RAM is needed later, (a) is the next lever (-6.3 KB). Its "not built in" answer
   must follow `K2_OPPO_PROBE`: ops 4-6 answer UnknownCmd and k2_remote adds "(not in this build: ...)", and the web
   hides the section. An all-None cap list would be silently empty.

### Migration (one k2-dev branch)

- Delete `include/k2/core/bbpersist.hpp`, `src/core/bbpersist.cpp`, `tests/test_bbpersist.cpp` and
  `tests/test_bbstore.cpp`. `bbstore.hpp` is shared: 41 files name it, for the `crc16` alias (cards, journals, twin
  library, transcap store, loop probe), `IdleGate` / `kIdleMs` (pdtrace) and `kRingKind` (fs_flash.cpp:80). Keep those
  and delete only `bbstore::Ring`, `Entry`, `Meta`, `Stats`; or move them to ringlog.hpp and pdtrace.hpp and update
  every include. Derive the list with `rg -l 'bbstore|bbpersist' src include tests tools`.
- Remove the callers: main.cpp:219, main_loop.cpp:259-264 (`bb_wrote` goes to false), ui_charger_test.cpp:1296 and
  1687, transcap.cpp:96, and the link.ld:132 pin.
- UI: ui_blackbox.cpp:161 ("Storage off. Not kept": the empty list just says "No captures yet") and :198 (the
  `stored` branch becomes "previous boot").
- Host tests: `test_run_writes` (its Black Box rows), `world_sim.cpp`, `test_volume_budget.cpp`, `ui_stubs.{h,cpp}`,
  and a new noinit restore test (garbage, a valid header with a bad CRC, torn slots).
- Tools: the "Card / Black Box storage" readout in k2_remote.py and k2proto.js / k2.html (the `rings` byte stays,
  because transcap uses it; only the wording changes).
- Docs: ROADMAP "Black Box" table (the stale "/bb files (32)" row), ARCHITECTURE "Flash writes during a charger test"
  and "Ring logs", USER_GUIDE "persistence across power-off", and `[BB]` / `[BBSTORE]` in logdb.
- Hardware validate:
  - First, before any code: a full-region SRAM pattern check (10 KB at the planned `.noinit` address) over an OK+Back
    reboot and over a forced fault. If the bootloader touches it, (b) falls back to "RAM-only, cleared at boot", which
    saves the same bytes.
  - Trigger a capture, then do an OK+Back reboot. The list shows it as previous boot, plus a Reboot capture holding
    the last PD records.
  - Unplug for 2 s: nothing restored, and no garbage.
  - Charger-test START has no `[BB] made room`, and `debug loop` never names `bbpersist`.

## Stale text found (fix with the branch)

- bbstore.hpp header: "12 sectors". It is 16, shared with transcap (flash.hpp:83-89).
- bbpersist.hpp and main_loop.cpp comments: "95-290 ms" per save. Measured 70-80 ms since 0bec0eea.
- ROADMAP Black Box table: "Captures as /bb files (32, oldest evicted)". It is a ring log, the newest 16 are counted,
  and 3 are reloaded.
- Remote cap list: a reloaded capture's age reads as uptime.
