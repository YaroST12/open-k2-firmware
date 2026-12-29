# Storage: flash layout, littlefs volume, rings and report cards

Updated 2026-12-13: prose pass.

How the firmware uses the 1 MB of flash. The physical side (banks, erase and program timings, what stalls during an
erase) is in [hardware/K2.md](../hardware/K2.md) section 3; the code overview in [ARCHITECTURE.md](ARCHITECTURE.md).

## Flash guard and the device storage

`k2::flash` refuses every erase/program outside `[0x080CB000, 0x080FF800)` (except the DFU marker allow-list at `0x08004010`). `include/k2/drivers/flash_map.hpp` `static_assert`s that the three regions (`littlefs`, `debug ring`, `kept top page`) are sector-aligned, ordered, contiguous and disjoint (`tests/test_flash_map.cpp`).
The volume covers the native pages 0x080E0000..0x080E3FFF of the original device storage. The full backup keeps them, and `k2_flasher.py restore-native` writes them back (README "Going back to the original firmware").
`tools/k2_flasher.py backup` (bootloader read, full by default) and the app command FLASH_DUMP 0x34 (`tools/k2_remote.py flash-dump DIR`, 48 bytes per request) read the pre-existing device storage without writing. The first-contact procedure is in `README.md`, section "Recovery".


## Flash store

The USB mass-storage drive ("K2 DRIVE", FAT16 synthesis) was removed in 1.4. What it served stays readable over
the remote (HID, WebUSB) and the web page: `k2_remote.py` `state` and `log` (live status and the log ring),
`emarker` (saved cables, JSON per `docs/features/EMARKER_JSON.md`), `cards export` (report cards), `pd_trace.py captures` and
`blackbox save` (Black Box captures), `flash-dump` (the native library page).

### Flash map

App-owned persistent data lives in one littlefs volume (v2.11.0, vendored in `third_party/littlefs`, options in `include/k2/core/lfs_cfg.h`: no malloc, no asserts, 256 B cache, 16 B lookahead, 2 KB blocks) and one append-only ring log on raw sectors, the debug ring for the Black Box and transition captures ("Ring logs" below). `k2::fs` (`k2/core/fs.hpp`) is the thin wrapper (atomic whole-file write = tmp file + rename, append, list, read, remove, mkdir). `k2/drivers/fs_flash.hpp` binds it to the real flash and mounts it at boot (a mount failure formats the volume, logs `[FS] mounted (formatted)` and carries on). `k2::flash` guards every erase and program. It allows the volume and the debug ring, 0x080CB000..0x080FF800, and refuses the kept top page 0x080FF800 and everything else (bootloader, info page 0x08003000, application) before a register is touched. The DFU marker allow-list is separate and unchanged.

| Address | Size | Use |
| :--- | :--- | :--- |
| 0x08000000..0x08003800 | 14 KB | bootloader, info page 0x08003000 (never touched) |
| 0x08003800..0x080CB000 | 798 KB | application (vector table 0x08003800, meta 0x08004000, code from 0x08004404; the linker script ends it at 0x080CB000) |
| 0x080CB000..0x080F7800 | 178 KB | littlefs volume: blocks 0..88 of 2 KB (`flash::kFsBase`..`kFsEnd`, `kFsVolumeBlocks` = 89) |
| (0x080E0000..0x080E4000) | 16 KB | inside the volume: the native settings (0x080E0000), single copied-e-marker slot (0x080E3000) and 10-slot library (0x080E3800) of the original device storage. The first format overwrites them; `k2_flasher.py restore-native` puts them back from a full backup before going back to the original firmware |
| 0x080F7800..0x080FD800 | 24 KB | debug ring, 12 sectors, kind 'B' (`flash::kBbRingBase`): transition captures (Black Box captures until 2026-12-12) |
| 0x080FD800..0x080FF800 | 8 KB | stage ring, 4 sectors, kind 'J' (`flash::kStageBase`): the charger-test journal's run while it runs, drained to `/jr` at idle |
| 0x080FF800..0x08100000 | 2 KB | kept top page, unknown owner: never erased or written |

Files on the volume (compact binary records, each starts with a magic that carries the format version; the host tools turn them into JSON/Markdown):

| Path | Owner | Content |
| :--- | :--- | :--- |
| `/usb.cfg` | `usbcfg` | "K2US" + the USB link setting |
| `/cable.cfg` | `cablepref` | "K2CB" + kind (0 Off, 1 Builtin, 2 Saved) + seq (u16 LE) + check byte (kind ^ seq lo ^ seq hi ^ 0xA5); written only when the shared cable selection changes; damaged or naming a gone clone reads as Off |
| `/prefs.cfg` | `uiprefs` | "K2UP" + flags (Try QC after PD, Screenshot) + complement + smoothing byte (0 = Medium default, else 1 + preset index) + orientation byte (bit0..1 manual rotation, bit2 manual, bit3 rotate buttons, bit4 Wake sleeping port; 0 = automatic, keys as printed, no idle Rd) |
| `/emk/NN.pk` | `emlib` | the saved cables, packed records of 98 B ("K2E1", number, version, 24-char name, 66-byte e-marker record; a quirk block makes it up to 517 B: a learned clone, or a cable saved after a full read, 52 B per answer); lowest free number is reused; up to 140. Older `/emk/NNNN.emk` files are packed at boot |
| `/log.txt` | `storage` | the log snapshot (newest 512 B of the log ring, `kLogKeep`) |
| `/jr/*.rec` | `charger_journal` | the running charger test: `h.rec` (header, written last), `sNNN.rec` (step results, replaced in place), `ph.rec` (phase), `rs.rec` (resume count), `mt.rec` (run meta: unit order, `unattended` flag = self-supplied run: key-mode boot or `power_source::bus_powered()`, cable identity kind and seq), `at.rec` (power losses of the unit the marker names; the record key is the unit number), `fin.rec`; each one CRC-framed record (0xA5, type, length, 0, payload, CRC-16), at most about 104 files of 36 B. Power-loss policy: a reboot always resumes, in every power mode, once VBUS has been steady 500 ms; BACK held at power-up drops the run. A unit may cost `kRebootBudget` (3) losses: losses 1 and 2 ask the same row again, the 3rd skips the unit's remaining rows ("rebooted 3x", `Reason::RebootLimit`) and the next unit runs; after 16 resumes a run is not offered again. The card carries the resume count (cable block byte 14, shown as "resumed N" in the card footer) |
| `/rd.rec` | `rdintent` / `rdcomeback` | the persistent Rd intent marker (`k2/core/rd_intent.hpp`, pure record code; `k2/core/rd_comeback.hpp` is the boot glue): a session record (a self-powered or pinned run) or a planned re-attach record (written by `begin_reattach` before the charger test's one deliberate Rd glitch, read back and checked for pin 2). A boot that finds it keeps Rd from the first instruction and raises PC13 (Ra on CC1); the judge releases it after 500 ms with no Rp and gives up after 1500 ms |
| `/.grow` | `fsgrow` | intent: the run was proven ours and the grow to 105 blocks is under way; present only across a power cut in the grow |
| `/rc/NN.pk` | `report_card_store` | the report cards, packed records (`k2/core/packstore.hpp`, up to 32 files of 2 KB), up to 64 cards; `/rc.run` stages a finished run's card until the link is quiet. `/emk/NN.pk` packs the saved cables the same way |
| `/.rcmv` | `fs` | marker: the cards of the older card ring were moved into `/rc` (the grow may erase that ring) |
| `/bt/live.rec` | `battery` | the measuring phase's progress, rewritten every 10 s; merged into `/bt/<id>.rec` at the phase end and removed |

Packed stores (`/rc`, `/emk`) refuse a save that would leave fewer than `fs::kJournalFloor` (7) blocks free, the largest `/jr`; twins and battery runs refuse a new file the same way (`Fs::keeps_floor`). Cables, twins and battery runs say "Storage full", the charger-test results "Card waits. Storage full" (the merge retries only once the volume frees); the log `[CARD] write refused` / `[BATT] record write failed`. Every packed save logs `[FS] write <store> <ms> erases=<n> bytes=<n>`; the slowest since boot is in `k2_remote memory`.

#### Ring logs

`k2::ringlog` (`k2/core/ringlog.hpp`, pure code over a three-call seam: view, half-word program, sector erase; host test `tests/test_ringlog.cpp` with a power cut at every call) keeps records in a run of 2 KB sectors.

- Sector header (12 B): magic 0x4C52, kind byte ('B' debug ring; 'C' was the older card ring), version, u32 sequence number, CRC-16 of the header.
- Record: magic 0x4352, type, len and ~len, u32 sequence number, payload padded to even, CRC-16/CCITT.
- The boot scan sorts the sectors into live (a valid header of this ring's kind, ordered by sequence), blank (all 0xFF) and dirty (anything else: a header torn by a cut, an erase cut short, old littlefs blocks after the move). Inside a live sector a len/~len mismatch closes the sector, and a CRC mismatch is a torn record skipped by its length.
- `append()` writes into the head or opens a blank sector and never erases. With no room it fails, and the owner logs it.
- Erasing is the owner's `maintain()`, one sector per call, only when the main loop says erasing is fine (`may_erase` in `main_loop.cpp`: no charger test, PD Stress run or other port owner, `!Ui::ports_busy()`, and no PD traffic or VBUS change for 1 s, `pdtrace::since_activity_ms()`).
- The ring is run sectors: written only once the run is open on proof, wiped by the factory wipe with the volume, never the kept pages.

| Ring | Sectors | Records | Room | Maintenance |
| :--- | :--- | :--- | :--- | :--- |
| debug ring (`transcap_store`) | 12 at 0x080F7800 | Transition captures: `kRecChunk` (2, seq + offset + stream bytes), `kRecMeta` (3, total + the 212 B meta), `kRecClear` (4) | the transition captures, newest 8 indexed | a transition-capture save erases ahead of itself (never the capture's own first sector or the head). Black Box captures (`kRecCapture`, 1) of older firmware: the first boot erases every sector that holds only those (`bbstore::purge_captures`, `[BB] flash captures removed ...`); one in a shared sector stays unread until that sector is erased |

| stage ring (`charger_journal::Staging`, `k2/chargertest/journal_stage.hpp`) | 4 at 0x080FD800, kind 'J' | `R` RunStart (run id), `F` File (a whole /jr file or its removal), `P` Patch (byte runs over the merged file, one record per write), `D` Drained | one charger-test run's journal (an FH22-shaped 39-row run: 3.0 of 8.1 KB on the host) | at idle (stage `jstage`, one step per 200 ms on a quiet link): each staged file's merged bytes to /jr, then Drained, then the sectors erased oldest first. START with a staged last run drains and erases first ("Saving last run" in the step chip). The idle drain waits while a run is live (armed, or adopted at boot for its resume). A stage that may not hold the largest file staged plus 256 B drains inside the run and the rest of the run writes to /jr; sectors of another kind (the debug ring's old top four) are erased at idle |

Logs: `[RING] debug ring: live=N blank=N dirty=N` at boot. Stage: `[STAGE] staged run N: ... merged over /jr` at boot, `[STAGE] drained files=N ms=N`, `[STAGE] erased N`, `[STAGE] run=N records=N bytes=N/8144` at a staged run's finish, `[STAGE] full: ...` when a run outgrows it.

#### Volume budget

What each littlefs store costs at its cap, in 2 KB blocks, measured by `tests/test_volume_budget.cpp` (every store filled alone on a large RAM disk; the test fails when a store grows past its row, so this table and the test move together). littlefs wear-levels dynamically over all blocks of the volume, 66 or, once grown, 105. The Black Box and transition captures are not on the volume (the debug ring has a budget of its own, below).

| Store | At its cap | Blocks |
| :--- | :--- | ---: |
| superblock | the root metadata pair | 2 |
| settings | `/usb.cfg`, `/cable.cfg`, `/prefs.cfg` (8 B each), `/rd.rec` (10 B), inline in the root pair | 0 |
| `/log.txt` | 512 B | 1 |
| `/lp/last.rec` | the loop probe record (`loopprobe::kFileBytes`) | 3 |
| `/bt/<id>.rec`, `/bt/live.rec` | the battery recorder's newest 3 runs (`battery::store::kKeep`), 250 B each, inline in the `/bt` directory's own pair; the measuring phase rewrites only `live.rec` every 10 s (the kept runs are written at a phase end) | 2 |
| `/ps/run.rec` | the PD Stress journal (`pdstress::journal::kMaxBytes`) | 3 |
| `/ps/xxxx.psr` | PD Stress saved results: 8 blobs of 1376 B (`pdstress::store::kFileBytes`, one data block each) + 1 in flight (a save writes before it drops the oldest) | 11 |
| `/twin` | 12 twins of 129 B | 4 |
| `/emk` | 140 cables of 98 B, packed | 14 |
| `/emk`, quirk blocks | 64 cables of 517 B (every quirk block full): 32 files of 2 cables, the store is Full after that | 34 |
| `/rc` | 64 cards, packed, written twice over (re-tests), each with a worst-case list sidecar (11 PDOs) | 19 |
| `/rc/NNNN.psc` | PD Spec full runs: the result blob of the `report_card::kMaxRuns` (4) newest cards with a section, 2926 B worst with the probe lists tail (2 data blocks) + 1 in flight; measured alone with its 8 packed sections, each the densest version 7 (1091 B of `kMaxSpecStore` 1200 with the probes and full probe lists; 973 B of 1024 took 19, a 688 B version 6 took 18, 2026-12-11) | 20 |
| `/jr` | the largest plan (`kMaxSteps` rows over all five sections, every small record written) | 7 |
| **Sum** | 2 + 103 (quirk-block emk, PD Stress included; the rows are measured alone, so shared pairs count twice) | **105 of 89** |

Measured by the test: every store at its cap at once, in device order, fits the 89-block volume with 21 free (the test asks for at least 8), 9 free with the PD Stress stores too (dense PD Spec sections with the probe lists, up to the 1200 B card section: the same as at 688 B or 1 KB, 2026-12-11; pinned in the test; 25 / 13 with the light section the test used before, 37 / 25 before the PD Spec run files, 2026-12-09). With every e-marker quirk block full as well, about 5 would be left (arithmetic from the rows, not measured): under the journal floor, so a save then says "Storage full" (`Storage full. Run unsaved` on the PD Spec page, status flags bit7). The packed stores and twins keep `fs::kJournalFloor` (7) blocks free for the largest `/jr`.

Card store cost (same test): 64 cards, each with a worst-case list sidecar, in 17 blocks, worst save 145 ms on the device cost model (45 ms per erase, 9.7 us per half-word, measured 2026-12-12; a save that finds its blocks pre-erased, below, skips the erases).

Pre-erase (`Fs::pre_erase_step`, one erase per call from the main loop's idle pass, at most one per 200 ms, only with no port owner and a link quiet for 1 s): first the next 32 free blocks in the allocator's order, then the stale half of every metadata pair (`lfs_k2_spares`, `third_party/littlefs/K2_PATCHES.md`), the block that pair's next compaction erases. A block is marked blank by its own erase this boot and unmarked by any program to it; littlefs's erase of a marked block is skipped. Nothing reads a stale half, a fetch takes the pair's newer half and a power cut inside its erase leaves the newer half as it was, so this only moves the compaction's erase out of the save. Host model, one PD Spec START that ends in 3 lists (a section and a run file for the first, a card and a section for each later one) on a volume at steady state: 13 erases, worst call 104 ms, 648 ms in all without it; 0 erases, worst call 14 ms, 63 ms in all after the idle pass (`test_spec_burst_after_idle_pre_erase`). A walk of the tree (mount, `used_blocks`, each pre-erase step) fetches every metadata pair: 12 fetch-cache slots hold the 7 pairs of a full volume, so a repeat walk CRCs 70 B instead of 5964 B. Old layouts, for reading old logs: base 90 blocks grown to 111 with a 22-sector card ring and a 12-sector Black Box ring; before that 129/145 blocks over the whole run.

Rules for a new store or record:

- A small record stays at or below `fs::kInlineMax` (256 B, `include/k2/core/fs.hpp`) and says so with a static_assert (the test holds the ones for twins, `.tci`, `/rd.rec` and the e-marker file). One byte over takes a whole 2 KB data block per file: the format-10 card file was 264 B, 8 B over; many small records belong packed (`packstore`) instead.
- Inline is cheaper than a block but not free. A littlefs metadata pair is two blocks and splits once its live data passes about half a block (1 KB), and splits never merge back; `write_file` also puts a `.tmp` beside the target. N inline files of S bytes cost about 4 x N x S bytes of blocks, more after churn (64 cards of 256 B: 40-46 blocks fresh, 54-74 after re-tests, measured on the RAM disk).
- A new store adds a row here and a filler to `tests/test_volume_budget.cpp`, and the sum is compared against the volume (89 blocks).
- Many small append-mostly records that may be lost to a factory wipe belong in a ring log, not in littlefs.

RAM: littlefs state and its 256 B caches are static (`bss` +1.5 KB), no heap. Stack: the deepest littlefs path (rename, orphaning commit, relocating commit, compact, traverse) uses about 0.9 KB, the largest caller frame (`emlib::Library::save`) about 0.7 KB.

`include/k2/drivers/flash_map.hpp` defines the regions (see "Flash guard and the device storage" above).

The Black Box writes no flash: its captures are RAM only (see "Black Box").

#### Flash writes during a charger test

A littlefs erase runs from RAM with interrupts off and takes tens of ms per 2 KB sector. A program takes about 50 us per half-word. While either runs, USB, the 1 ms PD service and SysTick stand still, and the sink must answer a source within ~25 ms. Between START and the end of Releasing, a write is therefore allowed only when power-cut safety needs it on flash at that moment. Everything else waits for the end of the run. `tests/test_run_writes.cpp` plays a 39-row run (a Baseus-FH22-shaped plan, 17 PD rows, a hard reset every 4th row, a detach per unit, a refusal per hunt row) on a counting RAM disk and attributes every erase and program to its store and to "during the run" or "after it" (device cost model: 45 ms per erase, 9.7 us per half-word).

| Writer | Trigger | Bytes / erases (39-row run) | Needed on flash mid-run? | Handling |
|---|---|---|---|---|
| Journal arm (`/jr` five section files, header, meta) | START, before any above-5 V request | 3 erases, 2020 half-words (about 0.5 s; a 57-row plan 7+ file ops, 1.5-2.2 s measured) | Yes: a resume needs the plan; the Runner holds in Baseline until the header is on flash | Unchanged (before the first above-5 V request, link at 5 V) |
| Journal phase marker (`ph.rec`) | before every above-5 V PD request (`Phase::Request`) and before a Legacy detach (`Handover`) | 1 erase, 53 programs over 17 markers (one small inline commit each, 12-17 ms, a compaction 130-210 ms) | Yes: it is the only record that a power loss during a request belongs to that row | Unchanged |
| Journal row records (`/jr/<section>`) | a final verdict (`record()` marks the section dirty, `journal_pump` writes one file per tick on a link quiet for 80 ms, waits at most 400 ms) | 13 erases, 11.6k half-words (a section over 256 B is rewritten into a fresh data block: one erase per verdict) | Needed for resume, not needed per row: see "Journal options" below | Unchanged here: list of options |
| Journal `mt.rec`, `at.rec`, `rs.rec`, `fin.rec` | unit loss counter, run meta, resume count, finish | small inline records, 0-1 erases | Yes (loss budget, closing the run) | Unchanged |
| Black Box captures | trigger-frozen | none: RAM only since 1.4.3 (before: 20 saves and 21 erases inside the run, then the hold and the ring brought it to 2 saves, 0 erases; the saves still stalled the loop 70-80 ms each) | No | Not written |
| Transition capture (debug ring) | one save per failed row that froze a capture, 300 ms after it or at 2 s | chunk records into the debug ring (programs; an erase only when the ring has no blank sector ahead, logged as `erases=` on the `[TCAP] saved` line) | Not needed mid-run | Unchanged; the stream is the 15 KB overlay ring, so parking it in RAM for the whole run is not possible; open option |
| Rd-intent marker (`/rd.rec`) | only when the follower's intent changes (a planned re-attach, a Rescan) | 1-3 small inline commits per run | Yes: the self-powered comeback reads it | Unchanged |
| Report card | the Done transition (`save_card`) | one staged file `/rc.run` (inline); merged into `/rc` once the link is quiet (worst about 145 ms on the cost model without pre-erased blocks: a new charger's card file, then its list sidecar) | Not mid-run | Staged at the end, merged while idle; a save that finds the scratch arena held retries on the next poll |
| Settings, logs, loop probe | explicit user or remote actions only | none during a run | n/a | n/a |

Journal options (not changed; the journal's reboot-bridging role is the reason it writes mid-run):

- (a) Write a row's verdict as a tiny per-row append record that stays inline (about 12 ms) and fold the section into one data file at a unit boundary. This changes the journal format and removes the per-row erase, and a resume replays the records.
- (b) Write the section files only at unit boundaries and keep the in-flight unit's rows in the loss counter. A power cut inside a unit then repeats the whole unit, and `kRebootBudget` stays the guard.
- (c) Pre-erase spare blocks while the link is idle between runs, so a section rewrite is a program only. This needs a block allocator under littlefs, outside `flash.cpp`'s current contract.
- (d) An append-only file does not help: appending to a file over the 256 B inline limit copies its last block, an erase every time.

Wear: flash is written only by explicit remote commands (`store save-emarker | save-log`, `emarker save | delete | rename`; `store list` is read-only). The EmLib writes (save, delete, rename, learn-save) are refused by the dispatcher with status Busy + `kEmErrBusy` while `Ui::ports_busy()` (a charger test or an FC release) holds the link, before the backend runs: the test saves its own card at the end and the flash is shared. The sector registers for 0x08080000 and above are the bank-2 set; `flash::store_bank()` reports which set worked (2, 1 or 0 = no write yet) and every write failure ends in an error code, not a hang. Programming runs from RAM with interrupts masked and bounded waits.

## Charger report cards

Every Done charger-test run is saved as a card (a fixed-size record, format version in `report_card.hpp`) keyed by the charger's fingerprint: FNV-1a 32 over the little-endian raw PDO list plus the spec revision byte (`k2/chargertest/report_card.hpp`).

While the charger sits in its 5 V contract, the runner asks it once who it is (`k2/pd/pd_probe.hpp`, driven by `fusb302::probe_start`): Discover Identity, Get_Manufacturer_Info and Get_Source_Cap_Extended on SOP, one try each, 250 ms per answer, 900 ms in total (the runner waits at most `kProbeMaxMs` = 1000 ms). A NAK, Not_Supported or silence skips that question. The probe retries nothing and sends no hard reset.

The card keeps VID/PID (Identify, else Manufacturer_Info or Source_Cap_Extended) and `pdp_w` (the Source_Cap_Extended PDP, else the largest PDO in watts). Format 2 stores `pdp_w` at payload byte 54 and a flags byte at 55 (bit0 name_auto) in the two bytes after the 20 name characters, so the record stays 150 B. Older cards decode with both 0.

A card without a user name gets `<Brand> <PDP>W` (`report_card::auto_name`: the small verified VID table, else the Manufacturer_Info text, else `VID xxxx`). A name set with rename is never replaced, and a newer automatic name replaces an automatic one.

The card holds per-group verdicts with reason codes, up to four PD/PPS ranges (100 mV units, max measured V), and (v4) per-EPR-level verdicts for the 28/36/48 V fixed supplies, the handover outcome and PD give-up time (100 ms units), final state, firmware token, boot count, uptime, run count and a 20 character name.

Storage (`k2/chargertest/report_card_store.hpp`): records in the report-card ring log (see "Ring logs"): a save appends the card under its fingerprint, the latest record wins, a delete appends a tombstone; a power cut leaves the old or the new card. Capacity 64 cards; a new charger beyond that drops the card with the lowest save stamp. A save never erases; with no room it is refused and logged until the ring's maintenance (while idle) makes room. The host test (`tests/test_report_card_store.cpp`) cuts power at every operation, holds 64 cards and re-tests them on a full ring.

Delta (`k2/chargertest/report_card_delta.hpp`): group verdict changes, PPS range failure voltage and max voltage changes between the new run and the charger's earlier card; the charger-test results page shows them on a "Since last card" page. Identity is captured at run start (and at resume), because the source caps go stale after a handover. Chargers without PD source caps cannot be keyed and get no card.

Tools > Report cards (`src/ui/ui_cards.cpp`, list, card, delete with confirm) shows the saved cards; see `docs/ui/UI_DESIGN.md` 4.4.

Host access (read-only except the two explicit write commands):

- Remote command `0x62` CARDS (`k2/chargertest/report_card_remote.hpp`, validated in `remote_proto.hpp`, bound to `report_card::hw` in `Remote::cards`). First payload byte is the op: 0 list `[0]`, `[0, offset]` or `[0, offset, flags]` (flags bit0: every list of a charger, else one lead per charger; `k2_remote.py cards` sends it) -> `err,total,n,no u16*n` (newest first); 1 get `[1,no u16,chunk]` -> `err,chunk,bytes` (the 144 B v3 / 162 B v4 payload in 3/4 chunks of 48 B); 2 rename `[2,no u16,name 1..20]` -> `err,no u16`; 3 delete `[3,no u16,1]` (the 1 is the confirm byte) -> `err`; 7 deep `[7,no u16,chunk]` -> `err,chunk,bytes` (the card's Deep block in 48 B chunks, bits u16 then the stream; NotFound when the card has none, Invalid past the end; `k2_remote.py cards deep <id>`, `cardsDeep` in k2proto.js). err 0 Ok, 1 Invalid, 2 NotFound, 3 Flash, 4 Full, 5 Busy (rename and delete are refused while a charger test runs). Rename is the only way to name a card; nothing writes flash except these two ops and the end-of-run save.
- `tools/k2_remote.py cards list | show <id> | export --out x.json | rename <id> <name> | delete <id> --confirm`. `tools/report_card.py` decodes the payload into the card JSON schema; `charger_summary.summarize_card` renders it in the run-summary format.
- Web dashboard: Tools > Charger library lists the cards and draws the selected card's full report (payload op 1, PDO list op 6, steps op 5; `tools/web/k2dash.js`); every card read is saved to the browser history (Saved results).

Not yet implemented: on-device rename (no text editor; rename over the remote).
